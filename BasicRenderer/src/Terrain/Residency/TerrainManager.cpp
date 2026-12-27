#include <BasicRenderer/Assets/TexturePipeline.h>
#include "Terrain/Residency/TerrainManager.h"
#include <ORGTerrainRVT/Terrain.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string_view>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

#include <spdlog/spdlog.h>
#include <BasicTelemetry/Telemetry.h>

#include "../generated/BuiltinResources.h"
#include "Assets/Textures/TextureFactory.h"
#include "Integrations/Materials/Store/MaterialManager.h"
#include "Runtime/Settings/SettingsManager.h"
#include "Assets/Textures/Streaming/TextureStreamingManager.h"
#include "Render/MemoryIntrospectionAPI.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include "Terrain/Residency/TerrainStateArtifacts.h"
#include "Assets/Textures/Streaming/TextureBindingArtifacts.h"
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Render/Runtime/IUploadService.h"
#include "Render/Runtime/IDescriptorService.h"
#include <BasicRenderer/Extensions/Resources/PublishedStateResourceResolver.h>
#include "Integrations/Terrain/BrTerrainLayerList.h"

namespace {
    constexpr std::uint32_t kInvalidDescriptor = 0xffffffffu;
    // Layer textures stream by feedback, which RVT generation records only while it renders pages; a page that was
    // short of a mip asks again until it arrives (TerrainRvtRefreshStalePagesCS). Keep a modest guaranteed floor so a
    // newly exposed page never renders from a one-mip image while its finer mips load.
    constexpr std::uint32_t kTerrainTextureMaximumResidentTopMip = 2u;
    // SARP_TERRAIN_TEXTURE_FLOOR_MIP=<n>: debug override of that floor (a coarse floor makes RVT pages render short of
    // mips at any camera, which exercises the page refresh).
    std::uint32_t TerrainTextureMaximumResidentTopMip()
    {
        static const std::uint32_t floorMip = [] {
            const char* value = std::getenv("SARP_TERRAIN_TEXTURE_FLOOR_MIP");
            return value && value[0] ? static_cast<std::uint32_t>(std::atoi(value)) : kTerrainTextureMaximumResidentTopMip;
        }();
        return floorMip;
    }

    bool TerrainTextureDiagnosticsEnabled()
    {
        static const bool enabled = [] {
            const auto envEnabled = [](const char* name) {
                char* rawValue = nullptr;
                std::size_t valueLength = 0;
                if (_dupenv_s(&rawValue, &valueLength, name) != 0 || rawValue == nullptr) {
                    return false;
                }
                const std::unique_ptr<char, decltype(&std::free)> valueStorage{ rawValue, &std::free };
                const std::string_view value{ valueStorage.get() };
                return !(value == "0" || value == "false" || value == "FALSE" || value == "off" || value == "OFF");
            };
            return envEnabled("SARP_TERRAIN_TEXTURE_DIAGNOSTICS") ||
                envEnabled("SARP_TERRAIN_LAYER_DIAGNOSTICS");
        }();
        return enabled;
    }

    const char* TerrainTextureSlotName(std::uint32_t slot)
    {
        switch (slot) {
        case 0u:
            return "diffuse";
        case 1u:
            return "normal";
        case 2u:
            return "height";
        default:
            return "unknown";
        }
    }

    void LogTerrainTextureState(
        std::string_view event,
        std::uint32_t layerIndex,
        std::uint32_t slot,
        const std::shared_ptr<TextureAsset>& texture,
        std::uint32_t textureIndex = kInvalidDescriptor,
        std::uint32_t samplerIndex = kInvalidDescriptor)
    {
        if (!TerrainTextureDiagnosticsEnabled()) {
            return;
        }

        if (!texture) {
            spdlog::info(
                "TerrainManager: terrain texture state event={} layer={} slot={} texture=null textureIndex={} samplerIndex={}",
                event,
                layerIndex,
                TerrainTextureSlotName(slot),
                textureIndex,
                samplerIndex);
            return;
        }

        const auto info = texture->GetPendingDebugInfo();
        spdlog::info(
            "TerrainManager: terrain texture state event={} layer={} slot={} texturePtr={} label='{}' debugName='{}' source='{}' file='{}' initial='{}' streamingID={} textureIndex={} samplerIndex={} usable={} final={} placeholder={} pending={} needsReload={} cacheArtifact={} requestedTopMip={} pendingTopMip={} residentTopMip={} residentMipCount={} totalMipCount={} stateRevision={} bindingRevision={} loadPath={} uploadPath={} processing={} reload={} directStorage={} directStorageTargetTopMip={}",
            event,
            layerIndex,
            TerrainTextureSlotName(slot),
            static_cast<const void*>(texture.get()),
            info.label,
            info.debugName,
            info.sourceIdentity,
            info.filePath,
            info.initialData,
            info.streamingTextureID,
            textureIndex,
            samplerIndex,
            info.hasUsableImage ? 1 : 0,
            info.hasFinalImage ? 1 : 0,
            info.hasPlaceholder ? 1 : 0,
            texture->HasPendingUploadWork() ? 1 : 0,
            info.needsStreamingReload ? 1 : 0,
            info.isProcessingCacheArtifact ? 1 : 0,
            info.requestedTopMip,
            info.pendingTopMip,
            info.residentTopMip,
            info.residentMipCount,
            info.totalMipCount,
            info.stateRevision,
            info.bindingRevision,
            info.loadPath,
            info.uploadPath,
            info.processingState,
            info.reloadState,
            info.directStorageState,
            info.directStorageTargetTopMip);
    }

    TerrainRegionGPU MakeFallbackRegion()
    {
        TerrainRegionGPU result{};
        result.weightSampleSide = 19;
        result.weightSamplesPerLayer = result.weightSampleSide * result.weightSampleSide;
        return result;
    }

    TerrainLayerRefGPU MakeFallbackLayerRef()
    {
        return TerrainLayerRefGPU{};
    }

    std::uint32_t MakeFallbackWeightBlock()
    {
        return 0u;
    }

    TerrainLayerGPU MakeFallbackLayer()
    {
        TerrainLayerGPU result{};
        result.diffuseTextureIndex = kInvalidDescriptor;
        result.diffuseSamplerIndex = kInvalidDescriptor;
        result.normalTextureIndex = kInvalidDescriptor;
        result.normalSamplerIndex = kInvalidDescriptor;
        result.heightTextureIndex = kInvalidDescriptor;
        result.heightSamplerIndex = kInvalidDescriptor;
        result.rmaosTextureIndex = kInvalidDescriptor;
        result.rmaosSamplerIndex = kInvalidDescriptor;
        result.stochasticLayerIndex = kInvalidDescriptor;
        result.normalChannels = { 0u, 1u, 2u };
        result.fallbackColor = { 0.45f, 0.42f, 0.36f, 1.0f };
        result.uvScale = kDefaultTerrainLayerUvScale;
        result.heightScale = 1.0f;
        result.roughnessScale = 1.0f;
        result.specularLevel = 0.04f;
        {
            const MaterialGlint glint{};
            result.glintDensity = glint.density;
            result.glintMicroRoughness = glint.microRoughness;
            result.glintFilterWidth = glint.filterWidth;
        }
        return result;
    }

