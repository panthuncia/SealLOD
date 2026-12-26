// bruse-F1 (CPU, no device). IndirectCommandBufferManager admits one indirect root at a time: ScheduleDesiredBuild returns while
// the admitted revision is newer than the published one. A root whose build fails is never published, so after one failure no
// draw list is ever built again. Expected value: PublishDesiredState's own contract ("mutations remain in the latest-wins mailbox
// and the per-frame PublishDesiredState call supplies the level-triggered retry"): a later change of the desired state is built.
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include "Scene/Objects/IndirectCommandBufferManager.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Render/Runtime/IUploadService.h"

#include "bruse6_test_support.h"

#include <atomic>
#include <chrono>
#include <thread>

using namespace br::render;

namespace {

// Never asked for anything: the desired state has no workload, so no buffer is built.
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

ArtifactBuildResult ReadyFragment(PublishedFragmentKind kind, std::uint64_t revision) {
	auto root = std::make_shared<RendererStateFragmentArtifact>();
	root->kind = kind;
	root->fragment.revision = revision;
	return ArtifactBuildResult::Ready(ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(root)));
}

struct Outcome {
	bool firstBuilt = false;   // the first root was built (and failed, when asked to)
	bool laterBuilt = false;   // a desired state changed after it was built and became ready
};

// The renderer's frames around one manager: publishes each root that became ready, retires a frame, calls PublishDesiredState.
Outcome Scenario(bool failFirst) {
	const ArtifactKey indirectRoot{ ArtifactKind::IndirectWorkload, 0, 0 };
	const ArtifactKey objectRoot{ ArtifactKind::DrawRecordPage, 0, 0 };
	Outcome outcome;
	AsyncStateGraph graph(TaskSchedulerManager::GetInstance(), "bruse_IndirectRootFailure");
	RendererStatePublisher publisher(2);
	RendererStateRequestService requests(graph, publisher);
	std::atomic<int> builds{ 0 };
	graph.RegisterProducer(ArtifactKind::MaterialTable, { TaskLane::Streaming, TaskDomain::General, "FakeMaterials",
		[](const ArtifactBuildContext& context) { return ReadyFragment(PublishedFragmentKind::Materials, context.revision); } });
	graph.RegisterProducer(ArtifactKind::DrawRecordPage, { TaskLane::Streaming, TaskDomain::General, "FakeDrawRecords",
		[](const ArtifactBuildContext& context) { return ReadyFragment(PublishedFragmentKind::DrawRecords, context.revision); } });
	graph.RegisterProducer(ArtifactKind::IndirectWorkload, { TaskLane::Streaming, TaskDomain::General, "FakeIndirectRoot",
		[&builds, failFirst](const ArtifactBuildContext& context) {
			if (builds.fetch_add(1) == 0 && failFirst) return ArtifactBuildResult::Failure("one failed build");
			return ReadyFragment(PublishedFragmentKind::IndirectWorkloads, context.revision);
		} });
	(void)graph.Request({ ArtifactKind::MaterialTable, 0, 0 }, 1, {}, {}, 1);
	(void)graph.Request(objectRoot, 1, {}, {}, 2);

	const auto manager = IndirectCommandBufferManager::CreateUnique();
	manager->SetRendererStateServices(&requests, std::make_shared<NullUploads>());
	std::uint64_t residentDrawRecords = 1, published = 0;
	const auto frame = [&] {
		const auto root = graph.Snapshot(indirectRoot);
		if (root.readiness == ArtifactReadiness::GpuReady) published = root.revision;
		auto state = std::make_shared<PublishedRendererState>();
		state->materials.revision = 1;
		state->indirectWorkloads.revision = published;
		requests.VersionedBuffers().NotifyFrameRetirement();
		manager->PublishDesiredState(LatestAtLeast(objectRoot, 1, ArtifactReadiness::UploadSubmitted), residentDrawRecords, state);
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	};
	const auto framesUntil = [&](auto&& done) {
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (std::chrono::steady_clock::now() < deadline) {
			if (done()) return true;
			frame();
		}
		return done();
	};
	outcome.firstBuilt = framesUntil([&] {
		const auto readiness = graph.Snapshot(indirectRoot).readiness;
		return builds.load() >= 1 && (readiness == ArtifactReadiness::Failed || readiness == ArtifactReadiness::GpuReady);
	});
	residentDrawRecords = 2;  // the scene grew
	outcome.laterBuilt = framesUntil([&] {
		return builds.load() >= 2 && graph.Snapshot(indirectRoot).readiness == ArtifactReadiness::GpuReady;
	});
	manager->Shutdown();
	requests.Stop();
	graph.Shutdown();
	publisher.Shutdown();
	return outcome;
}

int Test() {
	auto& scheduler = TaskSchedulerManager::GetInstance();
	TaskSchedulerManager::Config config{};
	config.workerCount = 2;
	config.blockingThreadCount = 1;
	config.staticConcurrency = 1;
	config.shaderConcurrency = 1;
	config.reserveRenderCpu = false;
	scheduler.Initialize(config);
	const auto healthy = Scenario(false);
	const auto failed = Scenario(true);
	scheduler.Cleanup();
	if (!bruse::Control(healthy.firstBuilt && healthy.laterBuilt, "with no failure, a changed desired state is built after the first root"))
		return bruse::kBroken;
	if (!bruse::Control(failed.firstBuilt, "the first indirect root was built and failed")) return bruse::kBroken;
	if (!failed.laterBuilt) {
		std::printf("BUG F1: expected the state changed after a failed indirect root to be built within 5 s, got no further build\n");
		return bruse::kBug;
	}
	return bruse::kPass;
}

} // namespace

int main() { return bruse::Run(&Test); }
