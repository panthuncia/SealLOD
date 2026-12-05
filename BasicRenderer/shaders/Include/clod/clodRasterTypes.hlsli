#ifndef CLOD_RASTER_TYPES_HLSLI
#define CLOD_RASTER_TYPES_HLSLI

// CLod raster and visibility GPU types: the visibility-buffer pixel shader input, per-view raster info and the
// deep visibility node list. structs.hlsli includes this at its original position, so declaration order is unchanged.

// The virtual shadow raster's output is kept small: a mesh shader group's outputs are allocated at their declared
// maximum, out of the same SM memory as groupshared, so every per-vertex word costs groups in flight.
#if defined(CLOD_RASTER_OUTPUT_VIRTUAL_SHADOW) && CLOD_RASTER_OUTPUT_VIRTUAL_SHADOW
#define CLOD_VSM_RASTER_OUTPUT 1
#else
#define CLOD_VSM_RASTER_OUTPUT 0
#endif
// Clip distances that cut a block-local record's triangles to its block's active pages. The virtual shadow pixel
// shader rejects pixels outside them anyway, so these only trade output space for pixel shader invocations.
#ifndef CLOD_VSM_RASTER_BLOCK_CLIP_DISTANCES
#define CLOD_VSM_RASTER_BLOCK_CLIP_DISTANCES 1
#endif

struct VisBufferPSInput
{
    float4 position : SV_POSITION; // Screen-space position, required for rasterization
#if CLOD_VSM_RASTER_OUTPUT && CLOD_VSM_RASTER_BLOCK_CLIP_DISTANCES
    float4 virtualShadowClipDistances : SV_ClipDistance0;
#endif
    float linearDepth : TEXCOORD0;
#if defined(CLOD_AVBOIT_FORWARD_TRANSPARENT)
#ifndef CLOD_FORWARD_UV_SET_COUNT
#define CLOD_FORWARD_UV_SET_COUNT 8
#endif
    float3 positionWorldSpace : TEXCOORD1;
    float3 normalWorldSpace : TEXCOORD2;
#if !defined(CLOD_FORWARD_VERTEX_COLOR) || CLOD_FORWARD_VERTEX_COLOR
    float3 color : TEXCOORD3;
#endif
#if CLOD_FORWARD_UV_SET_COUNT > 0
    float4 uvSet01 : TEXCOORD4;
#endif
#if CLOD_FORWARD_UV_SET_COUNT > 2
    float4 uvSet23 : TEXCOORD5;
#endif
#if CLOD_FORWARD_UV_SET_COUNT > 4
    float4 uvSet45 : TEXCOORD6;
#endif
#if CLOD_FORWARD_UV_SET_COUNT > 6
    float4 uvSet67 : TEXCOORD7;
#endif
    nointerpolation uint rasterMaterial : TEXCOORD8;
#if defined (PSO_ALPHA_TEST)
    float2 texcoord : TEXCOORD9;
#endif
#if !defined(CLOD_RASTER_SINGLE_VIEW)
    nointerpolation uint viewID : TEXCOORD11;
#endif
#else
#if defined (PSO_ALPHA_TEST)
    float2 texcoord : TEXCOORD1;
    nointerpolation uint rasterMaterial : TEXCOORD2;
#if !CLOD_VSM_RASTER_OUTPUT
    nointerpolation uint visibleClusterIndex : TEXCOORD3;
#endif
#if !defined(CLOD_RASTER_SINGLE_VIEW)
    nointerpolation uint viewID : TEXCOORD4;
#endif
#if defined(CLOD_RASTER_OUTPUT_VIRTUAL_SHADOW) && CLOD_RASTER_OUTPUT_VIRTUAL_SHADOW
    nointerpolation uint shadowClipmapIndex : TEXCOORD5;
#endif
#else
#if !CLOD_VSM_RASTER_OUTPUT
    nointerpolation uint visibleClusterIndex : TEXCOORD1;
#endif
#if !defined(CLOD_RASTER_SINGLE_VIEW)
    nointerpolation uint viewID : TEXCOORD2;
#endif
#if defined(CLOD_RASTER_OUTPUT_VIRTUAL_SHADOW) && CLOD_RASTER_OUTPUT_VIRTUAL_SHADOW
    nointerpolation uint shadowClipmapIndex : TEXCOORD3;
#endif
#endif
#endif
};

struct VisibilityPerPrimitive
{
    uint triangleIndex : SV_PrimitiveID;
};

struct ClodViewRasterInfo
{
    uint visibilityUAVDescriptorIndex;
    uint opaqueVisibilitySRVDescriptorIndex;
    uint deepVisibilityHeadPointerUAVDescriptorIndex;
    uint scissorMinX;
    uint scissorMinY;
    uint scissorMaxX;
    uint scissorMaxY;
    float viewportScaleX;
    float viewportScaleY;
    uint pad0;
    uint pad1;
    uint pad2;
};

struct CLodDeepVisibilityNode
{
    uint64_t visKey;
    uint next;
    uint flags;
};

struct CLodDeepVisibilityStats
{
    uint truncatedPixelCount;
    uint truncatedNodeCount;
    uint totalResolvedSamples;
    uint maxRawNodeCount;
    uint maxResolvedSamples;
    uint pad0;
    uint pad1;
    uint pad2;
};

#endif // CLOD_RASTER_TYPES_HLSLI