    TerrainStochasticLayerGPU MakeFallbackStochasticLayer()
    {
        TerrainStochasticLayerGPU result{};
        result.diffuseGaussianTextureIndex = kInvalidDescriptor;
        result.diffuseInverseLutTextureIndex = kInvalidDescriptor;
        result.diffuseInverseLutSamplerIndex = kInvalidDescriptor;
        result.normalGaussianTextureIndex = kInvalidDescriptor;
        result.normalInverseLutTextureIndex = kInvalidDescriptor;
        result.normalInverseLutSamplerIndex = kInvalidDescriptor;
        result.heightGaussianTextureIndex = kInvalidDescriptor;
        result.heightInverseLutTextureIndex = kInvalidDescriptor;
        result.heightInverseLutSamplerIndex = kInvalidDescriptor;
        result.stochasticScale = kDefaultTerrainStochasticScale;
        result.diffuseLutHeight = 1.0f;
        result.normalLutHeight = 1.0f;
        result.heightLutHeight = 1.0f;
        result.diffuseColorSpaceOrigin = { 0.0f, 0.0f, 0.0f, 0.0f };
        result.diffuseColorSpaceVector0 = { 1.0f, 0.0f, 0.0f, 0.0f };
        result.diffuseColorSpaceVector1 = { 0.0f, 1.0f, 0.0f, 0.0f };
        result.diffuseColorSpaceVector2 = { 0.0f, 0.0f, 1.0f, 0.0f };
        return result;
    }

    TerrainSetGPU MakeEmptySet()
    {
        TerrainSetGPU result{};
        result.regionSizeWorld = kDefaultTerrainRegionSizeWorld;
        return result;
    }

    std::vector<TerrainRegionGPU> BuildDenseRegions(
        const std::vector<TerrainRegionDesc>& source,
        std::int32_t& minRegionX,
        std::int32_t& minRegionY,
        std::uint32_t& regionCountX,
        std::uint32_t& regionCountY)
    {
        if (source.empty()) {
            minRegionX = 0;
            minRegionY = 0;
            regionCountX = 0;
            regionCountY = 0;
            return {};
        }

        std::int32_t maxRegionX = std::numeric_limits<std::int32_t>::min();
        std::int32_t maxRegionY = std::numeric_limits<std::int32_t>::min();
        minRegionX = std::numeric_limits<std::int32_t>::max();
        minRegionY = std::numeric_limits<std::int32_t>::max();
        for (const auto& region : source) {
            minRegionX = (std::min)(minRegionX, region.regionX);
            minRegionY = (std::min)(minRegionY, region.regionY);
            maxRegionX = (std::max)(maxRegionX, region.regionX);
            maxRegionY = (std::max)(maxRegionY, region.regionY);
        }

        regionCountX = static_cast<std::uint32_t>(maxRegionX - minRegionX + 1);
        regionCountY = static_cast<std::uint32_t>(maxRegionY - minRegionY + 1);
        std::vector<TerrainRegionGPU> dense(static_cast<std::size_t>(regionCountX) * regionCountY, MakeFallbackRegion());

        for (const auto& region : source) {
            const auto localX = static_cast<std::uint32_t>(region.regionX - minRegionX);
            const auto localY = static_cast<std::uint32_t>(region.regionY - minRegionY);
            const auto index = static_cast<std::size_t>(localY) * regionCountX + localX;
            auto& out = dense[index];
            out.regionX = region.regionX;
            out.regionY = region.regionY;
            out.layerRefStart = region.layerRefStart;
            out.layerRefCount = region.layerRefCount;
            out.weightBlockStart = region.weightBlockStart;
            out.weightSampleSide = region.weightSampleSide;
            out.weightSamplesPerLayer = region.weightSampleSide * region.weightSampleSide;
            out.surfaceHeightWord = region.surfaceHeightStart; // the source's until PackTerrainWeightBlocks moves it
        }

        return dense;
    }

    std::uint32_t UnpackTerrainWeightByte(const std::vector<std::uint32_t>& packedBlocks, std::size_t layerWordBase, std::size_t sampleIndex)
    {
        const std::size_t wordIndex = layerWordBase + sampleIndex / 4u;
        if (wordIndex >= packedBlocks.size()) {
            return 0u;
        }

        const std::uint32_t packed = packedBlocks[wordIndex];
        return (packed >> ((sampleIndex & 3u) * 8u)) & 0xFFu;
    }

    std::vector<std::uint32_t> PackTerrainWeightBlocks(
        const std::vector<std::uint32_t>& packedBlocks,
        std::vector<TerrainRegionGPU>& regions)
    {
        if (packedBlocks.empty()) {
            return std::vector<std::uint32_t>{ MakeFallbackWeightBlock() };
        }

        std::vector<std::uint32_t> result;
        result.reserve(packedBlocks.size());

        // A region's base surface lattice (TerrainRegionDesc::surfaceHeightStart): moved after the weights, whole words.
        const auto packHeights = [&](TerrainRegionGPU& region) {
            const std::uint32_t start = region.surfaceHeightWord;
            region.surfaceHeightWord = 0u;
            if (start == 0u || start - 1u >= packedBlocks.size()) {
                return;
            }
            const std::uint32_t sideWord = packedBlocks[start - 1u];
            const std::uint32_t side = sideWord & org::terrain::gpu::TERRAIN_SURFACE_SIDE_MASK;
            const std::size_t words = 1u + static_cast<std::size_t>(side) * side * ((sideWord & org::terrain::gpu::TERRAIN_SURFACE_FLAG_COLORS) != 0u ? 2u : 1u);
            if (side < 3u || start - 1u + words > packedBlocks.size()) {
                return;
            }
            region.surfaceHeightWord = static_cast<std::uint32_t>(result.size()) + 1u;
            result.insert(result.end(), packedBlocks.begin() + (start - 1u), packedBlocks.begin() + (start - 1u + words));
        };

        for (auto& region : regions) {
            const std::uint32_t sampleSide = region.weightSampleSide;
            const std::uint32_t samplesPerLayer = sampleSide * sampleSide;
            region.weightSamplesPerLayer = samplesPerLayer;
            packHeights(region);
            if (region.layerRefCount == 0u || samplesPerLayer == 0u) {
                region.weightBlockStart = 0u;
                continue;
            }

            const std::size_t packedWordsPerLayer = (static_cast<std::size_t>(samplesPerLayer) + 3u) / 4u;
            const std::size_t packedRegionBase = region.weightBlockStart;
            region.weightBlockStart = static_cast<std::uint32_t>(result.size() * 4u);
            const std::size_t regionSampleCount =
                static_cast<std::size_t>(region.layerRefCount) * samplesPerLayer;
            result.resize(result.size() + (regionSampleCount + 3u) / 4u, 0u);

            for (std::uint32_t localLayer = 0; localLayer < region.layerRefCount; ++localLayer) {
                const std::size_t srcLayerBase = packedRegionBase + static_cast<std::size_t>(localLayer) * packedWordsPerLayer;
                const std::size_t dstLayerBase =
                    static_cast<std::size_t>(region.weightBlockStart) +
                    static_cast<std::size_t>(localLayer) * samplesPerLayer;
                for (std::uint32_t sampleIndex = 0; sampleIndex < samplesPerLayer; ++sampleIndex) {
                    const std::size_t dstSample = dstLayerBase + sampleIndex;
                    result[dstSample / 4u] |=
                        UnpackTerrainWeightByte(packedBlocks, srcLayerBase, sampleIndex)
                        << ((dstSample & 3u) * 8u);
                }
            }
        }

        if (result.empty()) {
            result.push_back(MakeFallbackWeightBlock());
        }
        return result;
    }

