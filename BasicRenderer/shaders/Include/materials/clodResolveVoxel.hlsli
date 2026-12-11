#ifndef CLOD_RESOLVE_VOXEL_HLSLI
#define CLOD_RESOLVE_VOXEL_HLSLI

// Material evaluation for a pixel the voxel rasterizer wrote. The voxel's surface comes from the geometry fetch
// (ClodFetchVoxel, clod/clodFetch.hlsli). A terrain variant (PSO_TERRAIN) evaluates the terrain there instead.
// Requires clodResolveTypes.hlsli.

MaterialInputs BuildVoxelMaterialInputs(
    MaterialInfo materialInfo,
    uint materialFlags,
    float3 normalWS,
    float3 posWS,
    float2 uv,
    float2 dUVdx,
    float2 dUVdy,
    float opacity)
{
    MaterialUvCache uvCache = BuildSingleUvCache(uv, dUVdx, dUVdy);
    ApplyMaterialUvTransformToCache(uvCache, materialInfo);
    const uint voxelMaterialFlags = materialFlags & ~(MATERIAL_NORMAL_MAP | MATERIAL_PARALLAX | MATERIAL_GEOMETRIC_DISPLACEMENT);
    MaterialUvBindings uvBindings = BuildMaterialUvBindings(materialInfo, voxelMaterialFlags, uvCache);

    MaterialInputs inputs;
    SampleMaterialFromUvCacheRuntime(
        uvCache,
        uvBindings,
        normalWS,
        posWS,
        float3(1.0f, 1.0f, 1.0f),
        materialInfo,
        voxelMaterialFlags,
        float3(0.0f, 0.0f, 0.0f),
        float3(0.0f, 0.0f, 0.0f),
        inputs);
    inputs.opacity *= opacity;
    return inputs;
}

// Fills a resolve sample from a voxel geometry sample, evaluating the voxel's material.
bool ResolveClodVoxelCommonSample(ClodGeometrySample geo, out ClodResolvedCommonSample sample)
{
    sample = (ClodResolvedCommonSample)0;

    StructuredBuffer<MaterialInfo> materialDataBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    MaterialInfo materialInfo = materialDataBuffer[ClodHostMaterialDataIndex(geo.materialSlot)];
    const uint materialFlags = materialInfo.materialFlags;

    sample.linearDepth = geo.linearDepth;
    sample.clusterIndex = geo.visibleClusterIndex;
    sample.meshletTriangleIndex = geo.triangleIndex;
    sample.meshletIndex = geo.meshletIndex;
    sample.geometryGroupIndex = geo.geometryGroupIndex;
    sample.isVoxelPath = true;
    sample.positionWS = geo.positionWS;
    sample.positionVS = geo.positionVS;
    sample.normalWSBase = geo.normalWS;
    sample.normalOS = geo.normalOS;
    sample.vertexColor = geo.vertexColor;
    sample.materialDebugUv = geo.voxelUv.uv;
    sample.materialDebugUvValid = 1.0f;
    sample.materialDebugUvDerivative = float2(length(geo.voxelUv.dUVdx), length(geo.voxelUv.dUVdy));
    sample.voxelDebugUvDensity = geo.voxelUvDensity;
    sample.dpdxWS = geo.dpdxWS;
    sample.dpdyWS = geo.dpdyWS;
    sample.motionVector = geo.motionVector;
    sample.materialFlags = materialFlags;
#if defined(PSO_TERRAIN)
    // Terrain's own surface at the voxel (terrainMaterial.hlsli), never MaterialInputs.
    sample.terrain = (BrTerrainMaterial)0;
    sample.terrain.surface = BrTerrainEvaluate(materialFlags, materialInfo.terrainSetIndex, geo.positionWS, geo.dpdxWS, geo.dpdyWS, geo.normalWS,
        geo.vertexColor);
    sample.terrain.surface.opacity *= geo.voxelOpacity;
#else
    sample.materialInputs = BuildVoxelMaterialInputs(
        materialInfo,
        materialFlags,
        geo.normalWS,
        geo.positionWS,
        geo.voxelUv.uv,
        geo.voxelUv.dUVdx,
        geo.voxelUv.dUVdy,
        geo.voxelOpacity);
#endif
    return true;
}

#endif // CLOD_RESOLVE_VOXEL_HLSLI
