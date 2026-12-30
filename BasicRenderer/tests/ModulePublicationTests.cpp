// BasicRenderer's module publication service (Runtime/Publication/BrModulePublicationService.h) over the renderer's state graph,
// request service and publisher, without a device: a fake producer stands in for the versioned-buffer build, and stamps each
// version with the post its contents came from. A worker posts a two-family group and an ungrouped family while the main thread
// commits frames as the renderer does; every committed state must hold one post's versions for the group, whatever their
// capacities. Then the posting rules (Post on a grouped family, a group post missing a family, an image of the wrong size).
#include "Runtime/Publication/BrModulePublicationService.h"
#include "Runtime/Renderer/FrameClock.h"
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Render/Runtime/IUploadService.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <stdexcept>
#include <thread>

using namespace br::render;

namespace {

int g_failures = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__); ++g_failures; } } while (false)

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

// The versioned-buffer build without a device: the version's revision, size and capacity, and its first word as `contentVersion`
// (the test's images start with the post number).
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
			std::uint64_t stamp = 0;
			const auto bytes = input->image ? input->image->Materialize() : std::make_shared<const std::vector<std::byte>>(input->bytes);
			if (bytes->size() >= sizeof(stamp)) std::memcpy(&stamp, bytes->data(), sizeof(stamp));
			version->contentVersion = stamp;
			auto fragment = std::make_shared<RendererStateFragmentArtifact>();
			fragment->kind = PublishedFragmentKind::Modules;
			fragment->publishRoot = false;
			fragment->fragment.revision = context.revision;
			fragment->fragment.payload = ArtifactPayload::Make<PublishedGpuBufferVersion>(std::move(version));
			return ArtifactBuildResult::Ready(ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(fragment)));
		} });
}

// `count` elements of `stride` bytes, each starting with `post`.
std::vector<std::byte> Image(std::uint64_t post, std::uint64_t count, std::uint32_t stride) {
	std::vector<std::byte> bytes(count * stride);
	for (std::uint64_t element = 0; element < count; ++element) std::memcpy(bytes.data() + element * stride, &post, sizeof(post));
	return bytes;
}

org::modules::BufferIntent Intent(std::uint64_t post, std::uint64_t count, std::uint32_t stride) {
	org::modules::BufferIntent intent;
	intent.elementCount = count;
	intent.image = Image(post, count, stride);
	return intent;
}

template <class F>
bool Throws(F&& body) {
	try { body(); }
	catch (const std::invalid_argument&) { return true; }
	return false;
}

} // namespace