    bool UploadTerrainTexture(
        const std::shared_ptr<TextureAsset>& texture,
        TextureFactory* textureFactory,
        MaterialManager* materialManager,
		org::runtime::IDescriptorService& descriptorService,
        std::shared_ptr<org::ResourceGroup>& textureGroup,
        std::vector<std::shared_ptr<TextureAsset>>& retainedTextures,
        bool generateMipmaps,
        std::uint32_t& textureIndex,
        std::uint32_t& samplerIndex,
        bool streamMips = false)
    {
        textureIndex = kInvalidDescriptor;
        samplerIndex = kInvalidDescriptor;
        if (!texture) {
            return false;
        }

		// Layer textures (streamMips) are sampled through their stable streaming IDs and stream by feedback. The
		// stochastic Gaussian and inverse-LUT textures are sampled through raw descriptors with no streaming ID, so they
		// keep their complete mip chains.
		// SARP_TERRAIN_TEXTURES_FULL=1: debug reference, every terrain texture keeps its complete mip chain.
		static const bool fullResidency = [] { const char* v = std::getenv("SARP_TERRAIN_TEXTURES_FULL"); return v && v[0] == '1'; }();
		texture->SetMipStreamingSuppressed(!streamMips || fullResidency);
        texture->SetGenerateMipmaps(generateMipmaps);
        if (textureFactory) {
            if (materialManager) {
                materialManager->RegisterStreamingTexture(texture, *textureFactory);
            }
            else {
                br::textures::LoadTexture(texture, {});
            }
        }
        if (auto image = texture->ImagePtr()) {
            textureIndex = image->GetSRVInfo(0).slot.index;
            samplerIndex = texture->SamplerDescriptorIndex(descriptorService);
            if (texture->IsUsingFallbackImage()) {
                static std::atomic_uint32_t fallbackImageWarningCount{ 0 };
                const uint32_t warningIndex = fallbackImageWarningCount.fetch_add(1, std::memory_order_relaxed);
                if (warningIndex < 64u) {
                    const auto info = texture->GetPendingDebugInfo();
                    spdlog::warn(
                        "TerrainManager: terrain texture bound fallback image label='{}' source='{}' file='{}' streamingID={} textureIndex={} samplerIndex={} requestedTopMip={} pendingTopMip={} residentTopMip={} hasPlaceholder={} processing={} reload={} directStorage={}",
                        info.label,
                        info.sourceIdentity,
                        info.filePath,
                        info.streamingTextureID,
                        textureIndex,
                        samplerIndex,
                        info.requestedTopMip,
                        info.pendingTopMip,
                        info.residentTopMip,
                        info.hasPlaceholder,
                        info.processingState,
                        info.reloadState,
                        info.directStorageState);
                }
            }
            // Passes read terrain textures bindlessly and don't declare them to the graph, like material textures.
            // So each image must be one the texture transfer service already left in its shader-read state.
            org::RequireUndeclaredShaderRead(*image);
            textureGroup->AddResource(image);
            retainedTextures.push_back(texture);
            return true;
        }
        const auto info = texture->GetPendingDebugInfo();
        if (texture->HasPendingUploadWork()) {
            static std::atomic_uint32_t pendingImageDebugCount{ 0 };
            const uint32_t debugIndex = pendingImageDebugCount.fetch_add(1, std::memory_order_relaxed);
            if (debugIndex < 64u) {
                spdlog::debug(
                    "TerrainManager: terrain texture image pending after upload/register label='{}' source='{}' file='{}' initial='{}' streamingID={} requestedTopMip={} pendingTopMip={} residentTopMip={} residentMipCount={} totalMipCount={} processing={} reload={} directStorage={}",
                    info.label,
                    info.sourceIdentity,
                    info.filePath,
                    info.initialData,
                    info.streamingTextureID,
                    info.requestedTopMip,
                    info.pendingTopMip,
                    info.residentTopMip,
                    info.residentMipCount,
                    info.totalMipCount,
                    info.processingState,
                    info.reloadState,
                    info.directStorageState);
            }
        }
        else {
            static std::atomic_uint32_t missingImageWarningCount{ 0 };
            const uint32_t warningIndex = missingImageWarningCount.fetch_add(1, std::memory_order_relaxed);
            if (warningIndex < 64u) {
                spdlog::warn(
                    "TerrainManager: terrain texture has no image after upload/register label='{}' source='{}' file='{}' initial='{}' streamingID={} requestedTopMip={} pendingTopMip={} residentTopMip={} residentMipCount={} totalMipCount={} hasFinal={} hasPlaceholder={} processing={} reload={} directStorage={}",
                    info.label,
                    info.sourceIdentity,
                    info.filePath,
                    info.initialData,
                    info.streamingTextureID,
                    info.requestedTopMip,
                    info.pendingTopMip,
                    info.residentTopMip,
                    info.residentMipCount,
                    info.totalMipCount,
                    info.hasFinalImage,
                    info.hasPlaceholder,
                    info.processingState,
                    info.reloadState,
                    info.directStorageState);
            }
        }
        return false;
    }

    std::uint32_t TerrainStreamingTextureID(const std::shared_ptr<TextureAsset>& texture)
    {
        return texture ? texture->GetStreamingTextureID() : 0u;
    }

}

std::unique_ptr<TerrainManager> TerrainManager::CreateUnique()
{
    return std::unique_ptr<TerrainManager>(new TerrainManager());
}

TerrainManager::TerrainManager()
{
    m_sets = DynamicStructuredBuffer<TerrainSetGPU>::CreateShared(1, std::string(org::terrain::res::Sets), true);
    m_layers = DynamicStructuredBuffer<TerrainLayerGPU>::CreateShared(1, std::string(org::terrain::res::Layers), true);
    m_stochasticLayers = DynamicStructuredBuffer<TerrainStochasticLayerGPU>::CreateShared(1, std::string(org::terrain::res::StochasticLayers), true);
    m_layerRefs = DynamicStructuredBuffer<TerrainLayerRefGPU>::CreateShared(1, std::string(org::terrain::res::LayerRefs), true);
    m_regions = DynamicStructuredBuffer<TerrainRegionGPU>::CreateShared(1, std::string(org::terrain::res::Regions), true);
    m_weightBlocks = DynamicStructuredBuffer<std::uint32_t>::CreateShared(1, std::string(org::terrain::res::WeightBlocks), true);
    m_textureGroup = std::make_shared<org::ResourceGroup>("Builtin::Terrain::TextureGroup");
    org::memory::SetResourceUsageHint(*m_sets, "Terrain material buffers");
    org::memory::SetResourceUsageHint(*m_layers, "Terrain material buffers");
    org::memory::SetResourceUsageHint(*m_stochasticLayers, "Terrain material buffers");
    org::memory::SetResourceUsageHint(*m_layerRefs, "Terrain material buffers");
    org::memory::SetResourceUsageHint(*m_regions, "Terrain material buffers");
    org::memory::SetResourceUsageHint(*m_weightBlocks, "Terrain material buffers");
    m_sets->UpdateAt(0u, MakeEmptySet());
    m_layers->UpdateAt(0u, MakeFallbackLayer());
    m_stochasticLayers->UpdateAt(0u, MakeFallbackStochasticLayer());
    m_layerRefs->UpdateAt(0u, MakeFallbackLayerRef());
    m_regions->UpdateAt(0u, MakeFallbackRegion());
    m_weightBlocks->UpdateAt(0u, MakeFallbackWeightBlock());
	const auto source = br::render::PublishedStateSource::ProcessSource();
	const auto makeResolver = [&](std::uint64_t variant, const std::shared_ptr<org::Resource>& fallback) {
		return std::make_shared<PublishedStateResourceResolver>(source,
			br::render::PublishedResourceKey{
				br::render::PublishedFragmentKind::Terrain,
				br::render::PublishedResourceUsage::ShaderResource, 0, 0, variant },
			fallback, false);
	};
	m_terrainResolvers = {
		makeResolver(br::render::kTerrainSetsVariant, m_sets),
		makeResolver(br::render::kTerrainLayersVariant, m_layers),
		makeResolver(br::render::kTerrainStochasticLayersVariant, m_stochasticLayers),
		makeResolver(br::render::kTerrainLayerRefsVariant, m_layerRefs),
		makeResolver(br::render::kTerrainRegionsVariant, m_regions),
		makeResolver(br::render::kTerrainWeightBlocksVariant, m_weightBlocks),
		makeResolver(br::render::kTerrainTextureGroupVariant, std::shared_ptr<org::Resource>{})
	};
}

