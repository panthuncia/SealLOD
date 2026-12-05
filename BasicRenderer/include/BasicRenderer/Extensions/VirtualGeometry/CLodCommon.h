#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string_view>

#include <rhi.h>
#include <VSM/VsmTypes.h>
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
inline constexpr const char* CLodDisableVirtualShadowPageCachingSettingName = "clodDisableVirtualShadowPageCaching";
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
inline constexpr const char* CLodDirectionalVirtualShadowMaxBackingResolutionSettingName = "clodDirectionalVirtualShadowMaxBackingResolution";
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
inline constexpr const char* CLodDirectionalVirtualShadowMaxPhysicalPagesSettingName = "clodDirectionalVirtualShadowMaxPhysicalPages";
inline constexpr const char* CLodDirectionalVirtualShadowLodBiasSettingName = "clodDirectionalVirtualShadowLodBias";
inline constexpr const char* CLodDirectionalVirtualShadowAutoLodBiasSettingName = "clodDirectionalVirtualShadowAutoLodBias";
inline constexpr const char* CLodDirectionalVirtualShadowAutoLodBiasScaleSettingName = "clodDirectionalVirtualShadowAutoLodBiasScale";
inline constexpr const char* CLodDirectionalVirtualShadowPredictiveLodInvalidationSettingName = "clodDirectionalVirtualShadowPredictiveLodInvalidation";
inline constexpr const char* CLodDirectionalVirtualShadowPageRenderBudgetSettingName = "clodDirectionalVirtualShadowPageRenderBudget";
inline constexpr const char* CLodDirectionalVirtualShadowUpgradePageRenderBudgetSettingName = "clodDirectionalVirtualShadowUpgradePageRenderBudget";
// Frames a page waits after it was last rendered before a streaming upgrade may render it again. The upgrade stays
// pending meanwhile, so refinements that arrive in the wait share one re-render and none are lost. 0 disables.
inline constexpr const char* CLodVirtualShadowUpgradeCooldownFramesSettingName = "clodVirtualShadowUpgradeCooldownFrames";
// The light whose virtual shadow map the VSM debug views show, by light buffer index; 0xFFFFFFFF is the sun. A light
// that no longer has a virtual shadow map falls back to the sun.
inline constexpr const char* CLodVirtualShadowDebugLightSettingName = "clodVirtualShadowDebugLight";
// The lights that have a virtual shadow map this frame, for choosing one: their light buffer indices and labels, in
// the same order. Published by the renderer when they change.
inline constexpr const char* CLodVirtualShadowDebugLightIndicesSettingName = "clodVirtualShadowDebugLightIndices";
inline constexpr const char* CLodVirtualShadowDebugLightLabelsSettingName = "clodVirtualShadowDebugLightLabels";
inline constexpr const char* CLodDirectionalVirtualShadowReceiverSubpageModeSettingName = "clodDirectionalVirtualShadowReceiverSubpageMode";
inline constexpr uint32_t CLodVirtualShadowReceiverSubpageModeOff = 0u;
inline constexpr uint32_t CLodVirtualShadowReceiverSubpageMode4x4 = 4u;
inline constexpr uint32_t CLodVirtualShadowReceiverSubpageMode8x8 = 8u;
inline constexpr const char* CLodDynamicWindBoundsCacheEnabledSettingName = "clodDynamicWindBoundsCacheEnabled";
inline constexpr const char* CLodDynamicWindBoundsCacheMiBSettingName = "clodDynamicWindBoundsCacheMiB";
inline constexpr const char* CLodDynamicWindVertexCacheEnabledSettingName = "clodDynamicWindVertexCacheEnabled";
inline constexpr const char* CLodDynamicWindVertexCacheMiBSettingName = "clodDynamicWindVertexCacheMiB";
inline constexpr const char* CLodDirectionalVirtualShadowDynamicContentFilterSettingName = "clodDirectionalVirtualShadowDynamicContentFilter";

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
inline constexpr const char* CLodDirectionalVirtualShadowSourceAngleDegreesSettingName = "clodDirectionalVirtualShadowSourceAngleDegrees";
// How many local light faces (a spot light is one, a point light six) get virtual shadow maps at once, at most
// CLodVirtualShadowMaxLocalFaceCount. 0 shadows no spot or point light.
inline constexpr const char* CLodLocalVirtualShadowMaxFacesSettingName = "clodLocalVirtualShadowMaxFaces";
// Added to the mip a local light face's receivers request: positive is coarser.
inline constexpr const char* CLodLocalVirtualShadowLodBiasSettingName = "clodLocalVirtualShadowLodBias";
// Added to CLodLocalVirtualShadowLodBias for a face whose light moved in the last CLodVirtualShadowLocalMovingHoldFrames
// frames. A moving light's faces start over every frame, so every page they need renders every frame: drawing them
// coarser keeps that bounded. The finer pages follow once the light stops.
inline constexpr const char* CLodLocalVirtualShadowMovingLodBiasSettingName = "clodLocalVirtualShadowMovingLodBias";
// Diagnostic: every local light face starts over every frame and counts as moving, as if its light moved. Measures the
// cost of moving lights repeatably with the lights held still.
inline constexpr const char* CLodLocalVirtualShadowForceInvalidateSettingName = "clodLocalVirtualShadowForceInvalidate";
inline constexpr const char* CLodDirectionalVirtualShadowSmrtRayCountDirectionalSettingName = "clodDirectionalVirtualShadowSmrtRayCountDirectional";
inline constexpr const char* CLodDirectionalVirtualShadowSmrtSamplesPerRayDirectionalSettingName = "clodDirectionalVirtualShadowSmrtSamplesPerRayDirectional";
inline constexpr const char* CLodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegreesSettingName = "clodDirectionalVirtualShadowSmrtMaxRayAngleFromLightDegrees";
inline constexpr const char* CLodDirectionalVirtualShadowSmrtRayLengthScaleDirectionalSettingName = "clodDirectionalVirtualShadowSmrtRayLengthScaleDirectional";
inline constexpr const char* CLodDirectionalVirtualShadowSmrtMaxTraceDistanceWorldSettingName = "clodDirectionalVirtualShadowSmrtMaxTraceDistanceWorld";
inline constexpr const char* CLodDirectionalVirtualShadowSmrtMaxLateralTexelsSettingName = "clodDirectionalVirtualShadowSmrtMaxLateralTexels";
inline constexpr const char* CLodDirectionalVirtualShadowReceiverTraceEnabledSettingName = "clodDirectionalVirtualShadowReceiverTraceEnabled";
inline constexpr const char* CLodDirectionalVirtualShadowReceiverTraceSampleCountSettingName = "clodDirectionalVirtualShadowReceiverTraceSampleCount";
inline constexpr const char* CLodDirectionalVirtualShadowReceiverTraceMaxDistanceWorldSettingName = "clodDirectionalVirtualShadowReceiverTraceMaxDistanceWorld";
inline constexpr const char* CLodDirectionalVirtualShadowReceiverTraceUncertaintyScaleSettingName = "clodDirectionalVirtualShadowReceiverTraceUncertaintyScale";
inline constexpr const char* CLodDirectionalVirtualShadowReceiverTraceDepthSafetyScaleSettingName = "clodDirectionalVirtualShadowReceiverTraceDepthSafetyScale";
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