int main() {
	auto& scheduler = TaskSchedulerManager::GetInstance();
	TaskSchedulerManager::Config config{};
	config.workerCount = 2;
	config.blockingThreadCount = 1;
	config.staticConcurrency = 1;
	config.shaderConcurrency = 1;
	config.reserveRenderCpu = false;
	scheduler.Initialize(config);
	{
		AsyncStateGraph graph(scheduler, "ModulePublicationTests");
		RendererStatePublisher publisher(2);
		RendererStateRequestService requests(graph, publisher);
		graph.SetReadyCallback([&requests](const ArtifactSnapshot& artifact) { requests.OnArtifactReady(artifact); });
		publisher.SetCandidateRejectedCallback([&requests](std::uint64_t epoch) { requests.OnCandidateRejected(epoch); });
		RegisterFakeBufferProducer(graph);
		RegisterModulePublicationProducer(graph);

		BrModulePublicationService service(requests, std::make_shared<NullUploads>(), BrModulePublicationService::Config{
			.makeFallback = [](const org::modules::BufferFamilyDesc&) { return std::shared_ptr<org::Resource>{}; },
			.source = publisher.ResourceSource(), .validate = false });
		constexpr std::uint32_t kStrideA = 8, kStrideB = 16, kStrideC = 8;
		const auto group = service.CreateGroup("Test::Group");
		org::modules::BufferFamilyDesc a{ .name = "Test::A", .elementStride = kStrideA, .growth = org::services::GrowthPolicy::Doubling(1) };
		org::modules::BufferFamilyDesc b{ .name = "Test::B", .elementStride = kStrideB, .growth = org::services::GrowthPolicy::Doubling(1) };
		org::modules::BufferFamilyDesc c{ .name = "Test::C", .elementStride = kStrideC };
		const auto familyA = service.RegisterFamily(a, group);
		const auto familyB = service.RegisterFamily(b, group);
		const auto familyC = service.RegisterFamily(c);
		CHECK(service.Resolver(familyA) != nullptr);

		// The rules.
		CHECK(Throws([&] { service.Post(familyA, Intent(1, 1, kStrideA)); }));
		CHECK(Throws([&] { service.PostGroup(group, { { familyA, Intent(1, 1, kStrideA) } }); }));
		CHECK(Throws([&] { service.PostGroup(group, { { familyA, Intent(1, 1, kStrideA) }, { familyC, Intent(1, 1, kStrideC) } }); }));
		CHECK(Throws([&] {
			org::modules::BufferIntent wrong = Intent(1, 2, kStrideA);
			wrong.elementCount = 3;
			service.PostGroup(group, { { familyA, std::move(wrong) }, { familyB, Intent(1, 1, kStrideB) } });
		}));
		CHECK(service.GetStats().posts == 0);
		CHECK(service.Ready(publisher.Active().get()));

		// A worker posts while frames commit. The group's sizes vary, so its capacities grow across posts.
		constexpr std::uint64_t kPosts = 240;
		std::atomic<bool> done{ false }, groupBound{ false };
		std::thread poster([&] {
			for (std::uint64_t post = 1; post <= kPosts; ++post) {
				// The service numbers posts from 1 over Post and PostGroup alike; group posts here are every other one.
				const std::uint64_t countA = 1 + post / 4, countB = 1 + (post * 5) % 41 + post / 2;
				service.PostGroup(group, { { familyA, Intent(post, countA, kStrideA) }, { familyB, Intent(post, countB, kStrideB) } });
				service.Post(familyC, Intent(post, 1 + post % 3, kStrideC));
				// A frame binds one of the first, small ones, however long the frames' thread waits for its turn: the last post's capacity
				// is another one.
				for (const auto start = std::chrono::steady_clock::now(); post == 4 && !groupBound.load(std::memory_order_acquire)
					&& std::chrono::steady_clock::now() - start < std::chrono::seconds(20);)
					std::this_thread::sleep_for(std::chrono::microseconds(300));
				// Posts outrun frames between sleeps: frames bind some posts and skip others.
				if (post % 4 == 0) std::this_thread::sleep_for(std::chrono::microseconds(300));
			}
			done.store(true, std::memory_order_release);
		});

		std::uint64_t frames = 0, statesWithGroup = 0, mixed = 0, capacityChanges = 0;
		std::set<std::pair<std::uint64_t, std::uint64_t>> boundSizes;
		std::set<std::uint64_t> boundPosts;
		std::uint64_t lastCapacityA = 0, lastCapacityB = 0;
		std::uint64_t finalPost = 0;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (std::chrono::steady_clock::now() < deadline) {
			auto commit = publisher.Commit(frames % 2u);
			if (commit.committed && commit.state) service.Acknowledge(*commit.state);
			const auto state = commit.state ? commit.state->modules.payload.Get<PublishedModuleState>() : nullptr;
			if (state) {
				const auto* entryA = state->Find(familyA);
				const auto* entryB = state->Find(familyB);
				if (entryA && entryB && entryA->version && entryB->version) {
					++statesWithGroup;
					groupBound.store(true, std::memory_order_release);
					// The group's versions come from one post: both hold that post's contents (their first word) and the sizes it gave
					// them.
					const std::uint64_t post = entryA->post;
					const std::uint64_t groupPost = (post + 1) / 2;  // the n-th group post is the service's post 2n - 1
					const bool same = entryB->post == post && entryA->version->contentVersion == groupPost
						&& entryB->version->contentVersion == groupPost && entryA->version->elementCount == 1 + groupPost / 4
						&& entryB->version->elementCount == 1 + (groupPost * 5) % 41 + groupPost / 2;
					if (!same) ++mixed;
					boundPosts.insert(post);
					boundSizes.emplace(entryA->version->elementCount, entryB->version->elementCount);
					if (lastCapacityA != 0 && lastCapacityA != entryA->version->capacity) ++capacityChanges;
					if (lastCapacityB != 0 && lastCapacityB != entryB->version->capacity) ++capacityChanges;
					lastCapacityA = entryA->version->capacity;
					lastCapacityB = entryB->version->capacity;
					finalPost = groupPost;
				}
				if (const auto* entryC = state->Find(familyC); entryC && entryC->version) CHECK(entryC->group == 0);
			}
			const bool settled = done.load(std::memory_order_acquire) && finalPost == kPosts;
			commit.RunDeferred();
			requests.RefreshPublication();
			++frames;
			if (settled) break;
			std::this_thread::sleep_for(std::chrono::microseconds(500));
		}
		poster.join();
		const auto stats = service.GetStats();
		std::printf("ModulePublicationTests: %llu frames, %llu with the group, %llu group posts bound, %zu sizes, %llu capacity changes, "
			"%llu roots for %llu posts, final group post %llu\n", static_cast<unsigned long long>(frames),
			static_cast<unsigned long long>(statesWithGroup), static_cast<unsigned long long>(boundPosts.size()), boundSizes.size(),
			static_cast<unsigned long long>(capacityChanges), static_cast<unsigned long long>(stats.roots),
			static_cast<unsigned long long>(stats.posts), static_cast<unsigned long long>(finalPost));
		CHECK(mixed == 0);
		CHECK(finalPost == kPosts);           // the last post is published
		CHECK(boundPosts.size() > 1);         // frames bound several posts while the worker posted
		CHECK(capacityChanges > 0);           // and versions of more than one capacity
		CHECK(stats.posts == 2 * kPosts);
		CHECK(stats.acknowledged != 0);
		// Roots are completed by finished frames, and not by published states that are let go of.
		CHECK(service.CompletedRootRevision() == 0);
		for (std::uint64_t frame = 1; frame <= 2; ++frame) RendererFrameClock().NoteSubmitted(frame);
		CHECK(service.CompletedRootRevision() == 0);
		RendererFrameClock().NoteRetired(2);
		CHECK(service.CompletedRootRevision() == stats.acknowledged);
		CHECK(service.Ready(publisher.Active().get()));

		// The same contents again change no version: no root.
		const auto roots = stats.roots;
		service.Post(familyC, Intent(kPosts, 1 + kPosts % 3, kStrideC));
		CHECK(service.GetStats().roots == roots);

		// A GPU-modified family (a counter, footprint words): the same contents again are a new version, so a new root (OP6b.2c2).
		CHECK(Throws([&] { service.RegisterFamily({ .name = "Test::Both", .elementStride = 4, .gpuWritten = true, .gpuModified = true }); }));
		const auto familyD = service.RegisterFamily({ .name = "Test::D", .elementStride = kStrideC, .gpuModified = true });
		service.Post(familyD, Intent(4, 7, kStrideC));
		service.Post(familyD, Intent(4, 7, kStrideC));
		CHECK(service.GetStats().roots == roots + 2);

		service.Shutdown();
		service.Post(familyC, Intent(kPosts + 1, 1, kStrideC));  // dropped
		CHECK(service.GetStats().posts == 2 * kPosts + 3);
		requests.Stop();
		graph.Shutdown();
		publisher.Shutdown();
	}
	scheduler.Cleanup();
	if (g_failures != 0) {
		std::fprintf(stderr, "ModulePublicationTests: %d failures\n", g_failures);
		return 1;
	}
	std::printf("ModulePublicationTests: passed\n");
	return 0;
}