std::uint32_t TerrainManager::SetActiveTerrain(const TerrainMaterialDesc& desc, TextureFactory* textureFactory, MaterialManager* materialManager)
{
    if (!m_descriptorService) {
        throw std::runtime_error("TerrainManager: descriptor service unavailable while activating terrain");
    }
    const auto totalBegin = std::chrono::steady_clock::now();
    ClearActiveTerrain();
    m_textureStreamingManager = materialManager ? materialManager->GetTextureStreamingManager() : nullptr;
    const std::uint64_t terrainGeneration = m_terrainGeneration;

    const auto denseBegin = std::chrono::steady_clock::now();
    std::int32_t minRegionX = 0;
    std::int32_t minRegionY = 0;
    std::uint32_t regionCountX = 0;
    std::uint32_t regionCountY = 0;
    auto denseRegions = BuildDenseRegions(desc.regions, minRegionX, minRegionY, regionCountX, regionCountY);
    if (denseRegions.empty()) {
        denseRegions.push_back(MakeFallbackRegion());
    }
    const auto denseEnd = std::chrono::steady_clock::now();

    const std::uint32_t layerCount = (std::max)(1u, static_cast<std::uint32_t>(desc.layers.size()));
    m_layers->Resize(layerCount);
    std::vector<TerrainLayerGPU> layers;
    layers.reserve(layerCount);
    std::vector<TerrainStochasticLayerGPU> stochasticLayers;
    stochasticLayers.reserve(desc.layers.size());
    std::uint32_t snowLayerCount = 0;
    std::uint32_t stochasticLayerCount = 0;
    struct PendingTerrainTextureBinding {
        std::uint32_t layerIndex = 0;
        TerrainTextureSlot slot = TerrainTextureSlot::Diffuse;
        std::shared_ptr<TextureAsset> texture;
    };
    std::vector<PendingTerrainTextureBinding> pendingTextureBindings;
    std::uint32_t sourceDiffuseLayerCount = 0;
    std::uint32_t uploadedDiffuseLayerCount = 0;
    std::uint32_t sourceNormalLayerCount = 0;
    std::uint32_t uploadedNormalLayerCount = 0;
    std::uint32_t sourceHeightLayerCount = 0;
    std::uint32_t uploadedHeightLayerCount = 0;
    std::uint32_t sourceRmaosLayerCount = 0;
    std::uint32_t uploadedRmaosLayerCount = 0;
    std::uint32_t diffuseAlphaHeightLayerCount = 0;
    const auto layersBegin = std::chrono::steady_clock::now();
    for (std::uint32_t i = 0; i < layerCount; ++i) {
        TerrainLayerGPU layer = MakeFallbackLayer();
        if (i < desc.layers.size()) {
            const auto& source = desc.layers[i];
            layer.fallbackColor = { source.fallbackColor.x, source.fallbackColor.y, source.fallbackColor.z, source.fallbackColor.w };
            layer.uvScale = source.uvScale;
            layer.flags = source.flags;
            layer.roughnessScale = source.roughnessScale;
            layer.specularLevel = source.specularLevel;
            layer.glintDensity = source.glint.density;
            layer.glintMicroRoughness = source.glint.microRoughness;
            layer.glintFilterWidth = source.glint.filterWidth;
            if ((source.flags & TERRAIN_LAYER_FLAG_SNOW) != 0u) {
                ++snowLayerCount;
            }
            if (source.diffuse) {
                ++sourceDiffuseLayerCount;
            }
            if ((source.flags & TERRAIN_LAYER_FLAG_HEIGHT_FROM_DIFFUSE_ALPHA) != 0u) {
                ++diffuseAlphaHeightLayerCount;
            }
            if (UploadTerrainTexture(
                source.diffuse,
                textureFactory,
                materialManager,
                *m_descriptorService,
                m_textureGroup,
                m_layerTextures,
                true,
                layer.diffuseTextureIndex,
                layer.diffuseSamplerIndex,
                true)) {
                ++uploadedDiffuseLayerCount;
            }
            layer.diffuseStreamingTextureID = TerrainStreamingTextureID(source.diffuse);
            LogTerrainTextureState(
                "initial-layer-upload",
                i,
                static_cast<std::uint32_t>(TerrainTextureSlot::Diffuse),
                source.diffuse,
                layer.diffuseTextureIndex,
                layer.diffuseSamplerIndex);
            if (source.diffuse) {
                pendingTextureBindings.push_back({ i, TerrainTextureSlot::Diffuse, source.diffuse });
            }
            if (source.normal) {
                ++sourceNormalLayerCount;
            }
            if (UploadTerrainTexture(
                    source.normal,
                    textureFactory,
                    materialManager,
                    *m_descriptorService,
                    m_textureGroup,
                    m_layerTextures,
                    true,
                    layer.normalTextureIndex,
                    layer.normalSamplerIndex,
                    true)) {
                layer.normalChannels = kTerrainLayerNormalChannels;
                ++uploadedNormalLayerCount;
            }
            layer.normalStreamingTextureID = TerrainStreamingTextureID(source.normal);
            LogTerrainTextureState(
                "initial-layer-upload",
                i,
                static_cast<std::uint32_t>(TerrainTextureSlot::Normal),
                source.normal,
                layer.normalTextureIndex,
                layer.normalSamplerIndex);
            if (source.normal) {
                pendingTextureBindings.push_back({ i, TerrainTextureSlot::Normal, source.normal });
            }
            if (source.height) {
                ++sourceHeightLayerCount;
            }
            if (UploadTerrainTexture(
                source.height,
                textureFactory,
                materialManager,
                *m_descriptorService,
                m_textureGroup,
                m_layerTextures,
                true,
                layer.heightTextureIndex,
                layer.heightSamplerIndex,
                true)) {
                ++uploadedHeightLayerCount;
            }
            layer.heightStreamingTextureID = TerrainStreamingTextureID(source.height);
            LogTerrainTextureState(
                "initial-layer-upload",
                i,
                static_cast<std::uint32_t>(TerrainTextureSlot::Height),
                source.height,
                layer.heightTextureIndex,
                layer.heightSamplerIndex);
            if (source.height) {
                pendingTextureBindings.push_back({ i, TerrainTextureSlot::Height, source.height });
            }
            if (source.rmaos) {
                ++sourceRmaosLayerCount;
            }
            if (UploadTerrainTexture(
                source.rmaos,
                textureFactory,
                materialManager,
                *m_descriptorService,
                m_textureGroup,
                m_layerTextures,
                true,
                layer.rmaosTextureIndex,
                layer.rmaosSamplerIndex,
                true)) {
                ++uploadedRmaosLayerCount;
            }
            layer.rmaosStreamingTextureID = TerrainStreamingTextureID(source.rmaos);
            LogTerrainTextureState(
                "initial-layer-upload",
                i,
                static_cast<std::uint32_t>(TerrainTextureSlot::RMAOS),
                source.rmaos,
                layer.rmaosTextureIndex,
                layer.rmaosSamplerIndex);
            if (source.rmaos) {
                pendingTextureBindings.push_back({ i, TerrainTextureSlot::RMAOS, source.rmaos });
            }

            TerrainStochasticLayerGPU stochastic = MakeFallbackStochasticLayer();
            stochastic.stochasticScale = source.stochastic.scale > 0.0f
                ? source.stochastic.scale
                : kDefaultTerrainStochasticScale;
            bool hasStochastic = false;
            std::uint32_t textureIndex = kInvalidDescriptor;
            std::uint32_t samplerIndex = kInvalidDescriptor;
            if (UploadTerrainTexture(
                    source.stochastic.diffuse.gaussian,
                    textureFactory,
                    materialManager,
                    *m_descriptorService,
                    m_textureGroup,
                    m_layerTextures,
                    true,
                    textureIndex,
                    samplerIndex)) {
                stochastic.diffuseGaussianTextureIndex = textureIndex;
                stochastic.diffuseFlags |= TERRAIN_STOCHASTIC_FLAG_DIFFUSE;
                hasStochastic = true;
            }
            if (UploadTerrainTexture(
                    source.stochastic.diffuse.inverseLut,
                    textureFactory,
                    materialManager,
                    *m_descriptorService,
                    m_textureGroup,
                    m_layerTextures,
                    false,
                    textureIndex,
                    samplerIndex)) {
                stochastic.diffuseInverseLutTextureIndex = textureIndex;
                stochastic.diffuseInverseLutSamplerIndex = samplerIndex;
                stochastic.diffuseLutHeight = static_cast<float>((std::max)(1u, source.stochastic.diffuse.lutHeight));
                stochastic.diffuseFlags |= source.stochastic.diffuse.flags;
                hasStochastic = hasStochastic && stochastic.diffuseGaussianTextureIndex != kInvalidDescriptor;
            }
            else {
                stochastic.diffuseFlags &= ~TERRAIN_STOCHASTIC_FLAG_DIFFUSE;
                hasStochastic = stochastic.normalFlags != 0u;
            }
            if ((stochastic.diffuseFlags & TERRAIN_STOCHASTIC_FLAG_DIFFUSE_COLOR_SPACE) != 0u) {
                stochastic.diffuseColorSpaceOrigin = {
                    source.stochastic.diffuse.colorSpaceOrigin.x,
                    source.stochastic.diffuse.colorSpaceOrigin.y,
                    source.stochastic.diffuse.colorSpaceOrigin.z,
                    0.0f
                };
                stochastic.diffuseColorSpaceVector0 = {
                    source.stochastic.diffuse.colorSpaceVector0.x,
                    source.stochastic.diffuse.colorSpaceVector0.y,
                    source.stochastic.diffuse.colorSpaceVector0.z,
                    0.0f
                };
                stochastic.diffuseColorSpaceVector1 = {
                    source.stochastic.diffuse.colorSpaceVector1.x,
                    source.stochastic.diffuse.colorSpaceVector1.y,
                    source.stochastic.diffuse.colorSpaceVector1.z,
                    0.0f
                };
                stochastic.diffuseColorSpaceVector2 = {
                    source.stochastic.diffuse.colorSpaceVector2.x,
                    source.stochastic.diffuse.colorSpaceVector2.y,
                    source.stochastic.diffuse.colorSpaceVector2.z,
                    0.0f
                };
            }
            if (UploadTerrainTexture(
                    source.stochastic.normal.gaussian,
                    textureFactory,
                    materialManager,
                    *m_descriptorService,
                    m_textureGroup,
                    m_layerTextures,
                    true,
                    textureIndex,
                    samplerIndex)) {
                stochastic.normalGaussianTextureIndex = textureIndex;
                stochastic.normalFlags |= TERRAIN_STOCHASTIC_FLAG_NORMAL;
                hasStochastic = true;
            }
            if (UploadTerrainTexture(
                    source.stochastic.normal.inverseLut,
                    textureFactory,
                    materialManager,
                    *m_descriptorService,
                    m_textureGroup,
                    m_layerTextures,
                    false,
                    textureIndex,
                    samplerIndex)) {
                stochastic.normalInverseLutTextureIndex = textureIndex;
                stochastic.normalInverseLutSamplerIndex = samplerIndex;
                stochastic.normalLutHeight = static_cast<float>((std::max)(1u, source.stochastic.normal.lutHeight));
                stochastic.normalFlags |= source.stochastic.normal.flags;
                hasStochastic = hasStochastic && stochastic.normalGaussianTextureIndex != kInvalidDescriptor;
            }
            else {
                stochastic.normalFlags &= ~TERRAIN_STOCHASTIC_FLAG_NORMAL;
                hasStochastic = (stochastic.diffuseFlags & TERRAIN_STOCHASTIC_FLAG_DIFFUSE) != 0u;
            }
            if (UploadTerrainTexture(
                    source.stochastic.height.gaussian,
                    textureFactory,
                    materialManager,
                    *m_descriptorService,
                    m_textureGroup,
                    m_layerTextures,
                    true,
                    textureIndex,
                    samplerIndex)) {
                stochastic.heightGaussianTextureIndex = textureIndex;
                stochastic.heightFlags |= TERRAIN_STOCHASTIC_FLAG_HEIGHT;
                hasStochastic = true;
            }
            if (UploadTerrainTexture(
                    source.stochastic.height.inverseLut,
                    textureFactory,
                    materialManager,
                    *m_descriptorService,
                    m_textureGroup,
                    m_layerTextures,
                    false,
                    textureIndex,
                    samplerIndex)) {
                stochastic.heightInverseLutTextureIndex = textureIndex;
                stochastic.heightInverseLutSamplerIndex = samplerIndex;
                stochastic.heightLutHeight = static_cast<float>((std::max)(1u, source.stochastic.height.lutHeight));
                stochastic.heightFlags |= source.stochastic.height.flags;
                hasStochastic = hasStochastic && stochastic.heightGaussianTextureIndex != kInvalidDescriptor;
            }
            else {
                stochastic.heightFlags &= ~TERRAIN_STOCHASTIC_FLAG_HEIGHT;
                hasStochastic = ((stochastic.diffuseFlags & TERRAIN_STOCHASTIC_FLAG_DIFFUSE) != 0u) ||
                    ((stochastic.normalFlags & TERRAIN_STOCHASTIC_FLAG_NORMAL) != 0u);
            }
            if (hasStochastic) {
                layer.stochasticLayerIndex = static_cast<std::uint32_t>(stochasticLayers.size());
                stochasticLayers.push_back(stochastic);
                ++stochasticLayerCount;
            }
        }
        layers.push_back(layer);
    }
    m_layerData = std::move(layers);
    if (m_textureStreamingManager && textureFactory) {
        m_streamingBindingIDs.reserve(pendingTextureBindings.size());
		std::size_t publishedImages = 0;
		std::size_t versionedPublishedImages = 0;
		std::size_t readyGraphBindings = 0;
        for (std::size_t dependencyIndex = 0; dependencyIndex < pendingTextureBindings.size(); ++dependencyIndex) {
            const auto& pending = pendingTextureBindings[dependencyIndex];
            LogTerrainTextureState(
                "register-binding-before",
                pending.layerIndex,
                static_cast<std::uint32_t>(pending.slot),
                pending.texture);
            const uint64_t bindingID = m_textureStreamingManager->RegisterTextureBinding(
                pending.texture,
                {},
                "terrain-layer:" + std::to_string(pending.layerIndex),
                TextureStreamingBindingOptions{
                    // Pages keep what they were rendered with, so an unrequested layer can drop to the floor.
                    .allowIdleCoarsening = true,
                    .maximumResidentTopMip = TerrainTextureMaximumResidentTopMip(),
                });
            if (bindingID != 0u) {
                m_streamingBindingIDs.push_back(bindingID);
            }
			if (m_rendererStateRequests && pending.texture->GetStreamingTextureID() != 0u) {
				const auto publishedBinding = pending.texture->GetPublishedBindingSnapshot();
				publishedImages += publishedBinding.image != nullptr;
				versionedPublishedImages += publishedBinding.image != nullptr &&
					publishedBinding.bindingRevision != 0u;
				GraphTextureBinding graphBinding;
				graphBinding.layerIndex = pending.layerIndex;
				graphBinding.slot = pending.slot;
				graphBinding.texture = pending.texture;
				graphBinding.address = { br::render::ArtifactKind::TextureBinding,
					pending.texture->GetStreamingTextureID(), 0 };
				m_graphTextureBindings.push_back(std::move(graphBinding));
				// Readiness is observed through the terrain root's requirements; a
				// per-binding graph query here was owner-thread lock traffic for a log line.
			}
            LogTerrainTextureState(
                bindingID != 0u ? "register-binding-after" : "register-binding-skipped",
                pending.layerIndex,
                static_cast<std::uint32_t>(pending.slot),
                pending.texture);
        }
		spdlog::info(
			"TerrainManager: texture graph registration candidates={} streamingOwners={} observations={} publishedImages={} versionedPublishedImages={} readyGraphBindings={}",
			pendingTextureBindings.size(), m_streamingBindingIDs.size(),
			m_graphTextureBindings.size(), publishedImages, versionedPublishedImages,
			readyGraphBindings);
    }
    const auto layersEnd = std::chrono::steady_clock::now();

    if (stochasticLayers.empty()) {
        stochasticLayers.push_back(MakeFallbackStochasticLayer());
    }
	m_stochasticLayerData = std::move(stochasticLayers);
    const auto stochasticEnd = std::chrono::steady_clock::now();

    const auto layerRefCount = (std::max)(1u, static_cast<std::uint32_t>(desc.layerRefs.size()));
    std::vector<TerrainLayerRefGPU> layerRefs;
    layerRefs.reserve(layerRefCount);
    for (std::uint32_t i = 0; i < layerRefCount; ++i) {
        TerrainLayerRefGPU layerRef = MakeFallbackLayerRef();
        if (i < desc.layerRefs.size()) {
            layerRef.layerIndex = desc.layerRefs[i].layerIndex;
        }
        layerRefs.push_back(layerRef);
    }
	m_layerRefData = std::move(layerRefs);
    const auto layerRefsEnd = std::chrono::steady_clock::now();

    std::vector<std::uint32_t> packedWeightBlocks = PackTerrainWeightBlocks(desc.weightBlocks, denseRegions);
    constexpr std::size_t kMaxTerrainWeightBlockWords = 64ull * 1024ull * 1024ull;
    if (packedWeightBlocks.size() > kMaxTerrainWeightBlockWords) {
        spdlog::error(
            "Terrain close-landscape material weight buffer too large: repackedWords={} sourceWords={} regions={} layerRefs={}; using fallback weights",
            packedWeightBlocks.size(),
            desc.weightBlocks.size(),
            denseRegions.size(),
            desc.layerRefs.size());
        packedWeightBlocks = std::vector<std::uint32_t>{ MakeFallbackWeightBlock() };
        for (auto& region : denseRegions) {
            region.layerRefCount = 0u;
            region.weightBlockStart = 0u;
            region.weightSampleSide = 1u;
            region.weightSamplesPerLayer = 1u;
            region.surfaceHeightWord = 0u;
        }
    }
    const auto weightBlockCount = (std::max)(
        1u,
        static_cast<std::uint32_t>(packedWeightBlocks.size() * 4u));
	m_weightBlockData = std::move(packedWeightBlocks);
    const auto weightBlocksEnd = std::chrono::steady_clock::now();

    const auto regionCount = static_cast<std::uint32_t>(denseRegions.size());
	m_regionData = std::move(denseRegions);
    const auto regionsEnd = std::chrono::steady_clock::now();

    TerrainSetGPU set = MakeEmptySet();
    set.minRegionX = minRegionX;
    set.minRegionY = minRegionY;
    // Parallax marches one height for all layers of a texel. The largest scale has the smallest relief, so no layer is stretched.
    set.parallaxUvScale = 0.0f;
    for (const auto& layer : desc.layers) {
        set.parallaxUvScale = (std::max)(set.parallaxUvScale, layer.uvScale);
    }
    if (set.parallaxUvScale <= 0.0f) {
        set.parallaxUvScale = kDefaultTerrainLayerUvScale;
    }
    set.regionCountX = regionCountX;
    set.regionCountY = regionCountY;
    set.regionBase = 0;
    set.regionCount = regionCount;
    set.layerBase = 0;
    set.layerCount = layerCount;
    set.layerRefBase = 0;
    set.layerRefCount = layerRefCount;
    set.weightBlockBase = 0;
    set.weightBlockCount = weightBlockCount;
    set.regionSizeWorld = desc.regionSizeWorld > 0.0f ? desc.regionSizeWorld : kDefaultTerrainRegionSizeWorld;
    // VSM clipmaps are centered on the camera in a rotated light-space basis.
    // The terrain diagonal is therefore the conservative camera-to-edge extent
    // needed to fit the same domain used by the RVT clip ladder.
    const float terrainWidth = static_cast<float>(regionCountX) * set.regionSizeWorld;
    const float terrainHeight = static_cast<float>(regionCountY) * set.regionSizeWorld;
    SettingsManager::GetInstance().getSettingSetter<float>("directionalShadowSceneExtent")(
        std::hypot(terrainWidth, terrainHeight));
    m_desiredSet = set;
	// The graph form's record list (BrTerrainLayerList.h): this set's regions and layers, from the CPU rows.
	br::render::PublishBrTerrainLayerList(m_desiredSet, m_regionData, m_layerRefData, m_layerData);
	++m_terrainRowsRevision;
	m_terrainGraphDirty = true;
	m_terrainGraphStableFrames = 0;
    // Publish valid fallback rows immediately. Graph binding observations
    // produce exact successor rows as final texture versions arrive.
    const auto totalEnd = std::chrono::steady_clock::now();
    std::uint32_t boundDiffuseLayerCount = 0;
    std::uint32_t boundNormalLayerCount = 0;
    std::uint32_t boundHeightLayerCount = 0;
    std::uint32_t boundRmaosLayerCount = 0;
    std::uint32_t heightCapableLayerCount = 0;
    for (const auto& layer : m_layerData) {
        if (layer.diffuseTextureIndex != kInvalidDescriptor && layer.diffuseSamplerIndex != kInvalidDescriptor) {
            ++boundDiffuseLayerCount;
        }
        if (layer.normalTextureIndex != kInvalidDescriptor && layer.normalSamplerIndex != kInvalidDescriptor) {
            ++boundNormalLayerCount;
        }
        if (layer.heightTextureIndex != kInvalidDescriptor && layer.heightSamplerIndex != kInvalidDescriptor) {
            ++boundHeightLayerCount;
            ++heightCapableLayerCount;
        }
        if (layer.rmaosTextureIndex != kInvalidDescriptor && layer.rmaosSamplerIndex != kInvalidDescriptor) {
            ++boundRmaosLayerCount;
        }
        else if ((layer.flags & TERRAIN_LAYER_FLAG_HEIGHT_FROM_DIFFUSE_ALPHA) != 0u &&
            layer.diffuseTextureIndex != kInvalidDescriptor &&
            layer.diffuseSamplerIndex != kInvalidDescriptor) {
            ++heightCapableLayerCount;
        }
    }
    const auto elapsedMs = [](auto begin, auto end) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(end - begin).count();
    };
    spdlog::info(
        "Terrain close-landscape material active: layers={} snowLayers={} stochasticLayers={} boundDiffuse={} immediateDiffuse={}/{} boundNormal={} immediateNormal={}/{} boundHeight={} immediateHeight={}/{} boundRMAOS={} immediateRMAOS={}/{} heightCapableLayers={} diffuseAlphaHeightLayers={} regions={} layerRefs={} weightSamples={} regionSize={} lodLandBlend=disabled",
        layerCount,
        snowLayerCount,
        stochasticLayerCount,
        boundDiffuseLayerCount,
        uploadedDiffuseLayerCount,
        sourceDiffuseLayerCount,
        boundNormalLayerCount,
        uploadedNormalLayerCount,
        sourceNormalLayerCount,
        boundHeightLayerCount,
        uploadedHeightLayerCount,
        sourceHeightLayerCount,
        boundRmaosLayerCount,
        uploadedRmaosLayerCount,
        sourceRmaosLayerCount,
        heightCapableLayerCount,
        diffuseAlphaHeightLayerCount,
        regionCount,
        layerRefCount,
        weightBlockCount,
        set.regionSizeWorld);
    spdlog::info(
        "Terrain close-landscape material timing: total={}ms denseRegions={}ms layersAndTextures={}ms stochasticUpload={}ms layerRefs={}ms weightBlocks={}ms regions={}ms",
        elapsedMs(totalBegin, totalEnd),
        elapsedMs(denseBegin, denseEnd),
        elapsedMs(layersBegin, layersEnd),
        elapsedMs(layersEnd, stochasticEnd),
        elapsedMs(stochasticEnd, layerRefsEnd),
        elapsedMs(layerRefsEnd, weightBlocksEnd),
        elapsedMs(weightBlocksEnd, regionsEnd));
    return 0u;
}

