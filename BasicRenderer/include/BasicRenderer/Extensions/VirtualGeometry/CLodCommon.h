#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string_view>

#include <rhi.h>
#include <VSM/VsmTypes.h>
#include <VSM/VsmLayout.h>
#include <VSM/VsmSettingNames.h>
#include <BasicRenderer/Extensions/VirtualGeometry/CLodOptions.h>
#include <BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h>

#include <BasicRenderer/Extensions/SettingAccess.h>
#include <BasicRenderer/Assets/ClusterLODTypes.h>
#include "Resources/Buffers/Buffer.h"
#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"

inline constexpr const char* CLodStreamingCpuUploadBudgetSettingName = "clodStreamingCpuUploadBudgetRequests";
inline constexpr const char* CLodStreamingEnableDirectStorageSettingName = "clodStreamingEnableDirectStorage";
inline constexpr const char* CLodDisableReyesRasterizationSettingName = "clodDisableReyesRasterization";
inline constexpr const char* CLodDisableNonVoxelVisibilitySettingName = "clodDisableNonVoxelVisibility";
inline constexpr const char* CLodReyesGeometricNormalSettingName = "clodReyesGeometricNormal";
inline constexpr const char* CLodReyesObjectNormalMapBlendSettingName = "clodReyesObjectNormalMapBlend";
inline constexpr const char* CLodReyesTerrainNormalBlendSettingName = "clodReyesTerrainNormalBlend";
inline constexpr const char* CLodReyesTerrainNormalMipBiasSettingName = "clodReyesTerrainNormalMipBias";
inline constexpr const char* CLodReyesDiceRatePixelsSettingName = "clodReyesDiceRatePixels";
inline constexpr const char* CLodReyesUseAabbOcclusionSettingName = "clodReyesUseAabbOcclusion";
inline constexpr const char* CLodWorkGraphReyesVisibilitySettingName = "clodWorkGraphReyesVisibility";
inline constexpr const char* CLodWorkGraphRigidOnlySettingName = "clodWorkGraphRigidOnly";
inline constexpr const char* CLodReyesResourceBudgetBytesSettingName = "clodReyesResourceBudgetBytes";
inline constexpr const char* CLodSoftwareRasterDiameterThresholdSettingName = "clodSoftwareRasterDiameterThreshold";
inline constexpr const char* CLodVirtualShadowSoftwareRasterDiameterThresholdSettingName = "clodVirtualShadowSoftwareRasterDiameterThreshold";
inline constexpr const char* CLodForceTraversalDepthRootSettingName = "clodForceTraversalDepthRoot";
inline constexpr const char* CLodVisibleClusterCapacitySettingName = "clodVisibleClusterCapacity";
inline constexpr const char* CLodPureComputePhase2ExpansionFactorSettingName = "clodPureComputePhase2ExpansionFactor";
inline constexpr const char* CLodPureComputeReplayExpansionFactorSettingName = "clodPureComputeReplayExpansionFactor";
inline constexpr const char* CLodFrustumCullingSettingName = "clodFrustumCulling";
inline constexpr const char* CLodLodHeightModeSettingName = "clodLodHeightMode";
inline constexpr const char* CLodLodErrorPixelsSettingName = "clodLodErrorPixels";
// LOD selection with error channels (docs/clod-simplification-validation.md, "Stage 3"), for caches built with
// BASICRENDERER_CLOD_ERROR_CHANNELS. The appearance channel's weight (float, 0 = unused) and which geometric error selects
// (uint32: CLodLodGeometricChannel*). Their defaults select by the quadric error alone, as before. Shadow views ignore the
// appearance weight: shading normals do not reach a shadow map.
inline constexpr const char* CLodLodAppearanceWeightSettingName = "clodLodAppearanceWeight";
inline constexpr const char* CLodLodGeometricChannelSettingName = "clodLodGeometricChannel";
// Stage 6 step 3 (docs/clod-appearance-stage6.md): how much of a coarse cluster's stored normal spread (caches built with
// BASICRENDERER_CLOD_NORMAL_SPREAD) widens material roughness in material evaluation and path-traced hit shading:
// alpha'^2 = alpha^2 + scale * v. Float, default 1; 0 shades with the material's roughness alone. Caches without spread blocks
// are unaffected at any value. SARP_CLOD_NORMAL_SPREAD_ROUGHNESS sets the starting value for headless runs.
inline constexpr const char* CLodNormalSpreadRoughnessScaleSettingName = "clodNormalSpreadRoughnessScale";
// The widening is at most this times the material lobe's own variance: alpha'^2 = alpha^2 + min(scale * v, cap * alpha^2). Float,
// default 1 (at most doubling alpha^2); 0 turns the widening off. SARP_CLOD_NORMAL_SPREAD_ROUGHNESS_CAP sets it headless.
inline constexpr const char* CLodNormalSpreadRoughnessCapSettingName = "clodNormalSpreadRoughnessCap";
// Diagnostics for judging specular appearance on scenes without glossy materials (stage 6 step 3): when at least 0, CLod material
// evaluation and path-traced hit shading replace every surface's perceptual roughness / metalness with this (before the normal
// spread widens the roughness). Float, default -1 (off). SARP_CLOD_DEBUG_MATERIAL_ROUGHNESS / _METALLIC set them headless.
inline constexpr const char* CLodDebugMaterialRoughnessSettingName = "clodDebugMaterialRoughness";
inline constexpr const char* CLodDebugMaterialMetallicSettingName = "clodDebugMaterialMetallic";
inline constexpr uint32_t CLodLodGeometricChannelQuadric = 0u;  // meshoptimizer's accumulated quadric error (default)
inline constexpr uint32_t CLodLodGeometricChannelMeasured = 1u; // the measured two-sided deviation from the original
inline constexpr uint32_t CLodLodGeometricChannelMax = 2u;      // the larger of the two
// Shadow culling at SARP's radius-100 sampling scene (pitch -45, VSM cache off)
// emits about 2.9M contributing clusters. Past capacity the cull drops writes in
// atomic order, so a different subset is lost each frame and shadows flicker.
inline constexpr uint32_t CLodDefaultVisibleClusterCapacity = 4u * 1000u * 1000u;
inline constexpr uint32_t CLodMinVisibleClusterCapacity = 1u * 1000u * 1000u;
inline constexpr uint32_t CLodMaxVisibleClusterCapacity = 30u * 1000u * 1000u;
inline constexpr uint32_t CLodPureComputePhase2ExpansionFactorDefault = 16u;
inline constexpr uint32_t CLodPureComputeReplayExpansionFactorDefault = 1u;
inline constexpr uint32_t CLodPureComputePhase2ExpansionFactorMin = 1u;
inline constexpr uint32_t CLodPureComputePhase2ExpansionFactorMax = 64u;
inline constexpr uint32_t CLodForceTraversalDepthRootDisabled = 0xFFFFFFFFu;
// The hierarchy level infos' graph name (CLodResourceNames.h). Kept for existing callers.
inline constexpr std::string_view CLodLevelInfosBufferId = CLod::LevelInfos;
inline constexpr float CLodReyesTerrainNormalBlendDefault = 0.35f;
inline constexpr float CLodReyesObjectNormalMapBlendDefault = 0.0f;
inline constexpr uint32_t CLodReyesTerrainNormalMipBiasDefault = 2u;
inline constexpr uint32_t CLodReyesTerrainNormalMipBiasMax = 8u;
inline constexpr float CLodReyesDiceRatePixelsDefault = 1.0f;
inline constexpr float CLodReyesDiceRatePixelsMin = 0.125f;
inline constexpr float CLodReyesDiceRatePixelsMax = 8.0f;

