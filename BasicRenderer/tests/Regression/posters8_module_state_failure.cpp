// A module publication whose build fails is posted again without another post from the module: when a family's version failed, with
// a new version of that family and the contents of its last post, and when only the root failed, with the same versions. CPU only: a
// fake producer stands in for the versioned-buffer build.
#include "Runtime/Publication/BrModulePublicationService.h"
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Render/Runtime/IUploadService.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

using namespace br::render;

namespace {

constexpr std::uint32_t kStride = 8;
constexpr int kNoFamily = -1, kRoot = 0;  // what fails first; else the family's ID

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

ArtifactBuildResult BuildBuffer(const ArtifactBuildContext& context) {
	const auto input = context.input.Get<VersionedGpuBufferBuildInput>();
	if (!input) return ArtifactBuildResult::Failure("no buffer input");
	auto version = std::make_shared<PublishedGpuBufferVersion>();
	version->revision = context.revision;
	version->elementCount = input->elementCount;
	version->capacity = input->capacity;
	version->elementStride = input->elementStride;
	version->writeSequence = input->writeSequence;
	std::uint64_t first = 0;
	const auto bytes = input->image ? input->image->Materialize() : std::make_shared<const std::vector<std::byte>>(input->bytes);
	if (bytes->size() >= sizeof(first)) std::memcpy(&first, bytes->data(), sizeof(first));
	version->contentVersion = first;  // the test reads the contents back from here
	auto fragment = std::make_shared<RendererStateFragmentArtifact>();
	fragment->kind = PublishedFragmentKind::Modules;
	fragment->publishRoot = false;
	fragment->fragment.revision = context.revision;
	fragment->fragment.payload = ArtifactPayload::Make<PublishedGpuBufferVersion>(std::move(version));
	return ArtifactBuildResult::Ready(ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(fragment)));
}

// The service's root build, for the case that needs a producer of its own to fail it.
ArtifactBuildResult BuildRoot(const ArtifactBuildContext& context) {
	const auto input = context.input.Get<ModulePublicationInput>();
	if (!input) return ArtifactBuildResult::Failure("no root input");
	auto state = std::make_shared<PublishedModuleState>();
	state->revision = context.revision;
	for (const auto& entry : input->entries)
		for (const auto& dependency : context.dependencies) {
			if (dependency.key != entry.version.address || dependency.revision != entry.version.revision) continue;
			const auto fragment = dependency.payload.Get<RendererStateFragmentArtifact>();
			state->families.push_back({ entry.family, entry.group, entry.post, fragment->fragment.payload.Get<PublishedGpuBufferVersion>() });
		}
	auto root = std::make_shared<RendererStateFragmentArtifact>();
	root->kind = PublishedFragmentKind::Modules;
	root->fragment.revision = context.revision;
	root->fragment.payload = ArtifactPayload::Make<PublishedModuleState>(std::move(state));
	return ArtifactBuildResult::Ready(ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(root)));
}

org::modules::BufferIntent Intent(std::uint64_t value) {
	org::modules::BufferIntent intent;
	intent.elementCount = 1;
	intent.image.resize(kStride);
	std::memcpy(intent.image.data(), &value, sizeof(value));
	return intent;
}

struct Outcome {
	bool published = false;  // a committed state holds every family, with the contents posted
	bool oneGroupPost = false;
	int failed = 0;
};