void TerrainManager::RequestGraphState()
{
	if (!m_rendererStateRequests || !m_uploadService || m_terrainRowsRevision == 0) return;
	auto* requests = static_cast<br::render::RendererStateRequestService*>(m_rendererStateRequests);
	auto uploads = m_uploadService;
	const std::array<br::render::ArtifactKey, 6> keys{
		br::render::ArtifactKey{ br::render::ArtifactKind::BufferVersion, 0, br::render::kTerrainSetsVariant },
		br::render::ArtifactKey{ br::render::ArtifactKind::BufferVersion, 0, br::render::kTerrainLayersVariant },
		br::render::ArtifactKey{ br::render::ArtifactKind::BufferVersion, 0, br::render::kTerrainStochasticLayersVariant },
		br::render::ArtifactKey{ br::render::ArtifactKind::BufferVersion, 0, br::render::kTerrainLayerRefsVariant },
		br::render::ArtifactKey{ br::render::ArtifactKind::BufferVersion, 0, br::render::kTerrainRegionsVariant },
		br::render::ArtifactKey{ br::render::ArtifactKind::BufferVersion, 0, br::render::kTerrainWeightBlocksVariant }
	};
	const auto ensureFamily = [this, requests](std::size_t familyIndex,
		const br::render::ArtifactKey& key, std::string name, const auto& values) {
		using Value = typename std::decay_t<decltype(values)>::value_type;
		if (!m_bufferFamilies[familyIndex]) {
			m_bufferFamilies[familyIndex] = std::make_shared<br::render::VersionedBufferFamily>(requests->VersionedBuffers(),
				br::render::VersionedBufferFamily::Config{
					key, std::move(name), sizeof(Value), false, false,
					br::render::PublishedFragmentKind::Terrain,
					br::render::PublishedResourceUsage::ShaderResource, key.variantID });
		}
	};
	const std::vector<TerrainSetGPU> sets{ m_desiredSet };
	ensureFamily(0, keys[0], "Published::Terrain::Sets", sets);
	ensureFamily(1, keys[1], "Published::Terrain::Layers", m_layerData);
	ensureFamily(2, keys[2], "Published::Terrain::StochasticLayers", m_stochasticLayerData);
	ensureFamily(3, keys[3], "Published::Terrain::LayerRefs", m_layerRefData);
	ensureFamily(4, keys[4], "Published::Terrain::Regions", m_regionData);
	ensureFamily(5, keys[5], "Published::Terrain::WeightBlocks", m_weightBlockData);
	std::array<br::render::ArtifactRequestResult, 6> bufferRequests{};
	const auto requestBuffer = [&](std::size_t index, const auto& values) {
		bufferRequests[index] = m_bufferFamilies[index]->RequestSnapshot(*requests, uploads,
			m_terrainRowsRevision, std::as_bytes(std::span(values)), values.size());
	};
	requestBuffer(0, sets);
	// Layer rows are derived inside TerrainState from Latest texture bindings.
	requestBuffer(2, m_stochasticLayerData);
	requestBuffer(3, m_layerRefData);
	requestBuffer(4, m_regionData);
	requestBuffer(5, m_weightBlockData);
	if (std::ranges::any_of(bufferRequests, [](const auto& request) {
		return request.version.revision != 0u && !request;
	})) {
		spdlog::error("TerrainManager: one or more immutable buffer-version requests were rejected");
		m_terrainGraphDirty = true;
		return;
	}
	auto input = std::make_shared<br::render::TerrainStateBuildInput>();
	input->terrainGeneration = m_terrainGeneration;
	input->baseLayers = m_layerData;
	input->requestService = requests;
	input->uploadOwner = uploads;
	input->uploadService = input->uploadOwner.get();
	input->layerBufferFamily = m_bufferFamilies[1];
	for (std::size_t index = 0; index < bufferRequests.size(); ++index)
		input->bufferVersions[index] = bufferRequests[index].version;
	for (const auto& observed : m_graphTextureBindings) {
		input->textureTargets.push_back({ observed.address, observed.layerIndex,
			static_cast<br::render::TerrainTextureTargetSlot>(observed.slot) });
	}
	std::vector<br::render::ArtifactRequirement> requirements;
	requirements.reserve(keys.size() + input->textureTargets.size());
	for (std::size_t index = 0; index < bufferRequests.size(); ++index) {
		if (index == 1) continue;
		const auto& request = bufferRequests[index];
		requirements.push_back(br::render::Exact(
			request.version, br::render::ArtifactReadiness::UploadSubmitted));
	}
	std::unordered_set<br::render::ArtifactAddress, br::render::ArtifactAddress::Hasher> uniqueBindings;
	for (const auto& target : input->textureTargets) {
		if (!uniqueBindings.insert(target.bindingAddress).second) continue;
		requirements.push_back(br::render::Latest(target.bindingAddress,
			br::render::ArtifactReadiness::UploadSubmitted,
			br::render::DependencyPolicy::Optional));
	}
	const auto stateRevision = ++m_terrainStateRevision;
	std::uint64_t fingerprint = stateRevision ^ m_terrainGeneration ^
		m_terrainRowsRevision ^ 0x5445525241494eull;
	for (const auto value : std::as_bytes(std::span(input->baseLayers))) {
		fingerprint ^= static_cast<std::uint8_t>(value);
		fingerprint *= 1099511628211ull;
	}
	if (fingerprint == 0u) fingerprint = 1u;
	const auto stateRequest = requests->Request(
		{ br::render::ArtifactKind::TerrainState, 0, m_terrainGeneration },
		stateRevision, std::move(requirements),
		br::render::ArtifactPayload::Make<br::render::TerrainStateBuildInput>(std::move(input)),
		fingerprint);
	if (!stateRequest) {
		spdlog::error("TerrainManager: immutable terrain-state request revision={} was rejected status={}",
			stateRevision, static_cast<unsigned>(stateRequest.status));
		m_terrainGraphDirty = true;
		return;
	}
	m_terrainGraphDirty = false;
	// Observe the outcome through the graph's own completion path; the owner
	// thread polls one atomic instead of taking the graph mutex every frame.
	auto outcome = std::make_shared<std::atomic<int>>(0);
	m_terrainGraphOutcome = outcome;
	const auto address = br::render::ArtifactAddress{ br::render::ArtifactKind::TerrainState, 0, m_terrainGeneration };
	auto awaiter = std::make_shared<br::render::ArtifactAwaiter>(requests->AwaitExact(
		stateRequest.Handle(), br::render::ArtifactReadiness::CpuReady,
		TaskLane::Streaming, TaskDomain::GraphControl,
		[outcome](const br::render::ArtifactSnapshot&) {
			outcome->store(1, std::memory_order_release);
		},
		[outcome, requests, address, stateRevision](
				const br::render::ArtifactTermination& termination) {
			const auto diagnostic = requests->Diagnose(address);
			spdlog::error("TerrainManager: graph state revision={} terminated ({}): {} {}",
				stateRevision, termination.error, diagnostic.error, diagnostic.blockerChain);
			// ProcessPendingUpdates re-dirties the terrain graph on 2 and
			// re-submits, which is the right response to a refusal as well.
			outcome->store(2, std::memory_order_release);
		}));
	// Release the previous awaiter off the owner thread: its unsubscription
	// enters the graph mutex.
	if (auto previous = std::move(m_terrainGraphAwaiter)) {
		(void)TaskSchedulerManager::GetInstance().Submit(TaskLane::Background, TaskDomain::Cleanup,
			"TerrainManager::ReleaseGraphAwaiter", [previous]() mutable { previous.reset(); });
	}
	m_terrainGraphAwaiter = std::move(awaiter);
	m_terrainGraphRequestPending = true;
	m_terrainGraphStableFrames = 0;
}