inline bool CLodReyesUseNormalMaps()
{
    return !br::render::CLodTryGetBoolSetting(CLodReyesGeometricNormalSettingName).value();
}

inline float CLodReyesObjectNormalMapBlend()
{
    if (!br::render::CLodTryGetBoolSetting(CLodReyesGeometricNormalSettingName).value()) {
        return 1.0f;
    }
    return std::clamp(
        static_cast<float>(br::render::CLodTryGetFloatSetting(CLodReyesObjectNormalMapBlendSettingName).value()),
        0.0f,
        1.0f);
}

inline float CLodReyesTerrainNormalBlend()
{
    return std::clamp(
        static_cast<float>(br::render::CLodTryGetFloatSetting(CLodReyesTerrainNormalBlendSettingName).value()),
        0.0f,
        1.0f);
}

inline uint32_t CLodReyesTerrainNormalMipBias()
{
    return std::min(
        static_cast<uint32_t>(br::render::CLodTryGetIntSetting(CLodReyesTerrainNormalMipBiasSettingName).value()),
        CLodReyesTerrainNormalMipBiasMax);
}

inline float CLodReyesDiceRatePixels()
{
    return std::clamp(
        static_cast<float>(br::render::CLodTryGetFloatSetting(CLodReyesDiceRatePixelsSettingName).value()),
        CLodReyesDiceRatePixelsMin,
        CLodReyesDiceRatePixelsMax);
}
inline constexpr const char* CLodDynamicWindBoundsCacheEnabledSettingName = "clodDynamicWindBoundsCacheEnabled";
inline constexpr const char* CLodDynamicWindBoundsCacheMiBSettingName = "clodDynamicWindBoundsCacheMiB";
inline constexpr const char* CLodDynamicWindVertexCacheEnabledSettingName = "clodDynamicWindVertexCacheEnabled";
inline constexpr const char* CLodDynamicWindVertexCacheMiBSettingName = "clodDynamicWindVertexCacheMiB";

struct CLodVirtualShadowBudgetAdmission
{
    uint32_t upgrade = 0u;
    uint32_t normal = 0u;
};

inline constexpr CLodVirtualShadowBudgetAdmission CLodVirtualShadowAdmitPageCounts(
    uint32_t normalBudget,
    uint32_t upgradeBudget,
    uint32_t upgradeEligible,
    uint32_t normalEligible)
{
    const uint32_t upgradeLimit = upgradeBudget == 0u ? upgradeEligible : (std::min)(upgradeEligible, upgradeBudget);
    return {
        upgradeLimit,
        normalBudget == 0u ? normalEligible : (std::min)(normalEligible, normalBudget)
    };
}
inline constexpr uint32_t CLodAVBOITDefaultSliceCount = 16u;
inline constexpr uint32_t CLodAVBOITDefaultVirtualSliceCount = 32u;
inline constexpr uint32_t CLodAVBOITDepthWarpLUTResolution = 8192u;
inline constexpr uint32_t CLodAVBOITDefaultDownsampleFactor = 4u;
inline constexpr float CLodAVBOITExtinctionQuantizationScale = 4096.0f;
inline constexpr float CLodAVBOITMinDepthDistributionExponent = 0.5f;
inline constexpr float CLodAVBOITDefaultDepthDistributionExponent = 1.0f;
inline constexpr float CLodAVBOITMaxDepthDistributionExponent = 2.0f;
inline constexpr float CLodAVBOITDefaultLookupDepthBiasInSlices = 2.0f;
inline constexpr float CLodAVBOITDefaultZeroTransmittanceThreshold = 1.0e-3f;
inline constexpr float CLodAVBOITDefaultResolutionScale = 1.0f / static_cast<float>(CLodAVBOITDefaultDownsampleFactor);
static_assert(CLodAVBOITDefaultVirtualSliceCount <= 32u, "AVBOIT occupancy slice mask supports up to 32 virtual slices");

