#pragma once

#include <cstdint>

// The AVBOIT GPU layouts and defaults, shared by the transparency module's passes and a geometry provider's transparent raster
// (CLod's, for one). The HLSL twins are shaders/include/avboitTypes.hlsli. The names keep their CLod prefix from when the
// technique was CLod's.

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