void TerrainManager::ProcessPendingUpdates()
{
	const auto now = std::chrono::steady_clock::now();
	const int outcome = m_terrainGraphOutcome ? m_terrainGraphOutcome->load(std::memory_order_acquire) : 0;
	if (outcome == 1) m_terrainStateRetry.Succeeded();
	if (m_terrainGraphRequestPending && outcome == 2) {
		m_terrainGraphOutcome.reset();
		m_terrainGraphRequestPending = false;
		m_terrainGraphDirty = true;
		// A buffer version that failed stays failed: the next state's have new revisions.
		++m_terrainRowsRevision;
		if (m_bufferFamilies[1] && m_rendererStateRequests)
			m_bufferFamilies[1]->RetireFailed(*static_cast<br::render::RendererStateRequestService*>(m_rendererStateRequests));
		const auto delay = m_terrainStateRetry.Failed(now);
		spdlog::warn("TerrainManager: state revision {} failed ({} in a row); building it again in {} ms", m_terrainStateRevision,
			m_terrainStateRetry.Failures(), delay.count());
	}
	// Row and texture-binding updates may arrive while an earlier terrain root is
	// still building. Do not let that pending root suppress its successor: the
	// graph coalesces revisions, whereas waiting for activation can deadlock on a
	// root whose exact buffer snapshot has already been superseded.
	if (m_terrainGraphDirty && m_terrainStateRetry.WaitOver(now)) {
		RequestGraphState();
	}
}

