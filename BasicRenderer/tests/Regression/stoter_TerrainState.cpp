// Review 2026-12-26, area stoter, finding F1: a terrain layer's normal map whose image arrives after the terrain is activated.
// BasicRenderer's TerrainState producer (Terrain/Residency/TerrainStateArtifacts.cpp) binds it into the layer rows; the rows it
// asks to be uploaded must rebuild z from x and y (normalChannels {0, 1, 4}), because a streamed map may be stored with two
// channels, whose z reads -1 (TerrainRows.h, kTerrainLayerNormalChannels). No device: a fake producer stands in for the buffer
// build and captures the rows, another for the texture binding. Modelled on BasicRenderer/tests/ModulePublicationTests.cpp.
// Returns 0 pass, 1 bug, 2 broken control or setup.
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Assets/Textures/Streaming/TextureBindingArtifacts.h"
#include "Render/Runtime/IUploadService.h"
#include "Terrain/Residency/TerrainStateArtifacts.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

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

constexpr std::uint32_t kInvalid = 0xffffffffu, kNormalImage = 1234, kNormalSampler = 7, kStreamingID = 55;

int Run() {
	auto& scheduler = TaskSchedulerManager::GetInstance();
	AsyncStateGraph graph(scheduler, "stoter_TerrainState");
	RendererStatePublisher publisher(2);
	RendererStateRequestService requests(graph, publisher);

	std::mutex mutex;
	std::vector<TerrainLayerGPU> published; // the last layer rows asked for
	graph.RegisterProducer(ArtifactKind::BufferVersion, {
		TaskLane::FrameCritical, TaskDomain::GpuBufferBuild, "FakeBufferVersion",
		[&](const ArtifactBuildContext& context) {
			const auto input = context.input.Get<VersionedGpuBufferBuildInput>();
			if (!input) return ArtifactBuildResult::Failure("no buffer input");
			if (context.key.variantID == kTerrainLayersVariant) {
				const auto bytes = input->image ? input->image->Materialize() : std::make_shared<const std::vector<std::byte>>(input->bytes);
				std::vector<TerrainLayerGPU> rows(bytes->size() / sizeof(TerrainLayerGPU));
				if (!rows.empty()) std::memcpy(rows.data(), bytes->data(), rows.size() * sizeof(TerrainLayerGPU));
				std::scoped_lock lock(mutex);
				published = std::move(rows);
			}
			// Without a resource, the terrain state itself fails after it has asked for the rows, which is all the test reads.
			auto fragment = std::make_shared<RendererStateFragmentArtifact>();
			fragment->kind = PublishedFragmentKind::Terrain;
			fragment->publishRoot = false;
			fragment->fragment.revision = context.revision;
			fragment->fragment.payload = ArtifactPayload::Make<PublishedGpuBufferVersion>(std::make_shared<PublishedGpuBufferVersion>());
			return ArtifactBuildResult::Ready(ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(fragment)));
		} });
	// The normal map's image, streamed in. The producer only copies the pointer; nothing dereferences it here.
	static int imageStorage = 0;
	const std::shared_ptr<org::PixelBuffer> image(std::shared_ptr<void>(&imageStorage, [](void*) {}), reinterpret_cast<org::PixelBuffer*>(&imageStorage));
	graph.RegisterProducer(ArtifactKind::TextureBinding, {
		TaskLane::Streaming, TaskDomain::TextureProcessing, "FakeTextureBinding",
		[image](const ArtifactBuildContext& context) {
			auto binding = std::make_shared<PublishedTextureBinding>();
			binding->streamingTextureID = kStreamingID;
			binding->bindingRevision = context.revision;
			binding->imageDescriptorIndex = kNormalImage;
			binding->samplerDescriptorIndex = kNormalSampler;
			binding->image = image;
			return ArtifactBuildResult::Ready(ArtifactPayload::Make<PublishedTextureBinding>(std::move(binding)));
		} });
	RegisterTerrainStateProducer(graph);

	const auto uploads = std::make_shared<NullUploads>();
	const auto makeFamily = [&](std::uint64_t variant, const char* name, std::uint32_t stride) {
		return std::make_shared<VersionedBufferFamily>(requests.VersionedBuffers(), VersionedBufferFamily::Config{
			{ ArtifactKind::BufferVersion, 0, variant }, name, stride, false, false, PublishedFragmentKind::Terrain,
			PublishedResourceUsage::ShaderResource, variant });
	};
	const auto layerFamily = makeFamily(kTerrainLayersVariant, "Test::Layers", sizeof(TerrainLayerGPU));
	const auto otherFamily = makeFamily(kTerrainSetsVariant, "Test::Sets", sizeof(TerrainSetGPU));

	const ArtifactAddress bindingAddress{ ArtifactKind::TextureBinding, kStreamingID, 0 };
	if (!graph.Request(bindingAddress, 1)) {
		std::puts("SETUP failed: the texture binding was rejected");
		return 2;
	}
	graph.WaitIdle();

	// One layer as TerrainManager::SetActiveTerrain leaves it when the normal map has no image yet (MakeFallbackLayer): no
	// texture, channels {0, 1, 2}.
	TerrainLayerGPU row{};
	row.diffuseTextureIndex = row.diffuseSamplerIndex = kInvalid;
	row.normalTextureIndex = row.normalSamplerIndex = kInvalid;
	row.heightTextureIndex = row.heightSamplerIndex = kInvalid;
	row.rmaosTextureIndex = row.rmaosSamplerIndex = kInvalid;
	row.stochasticLayerIndex = kInvalid;
	row.normalChannels = { 0u, 1u, 2u };
	row.normalStreamingTextureID = kStreamingID;

	const std::vector<TerrainSetGPU> sets(1);
	const auto setsRequest = otherFamily->RequestSnapshot(requests, uploads, 1, std::as_bytes(std::span(sets)), sets.size());
	auto input = std::make_shared<TerrainStateBuildInput>();
	input->terrainGeneration = 1;
	input->bufferVersions.fill(setsRequest.version); // stands in for the five buffers the test does not read
	input->baseLayers = { row };
	input->textureTargets = { { bindingAddress, 0, TerrainTextureTargetSlot::Normal } };
	input->requestService = &requests;
	input->uploadOwner = uploads;
	input->uploadService = uploads.get();
	input->layerBufferFamily = layerFamily;
	std::vector<ArtifactRequirement> requirements{ Exact(setsRequest.version, ArtifactReadiness::UploadSubmitted),
		Latest(bindingAddress, ArtifactReadiness::UploadSubmitted, DependencyPolicy::Optional) };
	const auto stateRequest = requests.Request({ ArtifactKind::TerrainState, 0, 1 }, 1, std::move(requirements),
		ArtifactPayload::Make<TerrainStateBuildInput>(std::move(input)), 1);

	TerrainLayerGPU result{};
	bool bound = false;
	for (int attempt = 0; attempt < 5000 && !bound; ++attempt) {
		{
			std::scoped_lock lock(mutex);
			if (published.size() == 1 && published[0].normalTextureIndex == kNormalImage) {
				result = published[0];
				bound = true;
			}
		}
		if (!bound) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	requests.Stop();
	graph.Shutdown();
	publisher.Shutdown();

	if (!setsRequest || !stateRequest || !bound || result.normalSamplerIndex != kNormalSampler || result.normalStreamingTextureID != kStreamingID) {
		std::printf("CONTROL broken: the published row does not hold the streamed normal map (requests %d %d, bound %d)\n", bool(setsRequest), bool(stateRequest), bound);
		return 2;
	}
	std::puts("CONTROL ok");
	const auto& channels = result.normalChannels;
	if (channels.x != 0u || channels.y != 1u || channels.z != 4u) {
		std::printf("BUG F1: expected normalChannels {0, 1, 4}, got {%u, %u, %u}\n", channels.x, channels.y, channels.z);
		return 1;
	}
	std::puts("PASS F1");
	return 0;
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
	int result = 2;
	try {
		result = Run();
	} catch (const std::exception& e) {
		std::printf("SETUP failed: %s\n", e.what());
	}
	scheduler.Cleanup();
	return result;
}