constexpr uint32_t CLodNormalizePureComputePhase2ExpansionFactor(uint32_t value)
{
    value = std::clamp(
        value,
        CLodPureComputePhase2ExpansionFactorMin,
        CLodPureComputePhase2ExpansionFactorMax);
    uint32_t normalized = CLodPureComputePhase2ExpansionFactorMin;
    while ((normalized << 1u) <= value && (normalized << 1u) <= CLodPureComputePhase2ExpansionFactorMax) {
        normalized <<= 1u;
    }
    return normalized;
}

struct RasterBucketsHistogramIndirectCommand
{
    unsigned int clusterCount;
    unsigned int dispatchXDimension;
    unsigned int dispatchX, dispatchY, dispatchZ;
};

struct RasterizeClustersCommand
{
    unsigned int baseClusterOffset;
    unsigned int xDim;
    unsigned int rasterBucketID;
    unsigned int dispatchX, dispatchY, dispatchZ;
};

inline constexpr const char* CLodVoxelRasterQueueDescriptorBufferId = "CLod::VoxelRasterQueueDescriptors";

struct CLodVoxelRasterQueueDescriptors
{
    uint32_t rigidWorkRecordsUAVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t rigidWorkRecordCounterUAVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t skinnedWorkRecordsUAVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t skinnedWorkRecordCounterUAVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t workRecordCapacity = 0u;
    uint32_t pad0 = 0u;
    uint32_t pad1 = 0u;
    uint32_t pad2 = 0u;
};

static_assert(sizeof(CLodVoxelRasterQueueDescriptors) == 32u, "CLodVoxelRasterQueueDescriptors size must match HLSL");

struct CLodVoxelRasterWorkRecord
{
    uint32_t visibleClusterIndex = 0u;
    uint32_t instanceIndex = 0u;
    uint32_t viewId = 0u;
    uint32_t assemblyTransformIndex = 0xFFFFFFFFu;
    uint32_t skinningInstanceSlot = 0xFFFFFFFFu;
    uint32_t slabDescriptorIndex = 0u;
    uint32_t slabByteOffset = 0u;
    uint32_t cubeRecordsOffset = 0u;
    uint32_t firstCube = 0u;
    uint32_t cubeCount = 0u;
    uint32_t assemblyTransformBase = 0u;
    uint32_t assemblyBoneRemapBase = 0u;
    uint32_t assemblyBoneRemapCount = 0u;
    std::array<float, 4> aabbMinAndVoxelWidth{};
};

static_assert(sizeof(CLodVoxelRasterWorkRecord) == 68u, "CLodVoxelRasterWorkRecord size must match HLSL");

struct CLodVoxelRasterDispatchCommand
{
    uint32_t dispatchX = 0u;
    uint32_t dispatchY = 0u;
    uint32_t dispatchZ = 0u;
};

static_assert(sizeof(CLodVoxelRasterDispatchCommand) == 12u, "CLodVoxelRasterDispatchCommand size must match HLSL");

struct CLodViewRasterInfo
{
    uint32_t visibilityUAVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t opaqueVisibilitySRVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t deepVisibilityHeadPointerUAVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t scissorMinX;
    uint32_t scissorMinY;
    uint32_t scissorMaxX;
    uint32_t scissorMaxY;
    float viewportScaleX;
    float viewportScaleY;
    uint32_t pad0;
    uint32_t pad1;
    uint32_t pad2;

    friend bool operator==(const CLodViewRasterInfo&, const CLodViewRasterInfo&) = default;
};

static_assert(sizeof(CLodViewRasterInfo) == 48u, "CLodViewRasterInfo size must match HLSL");

struct CLodDeepVisibilityNode
{
    uint64_t visKey;
    uint32_t next;
    uint32_t flags;
};

static_assert(sizeof(CLodDeepVisibilityNode) == 16u, "CLodDeepVisibilityNode size must match HLSL");

struct CLodDeepVisibilityStats
{
    uint32_t truncatedPixelCount = 0u;
    uint32_t truncatedNodeCount = 0u;
    uint32_t totalResolvedSamples = 0u;
    uint32_t maxRawNodeCount = 0u;
    uint32_t maxResolvedSamples = 0u;
    uint32_t pad0 = 0u;
    uint32_t pad1 = 0u;
    uint32_t pad2 = 0u;
};

static_assert(sizeof(CLodDeepVisibilityStats) == 32u, "CLodDeepVisibilityStats size must match HLSL");

struct CLodAVBOITConfig
{
    uint32_t occupancyUAVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t coverageUAVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t occupancySliceMaskUAVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t depthWarpLUTSRVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t scalarExtinctionUAVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t chromaticExtinctionUAVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t integratedTransmittanceUAVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t shadingTransmittanceSRVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t zeroTransmittanceSliceUAVDescriptorIndex = 0xFFFFFFFFu;
    uint32_t sliceCount = 0u;
    uint32_t virtualSliceCount = 0u;
    uint32_t lowResolutionWidth = 0u;
    uint32_t lowResolutionHeight = 0u;
    float viewNearDepth = 0.0f;
    float viewFarDepth = 0.0f;
    float depthDistributionExponent = CLodAVBOITDefaultDepthDistributionExponent;
    float lookupDepthBiasInSlices = CLodAVBOITDefaultLookupDepthBiasInSlices;
    float zeroTransmittanceThreshold = CLodAVBOITDefaultZeroTransmittanceThreshold;
    float pad0 = 0.0f;
};

static_assert(sizeof(CLodAVBOITConfig) == 76u, "CLodAVBOITConfig size must match HLSL");

inline constexpr uint32_t CLodAVBOITDepthWarpFlagFilterToNext = 1u;