bool TerrainManager::TryActivatePublishedTerrainState(
	const std::shared_ptr<const br::render::PublishedRendererState>& published)
{
	const auto terrain = published
		? published->terrain.payload.Get<br::render::PublishedTerrainState>() : nullptr;
	if (!terrain || terrain->terrainGeneration != m_terrainGeneration ||
		terrain->stateRevision == 0 ||
		published->terrain.revision != terrain->stateRevision) return false;
	if (terrain->stateRevision == m_activeTerrainPublishedRevision) return true;
	for (std::size_t index = 0; index < terrain->buffers.size(); ++index) {
		if (!m_bufferFamilies[index]) continue;
		const auto fragment = terrain->buffers[index].payload.Get<br::render::RendererStateFragmentArtifact>();
		const auto version = fragment
			? fragment->fragment.payload.Get<br::render::PublishedGpuBufferVersion>() : nullptr;
		m_bufferFamilies[index]->Acknowledge(version);
	}
	for (const auto& resolver : m_terrainResolvers) if (!resolver) return false;
	for (const auto& resolver : m_terrainResolvers) resolver->SetPublishedEnabled(true);
	m_terrainGraphRequestPending = false;
	m_terrainGraphActive = true;
	m_terrainStateRevision = (std::max)(m_terrainStateRevision, terrain->stateRevision);
	m_activeTerrainPublishedRevision = terrain->stateRevision;
	return true;
}