inline constexpr uint32_t CLodVirtualShadowMaxSupportedClipmapCount = vsm::kMaxDirectionalClipmapCount;
inline constexpr uint32_t CLodVirtualShadowDefaultClipmapCount = 22u;
// Page-table slices; mirrors clodVirtualShadowClipmap.hlsli. The sun's clip i is slice i. Each spot or point light face
// owns two more after them: mip 0 fills the first, mips 1-7 are packed into the second.
inline constexpr uint32_t CLodVirtualShadowMaxLocalFaceCount = 48u;
inline constexpr uint32_t CLodVirtualShadowLocalSlicesPerFace = 2u;
inline constexpr uint32_t CLodVirtualShadowLocalMipCount = 8u;
inline constexpr uint32_t CLodVirtualShadowFirstLocalSlice = CLodVirtualShadowMaxSupportedClipmapCount;
inline constexpr uint32_t CLodVirtualShadowMaxSliceCount =
    CLodVirtualShadowMaxSupportedClipmapCount + CLodVirtualShadowMaxLocalFaceCount * CLodVirtualShadowLocalSlicesPerFace;
inline constexpr uint32_t CLodVirtualShadowInvalidSlice = CLodVirtualShadowMaxSliceCount;
// The clip info buffer holds one row per slice, then one view row per camera buffer index naming the slice that camera
// renders. A shadow view with a camera buffer index at or past CLodVirtualShadowMaxViewRowCount renders nothing.
inline constexpr uint32_t CLodVirtualShadowMaxViewRowCount = 512u;
inline constexpr uint32_t CLodVirtualShadowViewRowBase = CLodVirtualShadowMaxSliceCount;
inline constexpr uint32_t CLodVirtualShadowClipInfoRowCount = CLodVirtualShadowViewRowBase + CLodVirtualShadowMaxViewRowCount;
inline constexpr uint32_t CLodVirtualShadowPhysicalPageSize = 128u;
inline constexpr uint32_t CLodVirtualShadowFixedVirtualPageCountPerAxis = 128u;
inline constexpr uint32_t CLodVirtualShadowFixedVirtualResolution =
    CLodVirtualShadowFixedVirtualPageCountPerAxis * CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowDefaultVirtualResolution = CLodVirtualShadowFixedVirtualResolution;
inline constexpr uint32_t CLodVirtualShadowMaxVirtualResolution = CLodVirtualShadowFixedVirtualResolution;
inline constexpr uint32_t CLodVirtualShadowDefaultPageTableResolution =
    CLodVirtualShadowDefaultVirtualResolution / CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowMaxPageTableResolution =
    CLodVirtualShadowMaxVirtualResolution / CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowMinBackingResolution = 4096u;
inline constexpr uint32_t CLodVirtualShadowMediumBackingResolution = 8192u;
inline constexpr uint32_t CLodVirtualShadowMaxBackingResolution = 16384u;
inline constexpr uint32_t CLodVirtualShadowDefaultBackingResolution = CLodVirtualShadowMaxBackingResolution;
inline constexpr uint32_t CLodVirtualShadowDefaultPhysicalAtlasPagesWide =
    CLodVirtualShadowDefaultBackingResolution / CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowDefaultPhysicalAtlasPagesHigh =
    CLodVirtualShadowDefaultBackingResolution / CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowMaxPhysicalAtlasPagesWide =
    CLodVirtualShadowMaxBackingResolution / CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowMaxPhysicalAtlasPagesHigh =
    CLodVirtualShadowMaxBackingResolution / CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowDefaultPhysicalPageCount =
    CLodVirtualShadowDefaultPhysicalAtlasPagesWide * CLodVirtualShadowDefaultPhysicalAtlasPagesHigh;
inline constexpr uint32_t CLodVirtualShadowMaxPhysicalPageCount =
    CLodVirtualShadowMaxPhysicalAtlasPagesWide * CLodVirtualShadowMaxPhysicalAtlasPagesHigh;