struct CLodAVBOITDepthWarpLUTEntry
{
    float warpedSliceCoordinate = 0.0f;
    uint32_t flags = 0u;
};

static_assert(sizeof(CLodAVBOITDepthWarpLUTEntry) == 8u, "CLodAVBOITDepthWarpLUTEntry size must match HLSL");

struct CLodAVBOITFitState
{
    uint32_t fittedVirtualSliceCount = CLodAVBOITDefaultVirtualSliceCount;
    uint32_t occupiedVirtualSliceCount = 0u;
    float fittedDepthDistributionExponent = CLodAVBOITDefaultDepthDistributionExponent;
    uint32_t pad1 = 0u;
};

static_assert(sizeof(CLodAVBOITFitState) == 16u, "CLodAVBOITFitState size must match HLSL");

struct CLodAVBOITEarlyDepthTileIndirectCommand
{
    uint32_t lowResolutionPixelX = 0u;
    uint32_t lowResolutionPixelY = 0u;
    uint32_t zeroTransmittanceSlice = 0u;
    uint32_t vertexCountPerInstance = 4u;
    uint32_t instanceCount = 1u;
    uint32_t startVertexLocation = 0u;
    uint32_t startInstanceLocation = 0u;
};

static_assert(sizeof(CLodAVBOITEarlyDepthTileIndirectCommand) == 28u, "CLodAVBOITEarlyDepthTileIndirectCommand size must match HLSL");

// The VSM's fixed layout and GPU structs (VSM/VsmLayout.h) come with the include above. What follows is still the
// renderer's: CLod's shadow writer capacities, the settings-derived configuration and the process-wide VSM state.

// Block expansion is a transient routing buffer, not a Cartesian allocation.
// Reserving maxVisibleClusters * maxBlocksPerCluster can consume several GiB.
inline constexpr uint32_t CLodVirtualShadowExpandedRecordCapacityMultiplier = 4u;
inline constexpr uint32_t CLodVirtualShadowMovedInstanceBitCapacity = 1u << 20;
// Set only after a streaming-feedback frame was dropped and a readback slot
// subsequently became available. The VSM setup pass consumes this as a
// one-shot conservative recovery.
inline std::atomic<bool> g_clodVirtualShadowFeedbackRecoveryRequested{false};
// Local light faces holding slices this frame, published by the VSM setup pass. Slice passes dispatch over
// CLodVirtualShadowActiveSliceCount() rather than every slice the page table has room for.
inline std::atomic<uint32_t> g_clodVirtualShadowActiveLocalFaceCount{0u};
inline uint32_t CLodVirtualShadowActiveSliceCount() noexcept {
    const uint32_t faces = g_clodVirtualShadowActiveLocalFaceCount.load(std::memory_order_relaxed);
    return CLodVirtualShadowFirstLocalSlice +
        (faces < CLodVirtualShadowMaxLocalFaceCount ? faces : CLodVirtualShadowMaxLocalFaceCount) * CLodVirtualShadowLocalSlicesPerFace;
}
constexpr uint32_t CLodVirtualShadowMovedInstanceBitWordCount()
{
    return (CLodVirtualShadowMovedInstanceBitCapacity + 31u) / 32u;
}
// The VSM's resolution settings as the renderer reads them (CLodTryGet*Setting); the VSM's own passes read the same settings
// through their host's settings service (vsm::ReadResolutionSettings).
inline vsm::ResolutionSettings CLodVirtualShadowReadResolutionSettings()
{
    return vsm::ResolutionSettings{
        .maxBackingResolution = static_cast<uint32_t>(br::render::CLodTryGetIntSetting(CLodDirectionalVirtualShadowMaxBackingResolutionSettingName).value()),
        .maxPhysicalPages = static_cast<uint32_t>(br::render::CLodTryGetIntSetting(CLodDirectionalVirtualShadowMaxPhysicalPagesSettingName).value()),
        .lodBias = static_cast<float>(br::render::CLodTryGetFloatSetting(CLodDirectionalVirtualShadowLodBiasSettingName).value()),
        .autoLodBias = br::render::CLodTryGetBoolSetting(CLodDirectionalVirtualShadowAutoLodBiasSettingName).value(),
        .autoLodBiasScale = static_cast<float>(br::render::CLodTryGetFloatSetting(CLodDirectionalVirtualShadowAutoLodBiasScaleSettingName).value()),
    };
}

inline uint32_t CLodVirtualShadowGetConfiguredMaxBackingResolution()
{
    return vsm::ConfiguredBackingResolution(CLodVirtualShadowReadResolutionSettings());
}

inline uint32_t CLodVirtualShadowGetConfiguredMaxPhysicalPageCapacity()
{
    return vsm::ConfiguredMaxPhysicalPageCapacity(CLodVirtualShadowReadResolutionSettings());
}

inline uint32_t CLodVirtualShadowGetConfiguredComputeClusterCapacity(uint32_t maxVisibleClusters)
{
    return (std::max)(1u, maxVisibleClusters);
}

inline CLodVirtualShadowResolutionConfig CLodVirtualShadowBuildRuntimeResolutionConfig()
{
    return vsm::ResolveResolutionConfig(CLodVirtualShadowReadResolutionSettings());
}

// The VSM's state (VSM/VsmTypes.h) writers read: its resolution configuration from the settings above, and the sun's clipmap
// classification the setup pass publishes. One per process until the VSM owns its own.
inline const std::shared_ptr<vsm::State>& CLodVirtualShadowDefaultState()
{
    static const std::shared_ptr<vsm::State> state = std::make_shared<vsm::State>([] {
        const CLodVirtualShadowResolutionConfig config = CLodVirtualShadowBuildRuntimeResolutionConfig();
        return vsm::ResolutionConfig{
            .virtualResolution = config.virtualResolution,
            .pageTableResolution = config.pageTableResolution,
            .physicalAtlasPagesWide = config.physicalAtlasPagesWide,
            .physicalAtlasPagesHigh = config.physicalAtlasPagesHigh,
            .maxPhysicalPages = config.maxPhysicalPages,
            .maxAllocationRequests = config.maxAllocationRequests,
            .directionalLodBias = config.directionalLodBias,
        };
    });
    return state;
}

