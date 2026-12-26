// Review round 6, area oms, F9: RendererStateRequestService's publication node cache does not keep an entry for every version
// ever published.
// Origin of the expected value: the cache exists so that a successor manifest reuses the nodes of the versions still published
// (RendererStateRequestService.cpp, BuildManifest: "Successor manifests can therefore reuse the immutable node"). Its entries are weak, so
// an entry whose version has gone serves nobody. The size must follow the versions alive, not the count of publications; the
// bound here is half of the publications, far above what frames and the graph's history hold.
//
// CPU only, no device. The service, publisher, graph and scheduler are the real ones; roots are handed over as the graph's ready
// callback does. The cache is private, so its size is read through an explicit instantiation. Exit: 0 pass, 1 bug, 2 broken control.
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

using namespace br::render;

// The cache's entries, and how many of them have expired.
std::pair<std::size_t, std::size_t> CountNodes(RendererStateRequestService& service);

template <auto Member>
struct CacheAccess {
	friend std::pair<std::size_t, std::size_t> CountNodes(RendererStateRequestService& service) {
		auto& cache = *(service.*Member);
		std::scoped_lock lock(cache.mutex);
		std::size_t expired = 0;
		for (const auto& entry : cache.nodes) expired += entry.second.expired() ? 1u : 0u;
		return { cache.nodes.size(), expired };
	}
};
template struct CacheAccess<&RendererStateRequestService::m_publicationNodes>;

namespace {

constexpr std::uint64_t kPublications = 400;

ArtifactSnapshot Root(std::uint64_t revision) {
	auto artifact = std::make_shared<RendererStateFragmentArtifact>();
	artifact->kind = PublishedFragmentKind::Materials;
	artifact->fragment.revision = revision;
	return { { ArtifactKind::MaterialTable, 1, 0 }, revision, 1000u + revision, ArtifactReadiness::UploadSubmitted,
		ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(artifact)) };
}

int Run() {
	AsyncStateGraph graph(TaskSchedulerManager::GetInstance(), "oms_publication_nodes");
	RendererStatePublisher publisher(2);
	RendererStateRequestService requests(graph, publisher);
	graph.SetReadyCallback([&requests](const ArtifactSnapshot& artifact) { requests.OnArtifactReady(artifact); });
	publisher.SetCandidateRejectedCallback([&requests](std::uint64_t epoch) { requests.OnCandidateRejected(epoch); });

	// One root at a time, each committed by a frame before the next.
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
	std::uint64_t published = 0, frame = 0;
	for (std::uint64_t revision = 1; revision <= kPublications; ++revision) {
		requests.OnArtifactReady(Root(revision));
		bool active = false;
		while (!active && std::chrono::steady_clock::now() < deadline) {
			graph.WaitIdle();
			auto commit = publisher.Commit(frame++ % 2u);
			active = commit.state && commit.state->materials.revision == revision;
			commit.RunDeferred();
			requests.RefreshPublication();
			if (!active) std::this_thread::sleep_for(std::chrono::microseconds(200));
		}
		if (!active) break;
		published = revision;
	}
	const auto [entries, expired] = CountNodes(requests);
	int result = 2;
	if (published != kPublications || entries == 0) {
		std::printf("CONTROL broken: %llu of %llu roots published, %zu cache entries\n", static_cast<unsigned long long>(published),
			static_cast<unsigned long long>(kPublications), entries);
	} else {
		std::puts("CONTROL ok");
		if (entries <= kPublications / 2) {
			std::puts("PASS oms-F9");
			result = 0;
		} else {
			std::printf("BUG oms-F9: expected at most %llu cached nodes after %llu publications of one root, got %zu (%zu expired)\n",
				static_cast<unsigned long long>(kPublications / 2), static_cast<unsigned long long>(kPublications), entries, expired);
			result = 1;
		}
	}
	requests.Stop();
	graph.Shutdown();
	publisher.Shutdown();
	return result;
}

}  // namespace

int main() {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	auto& scheduler = TaskSchedulerManager::GetInstance();
	TaskSchedulerManager::Config config{};
	config.workerCount = 2;
	config.blockingThreadCount = 1;
	config.staticConcurrency = 1;
	config.shaderConcurrency = 1;
	config.reserveRenderCpu = false;
	scheduler.Initialize(config);
	int result = 2;
	try {
		result = Run();
	} catch (const std::exception& error) {
		std::printf("CONTROL broken: %s\n", error.what());
	}
	scheduler.Cleanup();
	return result;
}