// Block expansion is a transient routing buffer, not a Cartesian allocation.
// Reserving maxVisibleClusters * maxBlocksPerCluster can consume several GiB.
inline constexpr uint32_t CLodVirtualShadowExpandedRecordCapacityMultiplier = 4u;
inline constexpr float CLodVirtualShadowDefaultDirectionalLodBias = 1.2f;
inline constexpr float CLodVirtualShadowDefaultDirectionalSourceAngleDegrees = 6.0f;
inline constexpr uint32_t CLodVirtualShadowDefaultLocalMaxFaces = 24u;
inline constexpr float CLodVirtualShadowDefaultLocalLodBias = 0.0f;
inline constexpr float CLodVirtualShadowDefaultLocalMovingLodBias = 1.0f;
inline constexpr uint32_t CLodVirtualShadowLocalMovingHoldFrames = 30u;
inline constexpr uint32_t CLodVirtualShadowDefaultSmrtRayCountDirectional = 2u;
inline constexpr uint32_t CLodVirtualShadowDefaultSmrtSamplesPerRayDirectional = 3u;
inline constexpr float CLodVirtualShadowDefaultSmrtMaxRayAngleFromLightDegrees = 5.0f;
inline constexpr float CLodVirtualShadowDefaultSmrtRayLengthScaleDirectional = 1.0f;
inline constexpr float CLodVirtualShadowDefaultSmrtMaxTraceDistanceWorld = 1500.0f;
// SMRT rays are cut where their sideways drift from the receiver, in texels of the receiver's clipmap, reaches this. It
// keeps the trace inside the pages the receiver's neighborhood allocated whatever the world's scale: a world-unit length
// that suits one scene leaves the allocated pages in another, and a ray that reads an unallocated page is rejected.
inline constexpr float CLodVirtualShadowDefaultSmrtMaxLateralTexels = 32.0f;
inline constexpr bool CLodVirtualShadowDefaultReceiverTraceEnabled = true;
inline constexpr uint32_t CLodVirtualShadowDefaultReceiverTraceSampleCount = 8u;
inline constexpr float CLodVirtualShadowDefaultReceiverTraceMaxDistanceWorld = 256.0f;
inline constexpr float CLodVirtualShadowDefaultReceiverTraceUncertaintyScale = 1.5f;
inline constexpr float CLodVirtualShadowDefaultReceiverTraceDepthSafetyScale = 4.0f;
inline constexpr uint32_t CLodVirtualShadowMarkTileSize = 16u;
inline constexpr uint32_t CLodVirtualShadowBlockPagesPerAxis = 4u;
inline constexpr uint32_t CLodVirtualShadowReceiverSubpagesPerAxis = 4u;
inline constexpr uint32_t CLodVirtualShadowMaxReceiverPageCount =
    CLodVirtualShadowMaxPageTableResolution *
    CLodVirtualShadowMaxPageTableResolution *
    CLodVirtualShadowMaxSliceCount;
inline constexpr uint32_t CLodVirtualShadowBlockPackedPhysicalPageIndexCount =
    (CLodVirtualShadowBlockPagesPerAxis * CLodVirtualShadowBlockPagesPerAxis) / 2u;
inline constexpr uint32_t CLodVirtualShadowMaxBlocksPerAxis =
    (CLodVirtualShadowMaxPageTableResolution + CLodVirtualShadowBlockPagesPerAxis - 1u) / CLodVirtualShadowBlockPagesPerAxis;
inline constexpr uint32_t CLodVirtualShadowMaxBlocksPerClipmap =
    CLodVirtualShadowMaxBlocksPerAxis * CLodVirtualShadowMaxBlocksPerAxis;
inline constexpr uint32_t CLodVirtualShadowMaxMarkedBlockCount =
    CLodVirtualShadowMaxBlocksPerClipmap * CLodVirtualShadowMaxSliceCount;
inline constexpr uint32_t CLodVirtualShadowMaxMarkTileGridDimension = 512u;
inline constexpr uint32_t CLodVirtualShadowMaxMarkTileCount =
    CLodVirtualShadowMaxMarkTileGridDimension * CLodVirtualShadowMaxMarkTileGridDimension;
inline constexpr uint32_t CLodVirtualShadowMaxAllocationRequests = 1u << 16;
inline constexpr uint32_t CLodVirtualShadowMaxInvalidationInputs = 1u << 16;
inline constexpr uint32_t CLodVirtualShadowMovedInstanceBitCapacity = 1u << 20;
inline constexpr uint32_t CLodVirtualShadowPredictiveCandidateCapacity = 1u << 16;
inline constexpr uint32_t CLodVirtualShadowPredictiveRawPageCapacity = 1u << 20;
inline constexpr uint32_t CLodVirtualShadowFallbackDependencyHashCapacity = 1u << 17;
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
inline constexpr uint32_t CLodVirtualShadowClipmapValidFlag = 0x1u;
inline constexpr uint32_t CLodVirtualShadowClipmapInvalidateFlag = 0x2u;
inline constexpr uint32_t CLodVirtualShadowClipmapDynamicSkinnedFlag = 0x4u;
inline constexpr uint32_t CLodVirtualShadowClipmapLocalFlag = 0x8u;
inline constexpr uint32_t CLodVirtualShadowClipmapCubeFlag = 0x10u;
inline constexpr uint32_t CLodVirtualShadowPageAllocatedMask = 0x80000000u;
inline constexpr uint32_t CLodVirtualShadowPageDirtyMask = 0x40000000u;
inline constexpr uint32_t CLodVirtualShadowPageContentValidMask = 0x20000000u;
inline constexpr uint32_t CLodVirtualShadowPageVisitedMask = 0x10000000u;
inline constexpr uint32_t CLodVirtualShadowPageRerenderedThisFrameMask = 0x08000000u;
inline constexpr uint32_t CLodVirtualShadowPageAdmittedThisFrameMask = 0x04000000u;
inline constexpr uint32_t CLodVirtualShadowDynamicContentMask = 0x01000000u;
inline constexpr uint32_t CLodVirtualShadowPhysicalPageIndexMask = 0x00FFFFFFu;
inline constexpr uint32_t CLodVirtualShadowPhysicalPageResidentFlag = 0x1u;
inline constexpr uint32_t CLodVirtualShadowPhysicalPageAllocationGenerationShift = 1u;
inline constexpr uint32_t CLodVirtualShadowInvalidationFlagUsePreviousBounds = 0x1u;
inline constexpr uint32_t CLodVirtualShadowInvalidationFlagUseCurrentBounds = 0x2u;

constexpr uint32_t CLodVirtualShadowDirtyWordCount(uint32_t physicalPageCount)
{
    return (physicalPageCount + 31u) / 32u;
}

constexpr uint32_t CLodVirtualShadowBlockCountPerAxis(uint32_t pageTableResolution)
{
    return (pageTableResolution + CLodVirtualShadowBlockPagesPerAxis - 1u) / CLodVirtualShadowBlockPagesPerAxis;
}

