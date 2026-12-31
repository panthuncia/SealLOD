// bruse-F1, the failing draw counts (CPU, no device). IndirectCommandBufferManager grows a workload's capacity by half, to a value
// that is no multiple of its increment (43500 -> 65250), and requests the argument buffer with it. Buffer backings come in powers
// of two (65536 here). BuildIndirectState then asked for the draw count rounded up to the increment (66000), so 65001 to 65250
// draws failed the root. Expected value: a buffer of at least the requested capacity holds every draw, so the root is built.
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include "Scene/Objects/IndirectStateArtifacts.h"
#include <BasicRenderer/Extensions/IndirectCommand.h>
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Resources/Buffers/Buffer.h"

#include "bruse6_test_support.h"

#include <bit>
#include <string>
#include <utility>
#include <vector>

using namespace br::render;

namespace {

constexpr std::uint32_t kMinimumCapacity = 65250;

// A buffer version without a GPU buffer behind it; only its bindless index is read.
std::shared_ptr<PublishedGpuBufferVersion> Version(std::uint32_t stride, std::uint64_t count, std::uint64_t capacity) {
	auto version = std::make_shared<PublishedGpuBufferVersion>();
	version->revision = 1;
	version->elementStride = stride;
	version->elementCount = count;
	version->capacity = capacity;
	version->resource = org::Buffer::CreateSharedUnmaterialized(rhi::ContentLifetime::Persistent, rhi::HeapType::DeviceLocal, stride * capacity);
	version->resource->SetSRVView(org::SRVViewType::Buffer, nullptr, { { org::ShaderVisibleIndexInfo{} } });
	return version;
}

ArtifactPayload BufferFragment(std::shared_ptr<PublishedGpuBufferVersion> version) {
	auto root = std::make_shared<RendererStateFragmentArtifact>();
	root->fragment.payload = ArtifactPayload::Make<PublishedGpuBufferVersion>(std::move(version));
	return ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(root));
}

ArtifactPayload DrawRecords() {
	auto version = Version(sizeof(std::uint32_t), 1, 1);
	auto resources = std::make_shared<PublishedResourceCatalog::ResourceList>();
	resources->push_back(version->resource);
	PublishedResourceKey key;
	key.owner = PublishedFragmentKind::DrawRecords;
	key.usage = PublishedResourceUsage::ShaderResource;
	key.variant = kObjectVisibilityGenerationVariant;
	auto objects = std::make_shared<PublishedObjectBufferState>();
	ObjectBufferDependencyDTO buffer;
	buffer.catalogVariant = kObjectVisibilityGenerationVariant;
	objects->buffers.push_back(buffer);
	objects->versions.push_back(version);
	auto root = std::make_shared<RendererStateFragmentArtifact>();
	root->kind = PublishedFragmentKind::DrawRecords;
	root->catalogEntries.emplace_back(key, std::move(resources));
	root->fragment.payload = ArtifactPayload::Make<PublishedObjectBufferState>(std::move(objects));
	return ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(root));
}

// The indirect root of one workload with `draws` draws of `records` draw records in one view; empty when it was built with them, else why not.
std::string BuildRoot(std::uint32_t draws, std::uint32_t records) {
	const ArtifactKey objects{ ArtifactKind::DrawRecordPage, 0, 0 }, active{ ArtifactKind::ActiveDrawList, 1, 0 },
		arguments{ ArtifactKind::BufferVersion, 1, 1 }, indirect{ ArtifactKind::IndirectWorkload, 0, 0 };
	AsyncStateGraph graph(br::TaskSchedulerManager::GetInstance(), "bruse_IndirectCapacityWindow");
	const auto passThrough = [](const ArtifactBuildContext& context) { return ArtifactBuildResult::Ready(context.input); };
	for (const auto kind : { ArtifactKind::DrawRecordPage, ArtifactKind::ActiveDrawList, ArtifactKind::BufferVersion })
		graph.RegisterProducer(kind, { br::TaskLane::Streaming, br::TaskDomain::General, "PassThrough", passThrough });
	RegisterIndirectStateProducer(graph);

	auto input = std::make_shared<IndirectStateBuildInput>();
	input->viewIDs = { 1 };
	IndirectWorkloadInputDTO workload;
	workload.activeListArtifactKey = active;
	workload.requestedCount = draws;
	workload.residentDrawRecordCount = records;
	workload.logicalEntryCount = draws;
	workload.minimumCapacity = kMinimumCapacity;
	workload.argumentArtifacts.push_back({ 1, arguments });
	input->workloads.push_back(std::move(workload));

	const auto capacity = std::bit_ceil(std::uint64_t{ kMinimumCapacity });
	std::vector<ArtifactRequestResult> requests;  // They keep the versions alive until the root is built.
	requests.push_back(graph.Request(objects, 1, {}, DrawRecords(), 1));
	requests.push_back(graph.Request(active, 1, {}, BufferFragment(Version(sizeof(ActiveDrawEntryDTO), draws, capacity)), 2));
	requests.push_back(graph.Request(arguments, 1, {},
		BufferFragment(Version(sizeof(DispatchMeshIndirectCommand), kMinimumCapacity, capacity)), 3));
	requests.push_back(graph.Request(indirect, 1,
		{ LatestAtLeast(objects, 1, ArtifactReadiness::UploadSubmitted), LatestAtLeast(active, 1, ArtifactReadiness::UploadSubmitted),
			LatestAtLeast(arguments, 1, ArtifactReadiness::UploadSubmitted) },
		ArtifactPayload::Make<IndirectStateBuildInput>(std::move(input)), 4));
	graph.WaitIdle();

	std::string problem;
	const auto snapshot = graph.Snapshot(indirect);
	const auto fragment = snapshot.payload.Get<RendererStateFragmentArtifact>();
	const auto state = fragment ? fragment->fragment.payload.Get<PublishedIndirectState>() : nullptr;
	if (snapshot.readiness != ArtifactReadiness::GpuReady || !state) problem = "not built: " + graph.Diagnose(indirect).error;
	else if (state->workloads.size() != 1 || state->workloads[0].count != draws) problem = "built without all its draws";
	else if (state->workloads[0].capacity < draws || state->workloads[0].capacity > capacity)
		problem = "built with capacity " + std::to_string(state->workloads[0].capacity);
	graph.Shutdown();
	return problem;
}

int Test() {
	auto& scheduler = br::TaskSchedulerManager::GetInstance();
	scheduler.InitializeForPlugin(2);
	const auto below = BuildRoot(64000, 64000), first = BuildRoot(65001, 65001), last = BuildRoot(kMinimumCapacity, kMinimumCapacity);
	// Two records, one of them used again: the list still has the entry of the removed draw.
	const auto reused = BuildRoot(3, 2);
	scheduler.Cleanup();
	if (!bruse::Control(below.empty(), "64000 draws are built")) {
		std::printf("64000 draws: %s\n", below.c_str());
		return bruse::kBroken;
	}
	if (!first.empty() || !last.empty()) {
		std::printf("BUG F1: expected roots of 65001 and 65250 draws; 65001: %s; 65250: %s\n",
			first.empty() ? "built" : first.c_str(), last.empty() ? "built" : last.c_str());
		return bruse::kBug;
	}
	if (!reused.empty()) {
		std::printf("BUG: expected a root of 3 list entries with 2 draw records, one of the entries of a removed draw: %s\n", reused.c_str());
		return bruse::kBug;
	}
	return bruse::kPass;
}

} // namespace

int main() { return bruse::Run(&Test); }
