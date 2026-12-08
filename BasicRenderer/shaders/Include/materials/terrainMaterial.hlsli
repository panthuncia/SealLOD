#ifndef __BR_TERRAIN_MATERIAL_HLSLI__
#define __BR_TERRAIN_MATERIAL_HLSLI__

// BasicRenderer's terrain material: the terrain module's terrain.sample (Plugins/Terrain, TerrainShaders/include/terrain.hlsli)
// for a MATERIAL_TERRAIN material, into MaterialInputs. The module returns material parameters and its RVT lookup's debug state
// (TerrainSurface); MaterialInputs carries both on to shading and the OUTPUT_TERRAIN_* debug views.

#include "include/structs.hlsli"
#include "include/materialFlags.hlsli"
#include "include/utilities.hlsli"

// Path tracing and reflections evaluate ray hits: only a primary hit gets parallax, glint and stochastic tiling.
#if defined(CLOD_RESOLVE_PATH_HIT)
#define TERRAIN_SECONDARY_HITS 1
#define TERRAIN_HIT_IS_PRIMARY() (g_clodPathHitIsPrimary)
#endif

#include "TerrainShaders/include/terrain.hlsli"

TerrainSurface TerrainSurfaceFromMaterialInputs(in MaterialInputs inputs)
{
    TerrainSurface surface;
    surface.albedo = inputs.albedo;
    surface.normalWS = inputs.normalWS;
    surface.emissive = inputs.emissive;
    surface.metallic = inputs.metallic;
    surface.roughness = inputs.roughness;
    surface.opacity = inputs.opacity;
    surface.ambientOcclusion = inputs.ambientOcclusion;
    surface.parallaxApplied = inputs.parallaxApplied;
    surface.glintEnabled = inputs.glintEnabled;
    surface.glintParameters = inputs.glintParameters;
    surface.glintUv = inputs.glintUv;
    surface.glintDUVdx = inputs.glintDUVdx;
    surface.glintDUVdy = inputs.glintDUVdy;
    surface.geometricHeightDebug = inputs.geometricHeightDebug;
    surface.rvtDebugFlags = inputs.terrainRvtDebugFlags;
    surface.rvtRequestedMip = inputs.terrainRvtRequestedMip;
    surface.rvtResidentMip = inputs.terrainRvtResidentMip;
    surface.rvtPageTableIndex = inputs.terrainRvtPageTableIndex;
    surface.rvtPhysicalPageIndex = inputs.terrainRvtPhysicalPageIndex;
    surface.rvtAtlasPoolIndex = inputs.terrainRvtAtlasPoolIndex;
    surface.rvtOwnerPageTableIndex = inputs.terrainRvtOwnerPageTableIndex;
    surface.rvtFallbackReason = inputs.terrainRvtFallbackReason;
    surface.rvtPageCoord = inputs.terrainRvtPageCoord;
    surface.rvtPageUv = inputs.terrainRvtPageUv;
    surface.rvtAtlasUv = inputs.terrainRvtAtlasUv;
    surface.rvtPhysicalTileUv = inputs.terrainRvtPhysicalTileUv;
    surface.rvtSampleAlbedo = inputs.terrainRvtSampleAlbedo;
    surface.rvtSampleAlbedoPoint = inputs.terrainRvtSampleAlbedoPoint;
    surface.rvtSampleNormal = inputs.terrainRvtSampleNormal;
    surface.rvtSampleMaterial = inputs.terrainRvtSampleMaterial;
    surface.rvtHeightScale = inputs.terrainRvtHeightScale;
    surface.rvtLocal = inputs.terrainRvtLocal;
    surface.rvtTerrainClipCount = inputs.terrainRvtTerrainClipCount;
    surface.hostFeedback.selectedMaterialMipLevel = inputs.selectedMaterialMipLevel;
    surface.hostFeedback.selectedMaterialMipMaxLevel = inputs.selectedMaterialMipMaxLevel;
    return surface;
}

