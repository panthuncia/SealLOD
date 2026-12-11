#ifndef CLOD_RESOLVE_TYPES_HLSLI
#define CLOD_RESOLVE_TYPES_HLSLI

// The samples the CLod resolve paths produce, from full debug detail down to colour only. Material evaluation fills them
// from a ClodGeometrySample (clod/clodFetch.hlsli).
//
// A sample's material is MaterialInputs (member materialInputs), except in the terrain variants (PSO_TERRAIN): there it is the
// terrain's own surface (member terrain, BrTerrainMaterial, terrainMaterial.hlsli), which never becomes MaterialInputs
// (Materials_Cutover.md C5). CLOD_COPY_SAMPLE_MATERIAL copies whichever the variant has.

#if defined(PSO_TERRAIN)
#include "include/materials/terrainMaterial.hlsli"
#define CLOD_SAMPLE_MATERIAL_MEMBER BrTerrainMaterial terrain;
#define CLOD_COPY_SAMPLE_MATERIAL(dst, src) (dst).terrain = (src).terrain
#else
#define CLOD_SAMPLE_MATERIAL_MEMBER MaterialInputs materialInputs;
#define CLOD_COPY_SAMPLE_MATERIAL(dst, src) (dst).materialInputs = (src).materialInputs
#endif

struct ClodResolvedSample
{
    uint2 pixelCoords;
    float linearDepth;
    uint clusterIndex;
    uint meshletTriangleIndex;
    uint meshletIndex;
    float3 positionWS;
    float3 positionVS;
    float3 normalWSBase;
    float3 normalOS;
    float3 vertexColor;
    float3 dpdxWS;
    float3 dpdyWS;
    float2 motionVector;
    uint materialFlags;
    CLOD_SAMPLE_MATERIAL_MEMBER
};

struct ClodShadingSample
{
    float linearDepth;
    float3 positionWS;
    float3 positionVS;
    uint materialFlags;
    CLOD_SAMPLE_MATERIAL_MEMBER
};

struct ClodGBufferColorSample
{
    float2 motionVector;
    CLOD_SAMPLE_MATERIAL_MEMBER
};

struct ClodGBufferDebugSample
{
    uint meshletIndex;
    uint geometryGroupIndex;
    bool isVoxelPath;
    float3 normalOS;
    float2 materialDebugUv;
    float materialDebugUvValid;
    float2 materialDebugUvDerivative;
    float2 voxelDebugUvDensity;
    float3 reyesDebugSourceBarycentrics;
    uint materialDebugFlags;
    float2 motionVector;
    CLOD_SAMPLE_MATERIAL_MEMBER
};

struct ClodResolvedGBufferSample
{
    uint meshletIndex;
    uint geometryGroupIndex;
    bool isVoxelPath;
    float3 normalOS;
    float2 materialDebugUv;
    float materialDebugUvValid;
    float2 materialDebugUvDerivative;
    float2 voxelDebugUvDensity;
    float3 reyesDebugSourceBarycentrics;
    uint materialDebugFlags;
    float2 motionVector;
    CLOD_SAMPLE_MATERIAL_MEMBER
};

struct ClodResolvedCommonSample
{
    float linearDepth;
    uint clusterIndex;
    uint meshletTriangleIndex;
    uint meshletIndex;
    uint geometryGroupIndex;
    bool isVoxelPath;
    float3 positionWS;
    float3 positionVS;
    float3 normalWSBase;
    float3 normalOS;
    float3 vertexColor;
    float2 materialDebugUv;
    float materialDebugUvValid;
    float2 materialDebugUvDerivative;
    float2 voxelDebugUvDensity;
    float3 reyesDebugSourceBarycentrics;
    float3 dpdxWS;
    float3 dpdyWS;
    float2 motionVector;
    uint materialFlags;
    CLOD_SAMPLE_MATERIAL_MEMBER
};

#endif // CLOD_RESOLVE_TYPES_HLSLI
