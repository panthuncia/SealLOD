#ifndef AVBOIT_TYPES_HLSLI
#define AVBOIT_TYPES_HLSLI

// AVBOIT order-independent transparency GPU types and defaults. structs.hlsli includes this at their original
// position, so declaration order is unchanged.

static const uint CLOD_AVBOIT_VBOIT_DEFAULT_SLICE_COUNT = 16u;
static const uint CLOD_AVBOIT_VBOIT_DEFAULT_VIRTUAL_SLICE_COUNT = 32u;
static const uint CLOD_AVBOIT_VBOIT_DEPTH_WARP_LUT_RESOLUTION = 8192u;
static const uint CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR = 4u;
static const float CLOD_AVBOIT_VBOIT_EXTINCTION_QUANTIZATION_SCALE = 4096.0f;
static const float CLOD_AVBOIT_VBOIT_DEFAULT_DEPTH_DISTRIBUTION_EXPONENT = 1.0f;
static const float CLOD_AVBOIT_VBOIT_DEFAULT_LOOKUP_DEPTH_BIAS_IN_SLICES = 2.0f;
static const float CLOD_AVBOIT_VBOIT_DEFAULT_ZERO_TRANSMITTANCE_THRESHOLD = 1.0e-3f;
static const float CLOD_AVBOIT_VBOIT_DEFAULT_RESOLUTION_SCALE = 0.25f;
static const float CLOD_AVBOIT_VBOIT_MIN_DEPTH_DISTRIBUTION_EXPONENT = 0.5f;
static const float CLOD_AVBOIT_VBOIT_MAX_DEPTH_DISTRIBUTION_EXPONENT = 2.0f;

struct CLodAVBOITConfig
{
    uint occupancyUAVDescriptorIndex;
    uint coverageUAVDescriptorIndex;
    uint occupancySliceMaskUAVDescriptorIndex;
    uint depthWarpLUTSRVDescriptorIndex;
    uint scalarExtinctionUAVDescriptorIndex;
    uint chromaticExtinctionUAVDescriptorIndex;
    uint integratedTransmittanceUAVDescriptorIndex;
    uint shadingTransmittanceSRVDescriptorIndex;
    uint zeroTransmittanceSliceUAVDescriptorIndex;
    uint sliceCount;
    uint virtualSliceCount;
    uint lowResolutionWidth;
    uint lowResolutionHeight;
    float viewNearDepth;
    float viewFarDepth;
    float depthDistributionExponent;
    float lookupDepthBiasInSlices;
    float zeroTransmittanceThreshold;
    float pad0;
};

static const uint CLOD_AVBOIT_VBOIT_DEPTH_WARP_FLAG_FILTER_TO_NEXT = 1u;

struct CLodAVBOITDepthWarpLUTEntry
{
    float warpedSliceCoordinate;
    uint flags;
};

struct CLodAVBOITFitState
{
    uint fittedVirtualSliceCount;
    uint occupiedVirtualSliceCount;
    float fittedDepthDistributionExponent;
    uint pad1;
};

struct CLodAVBOITEarlyDepthTileIndirectCommand
{
    uint lowResolutionPixelX;
    uint lowResolutionPixelY;
    uint zeroTransmittanceSlice;
    uint vertexCountPerInstance;
    uint instanceCount;
    uint startVertexLocation;
    uint startInstanceLocation;
};

#endif // AVBOIT_TYPES_HLSLI
