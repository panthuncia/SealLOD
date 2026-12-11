#ifndef CLOD_RESOLVE_TYPES_HLSLI
#define CLOD_RESOLVE_TYPES_HLSLI

// The samples the CLod terrain resolve produces (clodResolveCommon.hlsli), from full debug detail down to colour only, filled from
// a ClodGeometrySample (clod/clodFetch.hlsli). A sample's material is the terrain's own surface (member terrain,
// BrTerrainMaterial, terrainMaterial.hlsli; Materials_Cutover.md C5); CLOD_COPY_SAMPLE_MATERIAL copies it.

#include "include/materials/terrainMaterial.hlsli"
#define CLOD_SAMPLE_MATERIAL_MEMBER BrTerrainMaterial terrain;
#define CLOD_COPY_SAMPLE_MATERIAL(dst, src) (dst).terrain = (src).terrain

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