// Posts each family once, fails the first build of `failing`, and commits frames until the posts are published.
Outcome Run(int failing) {
	Outcome outcome;
	AsyncStateGraph graph(br::TaskSchedulerManager::GetInstance(), "posters_ModuleStateFailure");
	RendererStatePublisher publisher(2);
	RendererStateRequestService requests(graph, publisher);
	graph.SetReadyCallback([&requests](const ArtifactSnapshot& artifact) { requests.OnArtifactReady(artifact); });
	publisher.SetCandidateRejectedCallback([&requests](std::uint64_t epoch) { requests.OnCandidateRejected(epoch); });
	std::atomic<int> failed{ 0 };
	graph.RegisterProducer(ArtifactKind::BufferVersion, { br::TaskLane::FrameCritical, br::TaskDomain::GpuBufferBuild, "FakeBufferVersion",
		[&failed, failing](const ArtifactBuildContext& context) {
			if (failing > kRoot && context.key.variantID == static_cast<std::uint64_t>(failing) && failed.fetch_add(1) == 0)
				return ArtifactBuildResult::Failure("a failed buffer version");
			return BuildBuffer(context);
		} });
	if (failing == kRoot) {
		graph.RegisterProducer(ArtifactKind::ModulePublication, { br::TaskLane::FrameCritical, br::TaskDomain::GraphPublication, "FakeRoot",
			[&failed](const ArtifactBuildContext& context) {
				// The root of the last post: a newer one replaces any other.
				const auto input = context.input.Get<ModulePublicationInput>();
				if (input && input->entries.size() == 4u && failed.fetch_add(1) == 0) return ArtifactBuildResult::Failure("a failed root");
				return BuildRoot(context);
			} });
	} else {
		RegisterModulePublicationProducer(graph);
	}

	BrModulePublicationService service(requests, std::make_shared<NullUploads>(), BrModulePublicationService::Config{
		.makeFallback = [](const org::modules::BufferFamilyDesc&) { return std::shared_ptr<org::Resource>{}; },
		.source = publisher.ResourceSource(), .validate = false });
	const auto group = service.CreateGroup("Test::Group");
	const auto a = service.RegisterFamily({ .name = "Test::A", .elementStride = kStride }, group);                 // 1
	const auto b = service.RegisterFamily({ .name = "Test::B", .elementStride = kStride }, group);                 // 2
	const auto c = service.RegisterFamily({ .name = "Test::C", .elementStride = kStride, .gpuModified = true });   // 3
	const auto d = service.RegisterFamily({ .name = "Test::D", .elementStride = kStride, .gpuWritten = true });    // 4
	service.Post(c, Intent(30));
	org::modules::BufferIntent written;
	written.elementCount = 5;
	service.Post(d, std::move(written));
	service.PostGroup(group, { { a, Intent(10) }, { b, Intent(20) } });

	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
	for (std::uint64_t frame = 0; !outcome.published && std::chrono::steady_clock::now() < deadline; ++frame) {
		auto commit = publisher.Commit(frame % 2u);
		if (commit.committed && commit.state) service.Acknowledge(*commit.state);
		service.RetryFailed();
		if (const auto state = commit.state ? commit.state->modules.payload.Get<PublishedModuleState>() : nullptr) {
			const auto holds = [&](std::uint32_t family, std::uint64_t value) {
				const auto* entry = state->Find(family);
				return entry && entry->version && entry->version->contentVersion == value;
			};
			outcome.published = holds(a, 10) && holds(b, 20) && holds(c, 30) && holds(d, 0) && state->Find(d)->version->elementCount == 5;
			outcome.oneGroupPost = state->Find(a) && state->Find(b) && state->Find(a)->post == state->Find(b)->post;
		}
		commit.RunDeferred();
		requests.RefreshPublication();
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	outcome.failed = failed.load();
	service.Shutdown();
	requests.Stop();
	graph.Shutdown();
	publisher.Shutdown();
	return outcome;
}

} // namespace

int main() {
	auto& scheduler = br::TaskSchedulerManager::GetInstance();
	br::TaskSchedulerManager::Config config{};
	config.workerCount = 2;
	config.blockingThreadCount = 1;
	config.staticConcurrency = 1;
	config.shaderConcurrency = 1;
	config.reserveRenderCpu = false;
	scheduler.Initialize(config);
	int result = 0;
	if (const auto control = Run(kNoFamily); !control.published || !control.oneGroupPost) {
		std::printf("CONTROL failed: with no failure the posts are published\n");
		result = 2;
	} else {
		std::printf("CONTROL ok: with no failure the posts are published\n");
		const auto expect = [&](int failing, const char* what) {
			const auto outcome = Run(failing);
			if (outcome.failed == 0) {
				std::printf("CONTROL failed: %s: nothing failed\n", what);
				result = 2;
			} else if (!outcome.published || !outcome.oneGroupPost) {
				std::printf("BUG posters-D293: %s: expected the posts to be published within 4 s, got none\n", what);
				if (result == 0) result = 1;
			} else {
				std::printf("ok: %s: published after a retry\n", what);
			}
		};
		expect(kRoot, "the first root failed");
		expect(1, "a grouped family's first version failed");
		expect(3, "a GPU-modified family's first version failed");
		expect(4, "a GPU-written family's first version failed");
	}
	scheduler.Cleanup();
	return result;
}