// The old names of the state's frame counters, for readers that have not moved to vsm::State::Frame().
inline std::atomic<uint32_t>& g_clodSkinnedShadowEffectiveDynamicClipmapCount = CLodVirtualShadowDefaultState()->Counters().effectiveDynamicClipmapCount;
inline std::atomic<uint32_t>& g_clodSkinnedShadowActiveClipmapCount = CLodVirtualShadowDefaultState()->Counters().activeClipmapCount;
inline std::atomic<uint32_t>& g_clodSkinnedShadowDynamicClipmapMask = CLodVirtualShadowDefaultState()->Counters().dynamicClipmapMask;
inline std::atomic<uint64_t>& g_clodSkinnedShadowClassificationGeneration = CLodVirtualShadowDefaultState()->Counters().classificationGeneration;
inline std::atomic<uint64_t>& g_clodSkinnedShadowOneShotInvalidationCount = CLodVirtualShadowDefaultState()->Counters().oneShotInvalidationCount;


inline constexpr uint32_t CLodReyesMaxSplitPassCount = 4u;
inline constexpr uint32_t CLodReyesMaxVisibilityMicroTrianglesPerPatch = 128u;
inline constexpr uint32_t CLodReyesRasterBatchMicroTriangleCount = 16u;
inline constexpr uint32_t CLodReyesMaxSourceTrianglesPerVisibleCluster = 128u;
inline constexpr uint32_t CLodReyesMaxRasterWorkItemsPerPatch =
    (CLodReyesMaxVisibilityMicroTrianglesPerPatch + CLodReyesRasterBatchMicroTriangleCount - 1u) / CLodReyesRasterBatchMicroTriangleCount;
inline constexpr float CLodReyesShadowFineTargetTexelsPerMicroTriangle = 1.0f;

constexpr uint32_t CLodReyesPatchVisibilityIndexBase(uint32_t maxVisibleClusters)
{
    return maxVisibleClusters;
}

enum class CLodReyesRouteKind : uint32_t
{
    Visibility = 0u,
    FineMicropolyVSM = 1u,
};

inline constexpr uint32_t CLodReyesFlagSkinned = 1u << 0;
inline constexpr uint32_t CLodReyesFlagDisplacementEnabled = 1u << 1;
inline constexpr uint32_t CLodReyesFlagRouteShift = 8u;
inline constexpr uint32_t CLodReyesFlagRouteMask = 0x3u << CLodReyesFlagRouteShift;

constexpr uint32_t CLodReyesEncodeFlags(bool skinned, bool displacementEnabled, CLodReyesRouteKind routeKind)
{
    return
        (skinned ? CLodReyesFlagSkinned : 0u) |
        (displacementEnabled ? CLodReyesFlagDisplacementEnabled : 0u) |
        ((static_cast<uint32_t>(routeKind) << CLodReyesFlagRouteShift) & CLodReyesFlagRouteMask);
}

constexpr CLodReyesRouteKind CLodReyesDecodeRouteKind(uint32_t flags)
{
    return static_cast<CLodReyesRouteKind>((flags & CLodReyesFlagRouteMask) >> CLodReyesFlagRouteShift);
}

struct CLodReyesFullClusterOutput
{
    uint32_t visibleClusterIndex = 0u;
    uint32_t instanceID = 0u;
    uint32_t materialIndex = 0u;
    uint32_t flags = 0u;
};

static_assert(sizeof(CLodReyesFullClusterOutput) == 16u, "CLodReyesFullClusterOutput size must remain compact");

struct CLodReyesOwnedClusterEntry
{
    uint32_t visibleClusterIndex = 0u;
    uint32_t instanceID = 0u;
    uint32_t materialIndex = 0u;
    uint32_t flags = 0u;
};

static_assert(sizeof(CLodReyesOwnedClusterEntry) == 16u, "CLodReyesOwnedClusterEntry size must remain compact");

struct CLodReyesSplitQueueEntry
{
    struct DomainVertexUV
    {
        float u = 0.0f;
        float v = 0.0f;
    };

    uint32_t visibleClusterIndex = 0u;
    uint32_t instanceID = 0u;
    uint32_t localMeshletIndex = 0u;
    uint32_t materialIndex = 0u;
    uint32_t viewID = 0u;
    uint32_t splitLevel = 0u;
    uint32_t quantizedTessFactor = 0u;
    uint32_t flags = 0u;
    uint32_t sourcePrimitiveAndSplitConfig = 0u;
    DomainVertexUV domainVertex0UV;
    DomainVertexUV domainVertex1UV;
    DomainVertexUV domainVertex2UV;
};

static_assert(sizeof(CLodReyesSplitQueueEntry::DomainVertexUV) == 8u, "CLodReyesSplitQueueEntry::DomainVertexUV must match HLSL float2 layout");
static_assert(sizeof(CLodReyesSplitQueueEntry) == 60u, "CLodReyesSplitQueueEntry size must remain compact");

struct CLodReyesDiceQueueEntry
{
    uint32_t visibleClusterIndex = 0u;
    uint32_t instanceID = 0u;
    uint32_t localMeshletIndex = 0u;
    uint32_t materialIndex = 0u;
    uint32_t viewID = 0u;
    uint32_t splitLevel = 0u;
    uint32_t quantizedTessFactor = 0u;
    uint32_t flags = 0u;
    uint32_t sourcePrimitiveAndSplitConfig = 0u;
    CLodReyesSplitQueueEntry::DomainVertexUV domainVertex0UV;
    CLodReyesSplitQueueEntry::DomainVertexUV domainVertex1UV;
    CLodReyesSplitQueueEntry::DomainVertexUV domainVertex2UV;
    uint32_t tessTableConfigIndex = 0u;
    uint32_t reserved = 0u;
};