void TerrainManager::ClearActiveTerrain()
{
    SettingsManager::GetInstance().getSettingSetter<float>("directionalShadowSceneExtent")(0.0f);
    ++m_terrainGeneration;
	m_graphTextureBindings.clear();
    if (m_textureStreamingManager) {
        m_textureStreamingManager->UnregisterTextureBindings(m_streamingBindingIDs);
    }
    m_streamingBindingIDs.clear();
    m_textureStreamingManager = nullptr;
    if (m_textureGroup) {
        // Everything, not the textures' current images: streaming may have replaced an image since it was added.
        m_textureGroup->ClearResources();
    }
    m_layerTextures.clear();
    m_layerData.clear();
	m_stochasticLayerData.clear();
	m_layerRefData.clear();
	m_regionData.clear();
	m_weightBlockData.clear();
	m_terrainGraphDirty = false;
	m_terrainGraphRequestPending = false;
	m_terrainGraphStableFrames = 0;
	m_terrainGraphActive = false;
	m_activeTerrainPublishedRevision = 0;
	for (const auto& resolver : m_terrainResolvers) {
		if (resolver) resolver->SetPublishedEnabled(false);
	}
    m_desiredSet = MakeEmptySet();
	br::render::PublishBrTerrainLayerList(m_desiredSet, {}, {}, {});
}

std::shared_ptr<org::Resource> TerrainManager::ProvideResource(org::ResourceIdentifier const& key)
{
    (void)key;
    return nullptr;
}

std::vector<org::ResourceIdentifier> TerrainManager::GetSupportedKeys()
{
    return {};
}

std::vector<org::ResourceIdentifier> TerrainManager::GetSupportedResolverKeys()
{
    return {
		std::string(org::terrain::res::Sets),
		std::string(org::terrain::res::Layers),
		std::string(org::terrain::res::StochasticLayers),
		std::string(org::terrain::res::LayerRefs),
		std::string(org::terrain::res::Regions),
		std::string(org::terrain::res::WeightBlocks),
		Builtin::Terrain::TextureGroup
	};
}

std::shared_ptr<org::IResourceResolver> TerrainManager::ProvideResolver(org::ResourceIdentifier const& key)
{
	const auto text = key.ToString();
	if (text == org::terrain::res::Sets) return m_terrainResolvers[0];
	if (text == org::terrain::res::Layers) return m_terrainResolvers[1];
	if (text == org::terrain::res::StochasticLayers) return m_terrainResolvers[2];
	if (text == org::terrain::res::LayerRefs) return m_terrainResolvers[3];
	if (text == org::terrain::res::Regions) return m_terrainResolvers[4];
	if (text == org::terrain::res::WeightBlocks) return m_terrainResolvers[5];
	if (text == Builtin::Terrain::TextureGroup) return m_terrainResolvers[6];
    return nullptr;
}
