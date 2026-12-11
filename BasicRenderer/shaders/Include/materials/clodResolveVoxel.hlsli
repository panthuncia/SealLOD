#ifndef CLOD_RESOLVE_VOXEL_HLSLI
#define CLOD_RESOLVE_VOXEL_HLSLI

// The terrain's evaluation for a pixel the voxel rasterizer wrote. The voxel's geometry comes from the fetch (ClodFetchVoxel,
// clod/clodFetch.hlsli). Content voxels evaluate through their program's voxel variant. Requires clodResolveTypes.hlsli.

// Fills a resolve sample from a voxel geometry sample, evaluating the terrain there.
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
    // Terrain's own surface at the voxel (terrainMaterial.hlsli).
    sample.terrain = (BrTerrainMaterial)0;
    sample.terrain.surface = BrTerrainEvaluate(materialFlags, materialInfo.terrainSetIndex, geo.positionWS, geo.dpdxWS, geo.dpdyWS, geo.normalWS,
        geo.vertexColor);
    sample.terrain.surface.opacity *= geo.voxelOpacity;
    return true;
}

#endif // CLOD_RESOLVE_VOXEL_HLSLI