static_assert(sizeof(CLodReyesDiceQueueEntry) == 68u, "CLodReyesDiceQueueEntry size must remain compact");

struct CLodReyesTessTableConfigEntry
{
    uint32_t firstTriangle = 0u;
    uint32_t firstVertex = 0u;
    uint32_t numTriangles = 0u;
    uint32_t numVertices = 0u;
};

static_assert(sizeof(CLodReyesTessTableConfigEntry) == 16u, "CLodReyesTessTableConfigEntry size must match HLSL");

struct CLodReyesRasterWorkEntry
{
    uint32_t diceQueueIndex = 0u;
    uint32_t microTriangleOffset = 0u;
    uint32_t microTriangleCount = 0u;
    uint32_t rasterBucketIndex = 0u;
};

static_assert(sizeof(CLodReyesRasterWorkEntry) == 16u, "CLodReyesRasterWorkEntry size must match HLSL");

inline constexpr uint64_t CLodReyesSplitQueueBufferTestCapBytes = 256ull * 1024ull * 1024ull;
inline constexpr uint32_t CLodReyesMaxSplitQueueEntriesForTesting =
    static_cast<uint32_t>(CLodReyesSplitQueueBufferTestCapBytes / sizeof(CLodReyesSplitQueueEntry));

constexpr uint32_t CLodReyesSplitQueueCapacity(uint32_t maxVisibleClusters)
{
    const uint64_t requestedCapacity =
        static_cast<uint64_t>(maxVisibleClusters) * static_cast<uint64_t>(CLodReyesMaxSourceTrianglesPerVisibleCluster);
    return requestedCapacity > static_cast<uint64_t>(CLodReyesMaxSplitQueueEntriesForTesting)
        ? CLodReyesMaxSplitQueueEntriesForTesting
        : static_cast<uint32_t>(requestedCapacity);
}

inline constexpr uint64_t CLodReyesDiceQueueBufferTestCapBytes = 256ull * 1024ull * 1024ull;
inline constexpr uint32_t CLodReyesMaxDiceQueueEntriesForTesting =
    static_cast<uint32_t>(CLodReyesDiceQueueBufferTestCapBytes / sizeof(CLodReyesDiceQueueEntry));

constexpr uint32_t CLodReyesDiceQueueCapacity(uint32_t maxVisibleClusters)
{
    const uint64_t requestedCapacity =
        static_cast<uint64_t>(maxVisibleClusters) * static_cast<uint64_t>(CLodReyesMaxSourceTrianglesPerVisibleCluster);
    return requestedCapacity > static_cast<uint64_t>(CLodReyesMaxDiceQueueEntriesForTesting)
        ? CLodReyesMaxDiceQueueEntriesForTesting
        : static_cast<uint32_t>(requestedCapacity);
}

inline constexpr uint64_t CLodReyesRasterWorkBufferTestCapBytes = 1024ull * 1024ull * 512ull; // 512 MB for testing
inline constexpr uint32_t CLodReyesMaxRasterWorkEntriesForTesting =
    static_cast<uint32_t>(CLodReyesRasterWorkBufferTestCapBytes / sizeof(CLodReyesRasterWorkEntry));

constexpr uint32_t CLodReyesRasterWorkCapacity(uint32_t maxVisibleClusters)
{
    const uint64_t requestedCapacity =
        static_cast<uint64_t>(maxVisibleClusters) * static_cast<uint64_t>(CLodReyesMaxRasterWorkItemsPerPatch);
    return requestedCapacity > static_cast<uint64_t>(CLodReyesMaxRasterWorkEntriesForTesting)
        ? CLodReyesMaxRasterWorkEntriesForTesting
        : static_cast<uint32_t>(requestedCapacity);
}

struct CLodReyesDispatchIndirectCommand
{
    uint32_t dispatchX = 0u;
    uint32_t dispatchY = 1u;
    uint32_t dispatchZ = 1u;
};

static_assert(sizeof(CLodReyesDispatchIndirectCommand) == 12u, "CLodReyesDispatchIndirectCommand size must match HLSL");