constexpr uint32_t CLodVirtualShadowSanitizeBackingResolution(uint32_t backingResolution)
{
    if (backingResolution <= CLodVirtualShadowMinBackingResolution) {
        return CLodVirtualShadowMinBackingResolution;
    }

    if (backingResolution <= CLodVirtualShadowMediumBackingResolution) {
        return CLodVirtualShadowMediumBackingResolution;
    }

    return CLodVirtualShadowMaxBackingResolution;
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPageAxisLimitFromBackingResolution(uint32_t backingResolution)
{
    return CLodVirtualShadowSanitizeBackingResolution(backingResolution) / CLodVirtualShadowPhysicalPageSize;
}

constexpr uint32_t CLodVirtualShadowMaxPhysicalPageCountFromBackingResolution(uint32_t backingResolution)
{
    const uint32_t axisLimit = CLodVirtualShadowPhysicalAtlasPageAxisLimitFromBackingResolution(backingResolution);
    return axisLimit * axisLimit;
}

constexpr uint32_t CLodVirtualShadowMovedInstanceBitWordCount()
{
    return (CLodVirtualShadowMovedInstanceBitCapacity + 31u) / 32u;
}

constexpr uint32_t CLodVirtualShadowPredictedPageListCapacity()
{
    return CLodVirtualShadowMaxInvalidationInputs;
}

constexpr uint32_t CLodVirtualShadowPredictedPageBitsetWordCount()
{
    return (CLodVirtualShadowPredictedPageListCapacity() + 31u) / 32u;
}

constexpr uint32_t CLodVirtualShadowSanitizeVirtualResolution(uint32_t virtualResolution)
{
    (void)virtualResolution;
    return CLodVirtualShadowFixedVirtualResolution;
}

constexpr uint32_t CLodVirtualShadowPageTableResolutionFromVirtualResolution(uint32_t virtualResolution)
{
    return CLodVirtualShadowSanitizeVirtualResolution(virtualResolution) / CLodVirtualShadowPhysicalPageSize;
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPagesWideFromPageCount(
    uint32_t maxPhysicalPages,
    uint32_t maxAtlasPagesWide = CLodVirtualShadowMaxPhysicalAtlasPagesWide)
{
    if (maxPhysicalPages == 0u) {
        return 0u;
    }

    const uint32_t sanitizedAtlasPagesWide = maxAtlasPagesWide > CLodVirtualShadowMaxPhysicalAtlasPagesWide
        ? CLodVirtualShadowMaxPhysicalAtlasPagesWide
        : maxAtlasPagesWide;

    return maxPhysicalPages < sanitizedAtlasPagesWide
        ? maxPhysicalPages
        : sanitizedAtlasPagesWide;
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPagesHighFromPageCount(uint32_t maxPhysicalPages, uint32_t atlasPagesWide)
{
    return atlasPagesWide == 0u ? 0u : ((maxPhysicalPages + atlasPagesWide - 1u) / atlasPagesWide);
}

constexpr uint32_t CLodVirtualShadowSanitizePhysicalPageCount(uint32_t maxPhysicalPages)
{
    return maxPhysicalPages > CLodVirtualShadowMaxPhysicalPageCount
        ? CLodVirtualShadowMaxPhysicalPageCount
        : maxPhysicalPages;
}

constexpr uint32_t CLodVirtualShadowSanitizePhysicalPageCount(uint32_t maxPhysicalPages, uint32_t maxSupportedPhysicalPages)
{
    const uint32_t sanitizedMaxSupportedPhysicalPages =
        maxSupportedPhysicalPages > CLodVirtualShadowMaxPhysicalPageCount
        ? CLodVirtualShadowMaxPhysicalPageCount
        : maxSupportedPhysicalPages;
    return maxPhysicalPages > sanitizedMaxSupportedPhysicalPages
        ? sanitizedMaxSupportedPhysicalPages
        : maxPhysicalPages;
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPagesWideFromPhysicalPageCount(uint32_t maxPhysicalPages)
{
    return CLodVirtualShadowPhysicalAtlasPagesWideFromPageCount(
        CLodVirtualShadowSanitizePhysicalPageCount(maxPhysicalPages));
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPagesWideFromPhysicalPageCount(
    uint32_t maxPhysicalPages,
    uint32_t backingResolution)
{
    const uint32_t sanitizedMaxPhysicalPages = CLodVirtualShadowSanitizePhysicalPageCount(
        maxPhysicalPages,
        CLodVirtualShadowMaxPhysicalPageCountFromBackingResolution(backingResolution));
    return CLodVirtualShadowPhysicalAtlasPagesWideFromPageCount(
        sanitizedMaxPhysicalPages,
        CLodVirtualShadowPhysicalAtlasPageAxisLimitFromBackingResolution(backingResolution));
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPagesHighFromPhysicalPageCount(uint32_t maxPhysicalPages)
{
    const uint32_t physicalPageCount = CLodVirtualShadowSanitizePhysicalPageCount(maxPhysicalPages);
    const uint32_t atlasPagesWide = CLodVirtualShadowPhysicalAtlasPagesWideFromPageCount(physicalPageCount);
    return CLodVirtualShadowPhysicalAtlasPagesHighFromPageCount(physicalPageCount, atlasPagesWide);
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPagesHighFromPhysicalPageCount(
    uint32_t maxPhysicalPages,
    uint32_t backingResolution)
{
    const uint32_t physicalPageCount = CLodVirtualShadowSanitizePhysicalPageCount(
        maxPhysicalPages,
        CLodVirtualShadowMaxPhysicalPageCountFromBackingResolution(backingResolution));
    const uint32_t atlasPagesWide = CLodVirtualShadowPhysicalAtlasPagesWideFromPhysicalPageCount(
        physicalPageCount,
        backingResolution);
    return CLodVirtualShadowPhysicalAtlasPagesHighFromPageCount(physicalPageCount, atlasPagesWide);
}

constexpr uint32_t CLodVirtualShadowMaxDirectionalPageViewInfoEntryCount()
{
    return CLodVirtualShadowMaxSupportedClipmapCount *
        CLodVirtualShadowMaxPageTableResolution *
        CLodVirtualShadowMaxPageTableResolution;
}

struct CLodVirtualShadowResolutionConfig
{
    uint32_t virtualResolution = CLodVirtualShadowDefaultVirtualResolution;
    uint32_t pageTableResolution = CLodVirtualShadowDefaultPageTableResolution;
    uint32_t physicalAtlasPagesWide = CLodVirtualShadowDefaultPhysicalAtlasPagesWide;
    uint32_t physicalAtlasPagesHigh = CLodVirtualShadowDefaultPhysicalAtlasPagesHigh;
    uint32_t maxPhysicalPages = CLodVirtualShadowDefaultPhysicalPageCount;
    uint32_t maxAllocationRequests = (std::min)(CLodVirtualShadowDefaultPhysicalPageCount, CLodVirtualShadowMaxAllocationRequests);
    float directionalLodBias = CLodVirtualShadowDefaultDirectionalLodBias;
};

constexpr CLodVirtualShadowResolutionConfig CLodVirtualShadowBuildResolutionConfig(
    uint32_t virtualResolution,
    uint32_t maxPhysicalPages,
    float directionalLodBias = CLodVirtualShadowDefaultDirectionalLodBias,
    uint32_t backingResolution = CLodVirtualShadowDefaultBackingResolution)
{
    const uint32_t sanitizedVirtualResolution = CLodVirtualShadowSanitizeVirtualResolution(virtualResolution);
    const uint32_t maxSupportedPhysicalPages = CLodVirtualShadowMaxPhysicalPageCountFromBackingResolution(backingResolution);
    const uint32_t sanitizedMaxPhysicalPages = CLodVirtualShadowSanitizePhysicalPageCount(
        maxPhysicalPages,
        maxSupportedPhysicalPages);
    const uint32_t physicalAtlasPagesWide = CLodVirtualShadowPhysicalAtlasPagesWideFromPhysicalPageCount(
        sanitizedMaxPhysicalPages,
        backingResolution);

    return {
        .virtualResolution = sanitizedVirtualResolution,
        .pageTableResolution = CLodVirtualShadowPageTableResolutionFromVirtualResolution(sanitizedVirtualResolution),
        .physicalAtlasPagesWide = physicalAtlasPagesWide,
        .physicalAtlasPagesHigh = CLodVirtualShadowPhysicalAtlasPagesHighFromPageCount(sanitizedMaxPhysicalPages, physicalAtlasPagesWide),
        .maxPhysicalPages = sanitizedMaxPhysicalPages,
        .maxAllocationRequests = (std::min)(sanitizedMaxPhysicalPages, CLodVirtualShadowMaxAllocationRequests),
        .directionalLodBias = directionalLodBias,
    };
}

constexpr CLodVirtualShadowResolutionConfig CLodVirtualShadowBuildResolutionConfig(uint32_t virtualResolution)
{
    return CLodVirtualShadowBuildResolutionConfig(
        virtualResolution,
        CLodVirtualShadowDefaultPhysicalPageCount,
        CLodVirtualShadowDefaultDirectionalLodBias,
        CLodVirtualShadowDefaultBackingResolution);
}

constexpr CLodVirtualShadowResolutionConfig CLodVirtualShadowBuildResolutionConfig()
{
    return CLodVirtualShadowBuildResolutionConfig(
        CLodVirtualShadowFixedVirtualResolution,
        CLodVirtualShadowDefaultPhysicalPageCount,
        CLodVirtualShadowDefaultDirectionalLodBias,
        CLodVirtualShadowDefaultBackingResolution);
}

inline uint32_t CLodVirtualShadowGetConfiguredMaxBackingResolution()
{
    return CLodVirtualShadowSanitizeBackingResolution(
        static_cast<uint32_t>(br::render::CLodTryGetIntSetting(CLodDirectionalVirtualShadowMaxBackingResolutionSettingName).value()));
}

inline uint32_t CLodVirtualShadowGetConfiguredMaxPhysicalPageCapacity()
{
    const uint32_t configuredBackingResolution = CLodVirtualShadowSanitizeBackingResolution(
        static_cast<uint32_t>(br::render::CLodTryGetIntSetting(CLodDirectionalVirtualShadowMaxBackingResolutionSettingName).value()));
    const uint32_t configuredMaxPhysicalPages =
        static_cast<uint32_t>(br::render::CLodTryGetIntSetting(CLodDirectionalVirtualShadowMaxPhysicalPagesSettingName).value());
    return CLodVirtualShadowSanitizePhysicalPageCount(
        configuredMaxPhysicalPages,
        CLodVirtualShadowMaxPhysicalPageCountFromBackingResolution(configuredBackingResolution));
}

inline uint32_t CLodVirtualShadowGetConfiguredComputeClusterCapacity(uint32_t maxVisibleClusters)
{
    return (std::max)(1u, maxVisibleClusters);
}

inline float CLodVirtualShadowAutomaticDirectionalLodBiasFromBudget(uint32_t maxPhysicalPages, float autoLodBiasScale)
{
    const uint32_t sanitizedMaxPhysicalPages = CLodVirtualShadowSanitizePhysicalPageCount(maxPhysicalPages);
    if (sanitizedMaxPhysicalPages == 0u) {
        return 0.0f;
    }

    const float pressureRatio =
        static_cast<float>(CLodVirtualShadowDefaultPhysicalPageCount) /
        static_cast<float>(sanitizedMaxPhysicalPages);
    const float positiveScale = (std::max)(autoLodBiasScale, 0.0f);
    return pressureRatio > 1.0f ? (std::log2(pressureRatio) * positiveScale) : 0.0f;
}

inline CLodVirtualShadowResolutionConfig CLodVirtualShadowBuildRuntimeResolutionConfig()
{
    const uint32_t configuredBackingResolution =
        CLodVirtualShadowSanitizeBackingResolution(
            static_cast<uint32_t>(br::render::CLodTryGetIntSetting(CLodDirectionalVirtualShadowMaxBackingResolutionSettingName).value()));
    const uint32_t configuredMaxPhysicalPages =
        static_cast<uint32_t>(br::render::CLodTryGetIntSetting(CLodDirectionalVirtualShadowMaxPhysicalPagesSettingName).value());
    const float manualDirectionalLodBias =
        static_cast<float>(br::render::CLodTryGetFloatSetting(CLodDirectionalVirtualShadowLodBiasSettingName).value());
    const bool autoDirectionalLodBias =
        br::render::CLodTryGetBoolSetting(CLodDirectionalVirtualShadowAutoLodBiasSettingName).value();
    const float autoDirectionalLodBiasScale =
        static_cast<float>(br::render::CLodTryGetFloatSetting(CLodDirectionalVirtualShadowAutoLodBiasScaleSettingName).value());

    float effectiveDirectionalLodBias = manualDirectionalLodBias;
    if (autoDirectionalLodBias) {
        effectiveDirectionalLodBias +=
            CLodVirtualShadowAutomaticDirectionalLodBiasFromBudget(configuredMaxPhysicalPages, autoDirectionalLodBiasScale);
    }

    return CLodVirtualShadowBuildResolutionConfig(
        CLodVirtualShadowFixedVirtualResolution,
        configuredMaxPhysicalPages,
        effectiveDirectionalLodBias,
        configuredBackingResolution);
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

static_assert(
    (CLodVirtualShadowDefaultVirtualResolution % CLodVirtualShadowPhysicalPageSize) == 0u,
    "CLod virtual shadow resolution must be divisible by the page size");

static_assert(
    (CLodVirtualShadowMaxVirtualResolution % CLodVirtualShadowPhysicalPageSize) == 0u,
    "CLod max virtual shadow resolution must be divisible by the page size");

static_assert(
    CLodVirtualShadowDefaultClipmapCount <= CLodVirtualShadowMaxSupportedClipmapCount,
    "Default VSM clipmap count must not exceed the supported maximum");

static_assert(
    CLodVirtualShadowMaxPhysicalPageCount <= CLodVirtualShadowPhysicalPageIndexMask,
    "VSM physical page count must fit in the page table physical page index bits");
static_assert(
    CLodVirtualShadowMaxPhysicalPageCount <= (1u << 14u),
    "Packed VSM transient records reserve 14 bits for physical page indices");
static_assert(
    CLodVirtualShadowMaxPageTableResolution <= (1u << 7u),
    "Packed VSM page-job records reserve 7 bits per page coordinate");
static_assert(
    CLodVirtualShadowMaxSupportedClipmapCount <= (1u << 5u),
    "The visible-cluster VSM payload reserves 5 bits for a clip index");
static_assert(
    CLodVirtualShadowMaxSliceCount < (1u << 8u),
    "Packed VSM predicted pages reserve 8 bits for slice indices");

struct CLodVirtualShadowClipmapInfo
{
    float worldOriginX = 0.0f;
    float worldOriginY = 0.0f;
    float worldOriginZ = 0.0f;
    float texelWorldSize = 0.0f;
    uint32_t pageOffsetX = 0u;
    uint32_t pageOffsetY = 0u;
    uint32_t pageTableLayer = 0u;
    uint32_t shadowCameraBufferIndex = 0xFFFFFFFFu;
    uint32_t clipLevel = 0u;
    uint32_t flags = 0u;
    int32_t clearOffsetX = 0;
    int32_t clearOffsetY = 0;
    float directionalLodBias = CLodVirtualShadowDefaultDirectionalLodBias;
    uint32_t virtualResolution = CLodVirtualShadowDefaultVirtualResolution;
    uint32_t pageTableResolution = CLodVirtualShadowDefaultPageTableResolution;
    uint32_t physicalAtlasPagesWide = CLodVirtualShadowDefaultPhysicalAtlasPagesWide;
    uint32_t physicalAtlasPagesHigh = CLodVirtualShadowDefaultPhysicalAtlasPagesHigh;
    int32_t unwrappedPageOffsetX = 0;
    int32_t unwrappedPageOffsetY = 0;
    float depthNear = 0.0f;
    float depthRange = 1.0f;
};

static_assert(sizeof(CLodVirtualShadowClipmapInfo) == 84u, "CLodVirtualShadowClipmapInfo size must match HLSL");

struct CLodVirtualShadowMainCameraInfo
{
    DirectX::XMFLOAT4 positionWorldSpace{};
    DirectX::XMMATRIX viewInverse{};
    DirectX::XMMATRIX projectionInverse{};
    // The camera that rendered the linear depth page marking reads. Marking runs
    // before this frame writes that depth, so these are the previous frame's.
    DirectX::XMMATRIX markDepthViewInverse{};
    DirectX::XMMATRIX markDepthProjectionInverse{};
};

static_assert(sizeof(CLodVirtualShadowMainCameraInfo) == 272u, "CLodVirtualShadowMainCameraInfo size must match HLSL");

struct CLodVirtualShadowCompactShadowCameraInfo
{
    DirectX::XMMATRIX view{};
    DirectX::XMMATRIX projection{};
    DirectX::XMMATRIX viewProjection{};
    uint32_t isOrtho = 0u;
    uint32_t pad[3] = {};
};

static_assert(sizeof(CLodVirtualShadowCompactShadowCameraInfo) == 208u, "CLodVirtualShadowCompactShadowCameraInfo size must match HLSL");

struct CLodVirtualShadowMarkClipmapData
{
    float texelWorldSize = 0.0f;
    uint32_t pageOffsetX = 0u;
    uint32_t pageOffsetY = 0u;
    uint32_t pageTableLayer = 0u;
    uint32_t flags = 0u;
    uint32_t virtualResolution = CLodVirtualShadowDefaultVirtualResolution;
    uint32_t pageTableResolution = CLodVirtualShadowDefaultPageTableResolution;
    uint32_t physicalAtlasPagesWide = CLodVirtualShadowDefaultPhysicalAtlasPagesWide;
    uint32_t physicalAtlasPagesHigh = CLodVirtualShadowDefaultPhysicalAtlasPagesHigh;
    float directionalLodBias = CLodVirtualShadowDefaultDirectionalLodBias;
    int32_t unwrappedPageOffsetX = 0;
    int32_t unwrappedPageOffsetY = 0;
    DirectX::XMMATRIX shadowViewProjection{};
};

static_assert(sizeof(CLodVirtualShadowMarkClipmapData) == 112u, "CLodVirtualShadowMarkClipmapData size must match HLSL");

struct CLodVirtualShadowMarkTileWorkItem
{
    uint32_t tileCoordX = 0u;
    uint32_t tileCoordY = 0u;
    uint32_t minDepthBits = 0x7F7FFFFFu;
    uint32_t maxDepthBits = 0u;
};

static_assert(sizeof(CLodVirtualShadowMarkTileWorkItem) == 16u, "CLodVirtualShadowMarkTileWorkItem size must match HLSL");

struct CLodVirtualShadowBlockMeta
{
    uint32_t packedVirtualBlockOrigin = 0u;
    uint32_t packedWrappedBlockOrigin = 0u;
    uint32_t activePageMask = 0u;
    uint32_t packedActiveRectAndFlags = 0u;
    uint32_t packedPhysicalPageIndices[CLodVirtualShadowBlockPackedPhysicalPageIndexCount] = {};
};

static_assert(sizeof(CLodVirtualShadowBlockMeta) == 48u, "CLodVirtualShadowBlockMeta size must match HLSL");

struct CLodVirtualShadowPageAllocationRequest
{
    uint32_t virtualAddress = 0u;
    uint32_t clipmapIndex = 0u;
    uint32_t priority = 0u;
    uint32_t flags = 0u;
};

static_assert(sizeof(CLodVirtualShadowPageAllocationRequest) == 16u, "CLodVirtualShadowPageAllocationRequest size must match HLSL");

struct CLodVirtualShadowInvalidationInput
{
    uint32_t perMeshInstanceBufferIndex = 0u;
    uint32_t flags = 0u;
    uint32_t clipmapMask = 0xFFFFFFFFu;
    uint32_t pad1 = 0u;
};

static_assert(sizeof(CLodVirtualShadowInvalidationInput) == 16u, "CLodVirtualShadowInvalidationInput size must match HLSL");

struct CLodVirtualShadowPageToken
{
    uint32_t physicalPageIndex = 0xFFFFFFFFu;
    uint32_t allocationGeneration = 0u;
    uint32_t contentGeneration = 0u;
    uint32_t ownerClipmapIndex = 0xFFFFFFFFu;
    uint32_t ownerVirtualAddress = 0xFFFFFFFFu;
};

struct CLodVirtualShadowUpgradeInvalidationInput
{
    CLodVirtualShadowPageToken page{};
    uint32_t sourceGroupGlobalIndex = 0xFFFFFFFFu;
    uint32_t residencyGeneration = 0u;
    uint32_t pad0 = 0u;
};

static_assert(sizeof(CLodVirtualShadowUpgradeInvalidationInput) == 32u, "CLodVirtualShadowUpgradeInvalidationInput size must match HLSL");

struct CLodVirtualShadowPredictiveInvalidationCandidate
{
    DirectX::XMFLOAT4 worldCenterAndRadius{};
    uint32_t shadowClipmapIndex = 0xFFFFFFFFu;
    uint32_t sourceGroupGlobalIndex = 0xFFFFFFFFu;
    uint32_t perMeshInstanceBufferIndex = 0xFFFFFFFFu;
    uint32_t observedFrameIndex = 0u;
};

static_assert(sizeof(CLodVirtualShadowPredictiveInvalidationCandidate) == 32u, "CLodVirtualShadowPredictiveInvalidationCandidate size must match HLSL");

struct CLodVirtualShadowPredictedRawPage
{
    uint32_t sourceGroupGlobalIndex = 0xFFFFFFFFu;
    uint32_t physicalClipmapVirtualLow = 0u;
    uint32_t virtualHighAndInstance = 0u;
    uint32_t allocationGeneration = 0u;
    uint32_t contentGeneration = 0u;
};

static_assert(sizeof(CLodVirtualShadowPredictedRawPage) == 20u, "CLodVirtualShadowPredictedRawPage size must match HLSL");

struct CLodVirtualShadowPredictedPage
{
    uint32_t sourceGroupGlobalIndex = 0xFFFFFFFFu;
    uint32_t physicalClipmapVirtualLow = 0u;
    uint32_t virtualHighAndInstance = 0u;
    uint32_t allocationGeneration = 0u;
    uint32_t contentGeneration = 0u;

    [[nodiscard]] uint32_t PhysicalPageIndex() const noexcept {
        return physicalClipmapVirtualLow & 0x3FFFu;
    }
    // The slice: 5 bits here, the high 3 in virtualHighAndInstance bits 1-3.
    [[nodiscard]] uint32_t ClipmapIndex() const noexcept {
        return ((physicalClipmapVirtualLow >> 14u) & 0x1Fu) | (((virtualHighAndInstance >> 1u) & 0x7u) << 5u);
    }
    [[nodiscard]] uint32_t VirtualAddress() const noexcept {
        return ((physicalClipmapVirtualLow >> 19u) & 0x1FFFu) |
            ((virtualHighAndInstance & 1u) << 13u);
    }
};

static_assert(sizeof(CLodVirtualShadowPredictedPage) == 20u, "CLodVirtualShadowPredictedPage size must match HLSL");

struct CLodVirtualShadowPhysicalPageMeta
{
    uint32_t ownerVirtualAddress = 0u;
    uint32_t lastTouchedFrame = 0u;
    uint32_t flags = 0u;
    uint32_t ownerClipmapIndex = 0u;
};

static_assert(sizeof(CLodVirtualShadowPhysicalPageMeta) == 16u, "CLodVirtualShadowPhysicalPageMeta size must match HLSL");

constexpr bool CLodVirtualShadowPageTokenMatches(
    const CLodVirtualShadowPageToken& token,
    const CLodVirtualShadowPhysicalPageMeta& metadata,
    uint32_t pageEntry)
{
    return
        (metadata.flags & CLodVirtualShadowPhysicalPageResidentFlag) != 0u &&
        metadata.ownerVirtualAddress == token.ownerVirtualAddress &&
        metadata.ownerClipmapIndex == token.ownerClipmapIndex &&
        (metadata.flags >> CLodVirtualShadowPhysicalPageAllocationGenerationShift) ==
            token.allocationGeneration &&
        metadata.lastTouchedFrame == token.contentGeneration &&
        (pageEntry & (CLodVirtualShadowPageAllocatedMask |
            CLodVirtualShadowPageContentValidMask)) ==
            (CLodVirtualShadowPageAllocatedMask |
                CLodVirtualShadowPageContentValidMask) &&
        (pageEntry & CLodVirtualShadowPhysicalPageIndexMask) ==
            token.physicalPageIndex;
}

struct CLodVirtualShadowPageListHeader
{
    uint32_t freePageCount = 0u;
    uint32_t reusablePageCount = 0u;
    uint32_t pad0 = 0u;
    uint32_t pad1 = 0u;
};

static_assert(sizeof(CLodVirtualShadowPageListHeader) == 16u, "CLodVirtualShadowPageListHeader size must match HLSL");

struct CLodVirtualShadowRuntimeState
{
    uint32_t clipmapCount = 0u;
    uint32_t supportedClipmapCount = 0u;
    uint32_t virtualResolution = 0u;
    uint32_t pageTableResolution = 0u;
    uint32_t physicalAtlasPagesWide = 0u;
    uint32_t physicalAtlasPagesHigh = 0u;
    uint32_t maxPhysicalPages = 0u;
    uint32_t maxAllocationRequests = 0u;
    float directionalLodBias = CLodVirtualShadowDefaultDirectionalLodBias;
};

static_assert(sizeof(CLodVirtualShadowRuntimeState) == 36u, "CLodVirtualShadowRuntimeState size must match expected layout");

struct CLodVirtualShadowStats
{
    uint32_t activeClipmapCount = 0u;
    uint32_t validClipmapCount = 0u;
    uint32_t allocationRequestCount = 0u;
    uint32_t allocationDispatchGroupCount = 0u;
    uint32_t freePhysicalPageCount = 0u;
    uint32_t reusablePhysicalPageCount = 0u;
    uint32_t setupResetApplied = 0u;
    uint32_t markRequestOverflowCount = 0u;
    uint32_t setupResetForced = 0u;
    uint32_t setupResetNoPreviousState = 0u;
    uint32_t setupResetStructureMismatch = 0u;
    uint32_t setupResetLightDirectionChanged = 0u;
    float currentAllocationPercentage = 0.0f;
    float targetPressureLodBias = 0.0f;
    float smoothedPressureLodBias = 0.0f;
    uint32_t framesSinceOverBudget = 0u;
    uint32_t configuredPageRenderBudget = 0u;
    uint32_t configuredUpgradePageRenderBudget = 0u;
    uint32_t normalEligiblePageCount = 0u;
    uint32_t normalAdmittedPageCount = 0u;
    uint32_t normalDeferredPageCount = 0u;
    uint32_t upgradeEligiblePageCount = 0u;
    uint32_t upgradeAdmittedPageCount = 0u;
    uint32_t upgradeDeferredPageCount = 0u;
    uint32_t invalidUpgradeDependencyCount = 0u;
    uint32_t admittedPageCount = 0u;
    uint32_t normalRenderedPageCount = 0u;
    uint32_t upgradeRenderedPageCount = 0u;
    uint32_t upgradeCandidateInputCount = 0u;
    uint32_t upgradeRawPageCount = 0u;
    uint32_t upgradeRawPageOverflowCount = 0u;
    uint32_t readyUpgradePageCount = 0u;
    uint32_t readyUpgradePageOverflowCount = 0u;
    uint32_t upgradeCandidateAppendOverflowCount = 0u;
    uint32_t cumulativeUpgradePageAdmittedCount = 0u;
    uint32_t cumulativeUpgradePageRenderedCount = 0u;
    uint32_t cumulativeUpgradeCandidateAppendOverflowCount = 0u;
    uint32_t cumulativeUpgradeQueueOverflowCount = 0u;
    uint32_t upgradeInvalidationInputCount = 0u;
    uint32_t upgradeInvalidationRejectedInputCount = 0u;
    uint32_t upgradeInvalidationAllocatedPageTouchCount = 0u;
    uint32_t cumulativeUpgradeInvalidationInputCount = 0u;
    uint32_t cumulativeUpgradeInvalidationAllocatedPageTouchCount = 0u;
    uint32_t pageTableOwnerMismatchCount = 0u;
    uint32_t contentValidOwnerMismatchCount = 0u;
    uint32_t newlyAllocatedPageCount = 0u;
    uint32_t physicalPageClearCount = 0u;
    uint32_t dynamicPageClearCount = 0u;
    uint32_t composedPageCount = 0u;
    uint32_t markResidentTagMismatchCount = 0u;
    uint32_t renderedWithoutMatchingClearCount = 0u;
    uint32_t syntheticEmptyValidPageCount = 0u;
    uint32_t blockExpandedRequestedRecordCount = 0u;
    uint32_t blockExpandedCommittedRecordCount = 0u;
    uint32_t blockExpandedDroppedRecordCount = 0u;
    uint32_t rasterWorkDroppedCount = 0u;
    uint32_t emptyAdmittedCompletedCount = 0u;
    uint32_t upgradeCooldownDeferredPageCount = 0u;
    uint32_t setupWrappedClearedPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t setupStaleDirtyClearedPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t markResidentCleanHits[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t markResidentDirtyHits[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t preAllocateNonZeroPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t preAllocateDirtyPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t selectedPixels[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t projectionRejectedPixels[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t requestedPages[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t nonZeroPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t allocatedPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t dirtyPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t clearedUnwrittenDirtyPages[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t visitedPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t visitedDirtyPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t predictiveInvalidatedPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t invalidatedCurrentBoundsPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t invalidatedPreviousBoundsPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    // Receiver-side outcome of the primary deferred pass's directional lookup,
    // counted per pixel (only while frame telemetry is enabled).
    uint32_t receiverLookupPixels = 0u;
    uint32_t receiverPreferredSampledPixels = 0u;
    uint32_t receiverFallbackOnePixels = 0u;
    uint32_t receiverFallbackTwoPixels = 0u;
    uint32_t receiverNoSamplePixels = 0u;
    uint32_t receiverPreferredUnallocatedPixels = 0u;
    uint32_t receiverPreferredNotVisitedPixels = 0u;
    uint32_t receiverPreferredNoContentPixels = 0u;
    uint32_t receiverPreferredTagMismatchPixels = 0u;
    uint32_t receiverPreferredDepthMissingPixels = 0u;
    uint32_t receiverTexelClearedPixels = 0u;
    uint32_t receiverShadowedPixels = 0u;
    // Reprojected against the previous frame (CLodReceiverHistory).
    uint32_t receiverHistoryValidPixels = 0u;
    uint32_t receiverFlipPixels = 0u;
    uint32_t receiverHardFlipPixels = 0u;
    uint32_t receiverFlipClipChangedPixels = 0u;
    uint32_t receiverFlipSamePagePixels = 0u;
    uint32_t receiverFlipPageChangedPixels = 0u;
    uint32_t receiverHardFlipSamePagePixels = 0u;
    uint32_t receiverSoftOnlyFlipPixels = 0u;
    uint32_t receiverFlipToLitPixels = 0u;
    uint32_t receiverFlipPageChangedByClip[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    // Screen-centre probe: current/previous packed outcome and physical page.
    uint32_t receiverProbe[4] = {};
};

static_assert(
    sizeof(CLodVirtualShadowStats) == (83u * sizeof(uint32_t)) + (19u * CLodVirtualShadowMaxSupportedClipmapCount * sizeof(uint32_t)),
    "CLodVirtualShadowStats size must match HLSL");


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