void TerrainSurfaceToMaterialInputs(in TerrainSurface surface, inout MaterialInputs inputs)
{
    inputs.albedo = surface.albedo;
    inputs.normalWS = surface.normalWS;
    inputs.coatNormalWS = surface.normalWS;
    inputs.emissive = surface.emissive;
    inputs.metallic = surface.metallic;
    inputs.roughness = surface.roughness;
    inputs.opacity = surface.opacity;
    inputs.ambientOcclusion = surface.ambientOcclusion;
    inputs.parallaxApplied = surface.parallaxApplied;
    inputs.glintEnabled = surface.glintEnabled;
    inputs.glintParameters = surface.glintParameters;
    inputs.glintUv = surface.glintUv;
    inputs.glintDUVdx = surface.glintDUVdx;
    inputs.glintDUVdy = surface.glintDUVdy;
    inputs.geometricHeightDebug = surface.geometricHeightDebug;
    inputs.terrainRvtDebugFlags = surface.rvtDebugFlags;
    inputs.terrainRvtRequestedMip = surface.rvtRequestedMip;
    inputs.terrainRvtResidentMip = surface.rvtResidentMip;
    inputs.terrainRvtPageTableIndex = surface.rvtPageTableIndex;
    inputs.terrainRvtPhysicalPageIndex = surface.rvtPhysicalPageIndex;
    inputs.terrainRvtAtlasPoolIndex = surface.rvtAtlasPoolIndex;
    inputs.terrainRvtOwnerPageTableIndex = surface.rvtOwnerPageTableIndex;
    inputs.terrainRvtFallbackReason = surface.rvtFallbackReason;
    inputs.terrainRvtPageCoord = surface.rvtPageCoord;
    inputs.terrainRvtPageUv = surface.rvtPageUv;
    inputs.terrainRvtAtlasUv = surface.rvtAtlasUv;
    inputs.terrainRvtPhysicalTileUv = surface.rvtPhysicalTileUv;
    inputs.terrainRvtSampleAlbedo = surface.rvtSampleAlbedo;
    inputs.terrainRvtSampleAlbedoPoint = surface.rvtSampleAlbedoPoint;
    inputs.terrainRvtSampleNormal = surface.rvtSampleNormal;
    inputs.terrainRvtSampleMaterial = surface.rvtSampleMaterial;
    inputs.terrainRvtHeightScale = surface.rvtHeightScale;
    inputs.terrainRvtLocal = surface.rvtLocal;
    inputs.terrainRvtTerrainClipCount = surface.rvtTerrainClipCount;
    inputs.selectedMaterialMipLevel = surface.hostFeedback.selectedMaterialMipLevel;
    inputs.selectedMaterialMipMaxLevel = surface.hostFeedback.selectedMaterialMipMaxLevel;
}

void ApplyTerrainMaterialFlags(uint materialFlags, uint terrainSetIndex, in float3 positionWS, in float3 dpdxWS, in float3 dpdyWS,
    in float3 normalWSBase, in float3 vertexColor, inout MaterialInputs inputs)
{
    if ((materialFlags & MATERIAL_TERRAIN) == 0u)
    {
        return;
    }
    const uint sampleFlags = (materialFlags & MATERIAL_GEOMETRIC_DISPLACEMENT) != 0u ? TERRAIN_SAMPLE_GEOMETRIC_DISPLACEMENT : 0u;
    TerrainSurface surface = TerrainSurfaceFromMaterialInputs(inputs);
    TerrainEvaluateSurface(sampleFlags, terrainSetIndex, positionWS, dpdxWS, dpdyWS, normalWSBase, vertexColor, surface);
    TerrainSurfaceToMaterialInputs(surface, inputs);
}

void ApplyTerrainMaterial(in MaterialInfo materialInfo, in float3 positionWS, in float3 dpdxWS, in float3 dpdyWS, in float3 normalWSBase,
    in float3 vertexColor, inout MaterialInputs inputs)
{
    ApplyTerrainMaterialFlags(materialInfo.materialFlags, materialInfo.terrainSetIndex, positionWS, dpdxWS, dpdyWS, normalWSBase, vertexColor, inputs);
}

void ApplyTerrainMaterial(in MaterialEvalInfo materialInfo, in float3 positionWS, in float3 dpdxWS, in float3 dpdyWS, in float3 normalWSBase,
    in float3 vertexColor, inout MaterialInputs inputs)
{
    ApplyTerrainMaterialFlags(materialInfo.materialFlags, materialInfo.terrainSetIndex, positionWS, dpdxWS, dpdyWS, normalWSBase, vertexColor, inputs);
}

#endif // __BR_TERRAIN_MATERIAL_HLSLI__