struct CLodReyesTelemetry
{
    uint32_t visibleClusterInputCount = 0u;
    uint32_t fullClusterOutputCount = 0u;
    uint32_t ownedClusterOutputCount = 0u;
    uint32_t immediateDiceQueueEntryCount = 0u;
    uint32_t finalDiceQueueEntryCount = 0u;
    uint32_t phaseIndex = 0u;
    uint32_t deepestSplitLevelReached = 0u;
    uint32_t configuredMaxSplitPassCount = 0u;
    uint32_t patchRasterizedPatchCount = 0u;
    uint32_t dicedPatchCount = 0u;
    uint32_t dicedTriangleEstimateCount = 0u;
    uint32_t dicedVertexEstimateCount = 0u;
    uint32_t patchRasterizedMicroTriangleCount = 0u;
    uint32_t rasterWorkEntryCount = 0u;
    uint32_t splitInputCounts[CLodReyesMaxSplitPassCount] = {};
    uint32_t splitChildOutputCounts[CLodReyesMaxSplitPassCount] = {};
    uint32_t splitDiceOutputCounts[CLodReyesMaxSplitPassCount] = {};
    uint32_t splitQueueOverflowCounts[CLodReyesMaxSplitPassCount] = {};
    uint32_t diceQueueOverflowCounts[CLodReyesMaxSplitPassCount] = {};
    uint32_t invalidSplitPatchDomainCount = 0u;
    uint32_t invalidDicePatchDomainCount = 0u;
    uint32_t splitCollapseFallbackDiceCount = 0u;
    uint32_t rasterWorkOverflowPatchCount = 0u;
    uint32_t rasterWorkOverflowBatchCount = 0u;
    uint32_t canonicalFactorTieCount = 0u;
    uint32_t flippedTessTableConfigCount = 0u;
    uint32_t splitConfigTieCount = 0u;
    uint32_t splitFrustumCullCount = 0u;
    uint32_t splitShadowDirtyCullCount = 0u;
    uint32_t splitChildCullCount = 0u;
    uint32_t splitConfigSelectionCounts[4] = {};
    uint32_t canonicalRotationCounts[3] = {};
    uint32_t siblingSharedEdgeCheckCount = 0u;
    uint32_t siblingSharedEdgeMismatchCount = 0u;
    uint32_t rasterClipCullCount = 0u;
    uint32_t rasterPreAreaCullCount = 0u;
    uint32_t rasterWindingSwapCount = 0u;
    uint32_t rasterPostSwapNonNegativeAreaCount = 0u;
    uint32_t rasterEmptyBoundsCullCount = 0u;
    uint32_t rasterZeroMicroTriangleCount = 0u;
    uint32_t rasterMicroTriangleOverflowCount = 0u;
    uint32_t rasterNearPlaneClippedQuadCount = 0u;
    uint32_t rasterTinyTriangleFallbackCount = 0u;
    uint32_t splitOcclusionTestCount = 0u;
    uint32_t splitOcclusionDeferCount = 0u;
    uint32_t splitOcclusionDropCount = 0u;
    uint32_t diceOcclusionTestCount = 0u;
    uint32_t diceOcclusionDeferCount = 0u;
    uint32_t diceOcclusionDropCount = 0u;
    uint32_t replaySplitQueueOverflowCount = 0u;
    uint32_t replayDiceQueueOverflowCount = 0u;
    uint32_t replaySplitMergeCount = 0u;
    uint32_t replayDiceMergeCount = 0u;
    uint32_t objectReyesAtlasDebugMaterialCount = 0u;
    uint32_t objectReyesAtlasDebugDisplacementEnabledCount = 0u;
    uint32_t objectReyesAtlasDebugZeroHeightDescriptorCount = 0u;
    uint32_t objectReyesAtlasDebugSampleCount = 0u;
    uint32_t objectReyesAtlasDebugMinMaterialSlot = 0xFFFFFFFFu;
    uint32_t objectReyesAtlasDebugMaxMaterialSlot = 0u;
    uint32_t objectReyesAtlasDebugMinHeightDescriptor = 0xFFFFFFFFu;
    uint32_t objectReyesAtlasDebugMaxHeightDescriptor = 0u;
    uint32_t objectReyesAtlasDebugMinSamplerDescriptor = 0xFFFFFFFFu;
    uint32_t objectReyesAtlasDebugMaxSamplerDescriptor = 0u;
    uint32_t objectReyesAtlasDebugMinHeightValueU16 = 0xFFFFFFFFu;
    uint32_t objectReyesAtlasDebugMaxHeightValueU16 = 0u;
    uint32_t objectReyesAtlasDebugPatchSampleCount = 0u;
    uint32_t objectReyesAtlasDebugMinPatchHeightValueU16 = 0xFFFFFFFFu;
    uint32_t objectReyesAtlasDebugMaxPatchHeightValueU16 = 0u;
    uint32_t objectReyesAtlasDebugMinPatchUvXU16 = 0xFFFFFFFFu;
    uint32_t objectReyesAtlasDebugMaxPatchUvXU16 = 0u;
    uint32_t objectReyesAtlasDebugMinPatchUvYU16 = 0xFFFFFFFFu;
    uint32_t objectReyesAtlasDebugMaxPatchUvYU16 = 0u;
    uint32_t objectReyesAtlasDebugInvalidHeightUvSetCount = 0u;
    uint32_t objectReyesAtlasDebugMinPageUvSetCount = 0xFFFFFFFFu;
    uint32_t objectReyesAtlasDebugMaxPageUvSetCount = 0u;
    uint32_t objectReyesAtlasDebugMinHeightUvSetIndex = 0xFFFFFFFFu;
    uint32_t objectReyesAtlasDebugMaxHeightUvSetIndex = 0u;
};

// Stress telemetry observed per-frame peaks of 61,247 node records and 987,466
// meshlet records with no drops. These sizes retain ~8.5x and ~1.33x headroom,
// respectively. Reyes replay is unused by the measured workload, but retains
// independent 8 MiB lanes instead of sharing the old blanket 50 MiB sizing.
inline constexpr uint32_t CLodReplayNodeRegionSizeBytes = 8u * 1024u * 1024u;
inline constexpr uint32_t CLodReplayMeshletRegionSizeBytes = 36u * 1024u * 1024u;
inline constexpr uint32_t CLodReplayReyesSplitRegionSizeBytes = 8u * 1024u * 1024u;
inline constexpr uint32_t CLodReplayReyesDiceRegionSizeBytes = 8u * 1024u * 1024u;
inline constexpr uint32_t CLodReplayMeshletRegionOffset = CLodReplayNodeRegionSizeBytes;
inline constexpr uint32_t CLodReplayReyesSplitRegionOffset =
    CLodReplayMeshletRegionOffset + CLodReplayMeshletRegionSizeBytes;
inline constexpr uint32_t CLodReplayReyesDiceRegionOffset =
    CLodReplayReyesSplitRegionOffset + CLodReplayReyesSplitRegionSizeBytes;
inline constexpr uint32_t CLodReplayBufferSizeBytes =
    CLodReplayReyesDiceRegionOffset + CLodReplayReyesDiceRegionSizeBytes;
