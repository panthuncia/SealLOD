// bruse-F5 (CPU, no device; harness as tests/ModulePublicationTests.cpp). BrModulePublicationService::Ready's header comment: "Frames
// wait for the first one, so no frame binds a fallback in place of posted contents." The renderer runs a frame when it
// returns true (RendererFrameUpdate.cpp). It must therefore be false while a posted family has no version in the state.
#include "Runtime/Publication/BrModulePublicationService.h"
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Render/Runtime/IUploadService.h"

#include "bruse_test_support.h"

#include <chrono>
#include <cstring>
#include <thread>

using namespace br::render;

namespace {

// Never asked for anything: the fake producer builds no backing.
class NullUploads final : public org::runtime::IUploadService {
public:
	void PostTextureSubresources(org::runtime::UploadTarget, rhi::Format, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
		std::shared_ptr<const std::vector<rhi::helpers::SubresourceData>>, std::shared_ptr<const void>, const char*, int) override {}
	void Initialize() override {}
	void SetUploadResolveContext(org::runtime::UploadResolveContext) override {}
	std::shared_ptr<org::RenderPass> GetUploadPass() const override { return nullptr; }
	void UploadData(const void*, size_t, org::runtime::UploadTarget, size_t, const char*, int) override {}
	void UploadTextureSubresources(org::runtime::UploadTarget, rhi::Format, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
		const rhi::helpers::SubresourceData*, uint32_t, const char*, int) override {}
	void QueueResourceCopy(const std::shared_ptr<org::Resource>&, const std::shared_ptr<org::Resource>&, size_t) override {}
	void ProcessDeferredReleases(uint32_t) override {}
	std::shared_ptr<org::TrackedUploadTicket> QueueTrackedStreamingUploadSegments(std::span<const org::StreamingUploadSegment>, size_t,
		org::WorkerOwnedDestination, size_t) override { return nullptr; }
	void Cleanup() override {}
};

// The versioned-buffer build without a device.
void RegisterFakeBufferProducer(AsyncStateGraph& graph) {
	graph.RegisterProducer(ArtifactKind::BufferVersion, {
		TaskLane::FrameCritical, TaskDomain::GpuBufferBuild, "FakeBufferVersion",
		[](const ArtifactBuildContext& context) {
			const auto input = context.input.Get<VersionedGpuBufferBuildInput>();
			if (!input) return ArtifactBuildResult::Failure("no buffer input");
			auto version = std::make_shared<PublishedGpuBufferVersion>();
			version->revision = context.revision;
			version->elementCount = input->elementCount;
			version->capacity = input->capacity;
			version->elementStride = input->elementStride;
			version->writeSequence = input->writeSequence;
			auto fragment = std::make_shared<RendererStateFragmentArtifact>();
			fragment->kind = PublishedFragmentKind::Modules;
			fragment->publishRoot = false;
			fragment->fragment.revision = context.revision;
			fragment->fragment.payload = ArtifactPayload::Make<PublishedGpuBufferVersion>(std::move(version));
			return ArtifactBuildResult::Ready(ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(fragment)));
		} });
}

org::modules::BufferIntent Intent(std::uint64_t value) {
	org::modules::BufferIntent intent;
	intent.elementCount = 1;
	std::vector<std::byte> bytes(sizeof(value));
	std::memcpy(bytes.data(), &value, sizeof(value));
	intent.image = std::move(bytes);
	return intent;
}

int Test() {
	int result = bruse::kPass;
	auto& scheduler = TaskSchedulerManager::GetInstance();
	TaskSchedulerManager::Config config{};
	config.workerCount = 2;
	config.blockingThreadCount = 1;
	config.staticConcurrency = 1;
	config.shaderConcurrency = 1;
	config.reserveRenderCpu = false;
	scheduler.Initialize(config);
	{
		AsyncStateGraph graph(scheduler, "bruse_ModulePublicationReady");
		RendererStatePublisher publisher(2);
		RendererStateRequestService requests(graph, publisher);
		graph.SetReadyCallback([&requests](const ArtifactSnapshot& artifact) { requests.OnArtifactReady(artifact); });
		publisher.SetCandidateRejectedCallback([&requests](std::uint64_t epoch) { requests.OnCandidateRejected(epoch); });
		RegisterFakeBufferProducer(graph);
		RegisterModulePublicationProducer(graph);
		BrModulePublicationService service(requests, std::make_shared<NullUploads>(), BrModulePublicationService::Config{
			.makeFallback = [](const org::modules::BufferFamilyDesc&) { return std::shared_ptr<org::Resource>{}; },
			.source = publisher.ResourceSource(), .validate = false });
		const auto familyA = service.RegisterFamily({ .name = "Bruse::A", .elementStride = 8 });
		const auto familyB = service.RegisterFamily({ .name = "Bruse::B", .elementStride = 8 });

		std::uint64_t frames = 0;
		// Commits as the renderer's frames do, until `family` has a version in the state.
		const auto commitUntilPublished = [&](auto family) {
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
			while (std::chrono::steady_clock::now() < deadline) {
				auto commit = publisher.Commit(frames++ % 2u);
				if (commit.committed && commit.state) service.Acknowledge(*commit.state);
				const auto state = commit.state ? commit.state->modules.payload.Get<PublishedModuleState>() : nullptr;
				const auto* entry = state ? state->Find(family) : nullptr;
				const bool published = entry && entry->version;
				commit.RunDeferred();
				requests.RefreshPublication();
				if (published) return true;
				std::this_thread::sleep_for(std::chrono::microseconds(500));
			}
			return false;
		};
		const auto bound = [&](auto family) {
			const auto active = publisher.Active();
			const auto state = active ? active->modules.payload.Get<PublishedModuleState>() : nullptr;
			const auto* entry = state ? state->Find(family) : nullptr;
			return entry && entry->version;
		};

		// The modules' start: one module posts, its root is published, then another posts its first contents.
		service.Post(familyA, Intent(1));
		bool controls = bruse::Control(!service.Ready(publisher.Active().get()), "not ready before the first post is published")
			&& bruse::Control(commitUntilPublished(familyA), "the first family is published")
			&& bruse::Control(service.Ready(publisher.Active().get()), "ready with every posted family published");
		if (controls) {
			service.Post(familyB, Intent(2));  // nothing commits before the check below, so B cannot be in the active state
			controls = bruse::Control(!bound(familyB), "the second family is posted and not in the active state");
			const bool ready = service.Ready(publisher.Active().get());
			controls = controls && bruse::Control(commitUntilPublished(familyB), "the second family is published later")
				&& bruse::Control(service.Ready(publisher.Active().get()), "ready again then");
			if (controls && ready) {
				std::printf("BUG F5: expected Ready() == false while a posted family has no published version, got true "
					"(the frame binds that family's fallback)\n");
				result = bruse::kBug;
			}
		}
		if (!controls) result = bruse::kBroken;

		service.Shutdown();
		requests.Stop();
		graph.Shutdown();
		publisher.Shutdown();
	}
	scheduler.Cleanup();
	return result;
}

} // namespace

int main() { return bruse::Run(&Test); }