inline constexpr uint32_t CLodNodeReplayStrideBytes = 16u;   // sizeof(TraverseNodeRecord): 4 uints
inline constexpr uint32_t CLodClusterRunRecordStrideBytes = 28u; // sizeof(CLodClusterRunRecord): 7 uints
inline constexpr uint32_t CLodMeshletReplayStrideBytes = CLodClusterRunRecordStrideBytes;
inline constexpr uint32_t CLodPureComputeNodeFrontierStrideBytes = 12u;
inline constexpr uint32_t CLodPureComputeClusterFrontierStrideBytes = 24u;
inline constexpr uint32_t CLodReyesSplitReplayStrideBytes = sizeof(CLodReyesSplitQueueEntry);
inline constexpr uint32_t CLodReyesDiceReplayStrideBytes = sizeof(CLodReyesDiceQueueEntry);
inline constexpr uint32_t CLodVoxelRasterThreadsPerGroup = 64u;
inline constexpr uint32_t CLodReplayBufferNumUints = CLodReplayBufferSizeBytes / sizeof(uint32_t);
inline constexpr uint32_t CLodMaxViewDepthIndices = 512u;
// Each growth needs a new bitset filled on the GPU before geometry that references the
// new groups can publish, which holds back every draw of that geometry. Radius-100
// worlds reach 65536 groups, so start above that rather than doubling up to it.
inline constexpr uint32_t CLodStreamingInitialGroupCapacity = 1u << 17u;
inline constexpr uint32_t CLodStreamingRequestCapacity = (1u << 16);
inline constexpr uint32_t CLodUsedGroupsCapacity = (1u << 17); // 128K entries for GPU used-groups append buffer
// Groups the per-frame touched bitset covers (CLOD_TOUCHED_GROUP_BIT_GROUPS in workGraphCulling.hlsl); groups past it
// are appended on every touch, as before the bitset.
inline constexpr uint32_t CLodTouchedGroupBitsGroups = (1u << 24);
inline constexpr uint32_t CLodTouchedGroupBitsWordCount = CLodTouchedGroupBitsGroups / 32u;

constexpr uint32_t CLodBitsetWordCount(uint32_t bitCount)
{
    return (bitCount + 31u) / 32u;
}

inline uint32_t CLodRoundUpCapacity(uint32_t required)
{
    uint32_t capacity = CLodStreamingInitialGroupCapacity;
    while (capacity < required) {
        capacity *= 2u;
    }
    return capacity;
}

inline uint32_t CLodVoxelRasterWorkCapacity(uint32_t maxVisibleClusters)
{
    return std::max(1u, maxVisibleClusters /** 16u*/);
}

inline std::shared_ptr<org::Buffer> CreateAliasedUnmaterializedStructuredBuffer(
    uint32_t numElements,
    uint32_t elementSize,
    bool unorderedAccess = true,
    bool unorderedAccessCounter = false,
    bool createNonShaderVisibleUAV = false,
    bool allowAlias = true)
{
    auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        numElements,
        elementSize,
        unorderedAccess,
        unorderedAccessCounter,
        createNonShaderVisibleUAV,
        rhi::HeapType::DeviceLocal);
    // Read-only structured buffers in the CLod pipeline are typically populated via
    // BUFFER_UPLOAD before their first graph pass reads them. The aliasing planner
    // cannot synthesize an initialization write for that pattern, so disallow aliasing
    // unless the buffer participates in unordered-access writes.
    buffer->SetAllowAlias(allowAlias && unorderedAccess);
    return buffer;
}

inline std::shared_ptr<org::Buffer> CreateAliasedUnmaterializedRawBuffer(
    uint64_t bufferSizeBytes,
    bool unorderedAccess = true,
    bool createNonShaderVisibleUAV = false,
    bool allowAlias = true)
{
    if (bufferSizeBytes == 0 || (bufferSizeBytes % 4u) != 0u) {
        throw std::runtime_error("Raw buffer requires a non-zero byte size that is divisible by 4");
    }

    auto buffer = org::Buffer::CreateSharedUnmaterialized(rhi::HeapType::DeviceLocal, bufferSizeBytes, unorderedAccess);

    org::BufferBase::DescriptorRequirements requirements{};
    requirements.createSRV = true;
    requirements.createUAV = unorderedAccess;
    requirements.createNonShaderVisibleUAV = unorderedAccess && createNonShaderVisibleUAV;
    requirements.uavCounterOffset = 0;
    requirements.srvDesc = rhi::SrvDesc{
        .dimension = rhi::SrvDim::Buffer,
        .formatOverride = rhi::Format::R32_Typeless,
        .buffer = {
            .kind = rhi::BufferViewKind::Raw,
            .firstElement = 0,
            .numElements = static_cast<uint32_t>(bufferSizeBytes / 4u),
            .structureByteStride = 0,
        },
    };
    requirements.uavDesc = rhi::UavDesc{
        .dimension = rhi::UavDim::Buffer,
        .formatOverride = rhi::Format::R32_Typeless,
        .buffer = {
            .kind = rhi::BufferViewKind::Raw,
            .firstElement = 0,
            .numElements = static_cast<uint32_t>(bufferSizeBytes / 4u),
            .structureByteStride = 0,
            .counterOffsetInBytes = 0,
        },
    };

    buffer->SetDescriptorRequirements(requirements);
    buffer->SetAllowAlias(allowAlias);
    return buffer;
}

// Returns the number of pages needed for a group.
// Uses the physical page count set during the build pipeline.
inline uint32_t CLodEstimatePagesNeeded(
    const ClusterLODRuntimeSummary::GroupChunkHint& hint,
    uint32_t /*vertexByteSize*/,
    uint64_t /*pageSize*/)
{
    return hint.pageCount;
}
