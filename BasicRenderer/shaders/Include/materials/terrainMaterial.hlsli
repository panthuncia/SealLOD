#ifndef __BR_TERRAIN_MATERIAL_HLSLI__
#define __BR_TERRAIN_MATERIAL_HLSLI__

// BasicRenderer's terrain material: the terrain module's terrain.sample (Plugins/Terrain, TerrainShaders/include/terrain.hlsli)
// for a MATERIAL_TERRAIN material. Terrain keeps its own surface, TerrainSurface: material parameters and its RVT lookup's debug
// state. It never becomes MaterialInputs (Materials_Cutover.md C5). Its closure is the slab's base layer with the OpenPBR
// defaults (terrain has no OpenPBR row). Evaluation writes it through the surface encoder (terrainSurfaceWrite.hlsli); ray hits
// light it from the same closure (terrainSurfaceTree.hlsli, BrTerrainFillFragment).

#include "include/structs.hlsli"
#include "include/materialFlags.hlsli"
#include "include/utilities.hlsli"

// Path tracing and reflections evaluate ray hits: only a primary hit gets parallax, glint and stochastic tiling.
#if defined(CLOD_RESOLVE_PATH_HIT)
#define TERRAIN_SECONDARY_HITS 1
#define TERRAIN_HIT_IS_PRIMARY() (g_clodPathHitIsPrimary)
#endif

#include "TerrainShaders/include/terrain.hlsli"

// A terrain pixel as the resolve carries it: the terrain's surface and the identity its SARP record stores.
struct BrTerrainMaterial
{
    TerrainSurface surface;
    uint2 sourceObjectId;
    uint2 sourceMaterialId;
    uint materialTableIndex;
    uint semanticFamily;
    uint surfaceFlags;
    uint diagnosticReason;
};

// A surface before evaluation: no RVT lookup, no selected mip, no glint.
TerrainSurface BrTerrainSurfaceEmpty()
{
    TerrainSurface surface = (TerrainSurface)0;
    surface.hostFeedback.selectedMaterialMipLevel = MATERIAL_DEBUG_INVALID_MIP_LEVEL;
    surface.hostFeedback.selectedMaterialMipMaxLevel = 0u;
    surface.rvtRequestedMip = MATERIAL_DEBUG_INVALID_MIP_LEVEL;
    surface.rvtResidentMip = MATERIAL_DEBUG_INVALID_MIP_LEVEL;
    surface.rvtPageTableIndex = 0xffffffffu;
    surface.rvtPhysicalPageIndex = 0xffffffffu;
    surface.rvtAtlasPoolIndex = 0xffffffffu;
    surface.rvtOwnerPageTableIndex = 0xffffffffu;
    surface.rvtPageCoord = 0xffffffffu.xx;
    surface.glintParameters = float4(1.0e6f, 0.02f, 1.0f, 0.0f);
    return surface;
}

// The terrain's surface at a point, for a material with MATERIAL_TERRAIN; an empty surface for any other.
TerrainSurface BrTerrainEvaluate(uint materialFlags, uint terrainSetIndex, float3 positionWS, float3 dpdxWS, float3 dpdyWS, float3 normalWSBase,
    float3 vertexColor)
{
    TerrainSurface surface = BrTerrainSurfaceEmpty();
    if ((materialFlags & MATERIAL_TERRAIN) != 0u)
    {
        const uint sampleFlags = (materialFlags & MATERIAL_GEOMETRIC_DISPLACEMENT) != 0u ? TERRAIN_SAMPLE_GEOMETRIC_DISPLACEMENT : 0u;
        TerrainEvaluateSurface(sampleFlags, terrainSetIndex, positionWS, dpdxWS, dpdyWS, normalWSBase, vertexColor, surface);
    }
    return surface;
}

// The terrain's closure 0: the slab's base layer from its albedo and metalness with the OpenPBR defaults.
SlabMaterialBase BrTerrainSlabBase(TerrainSurface surface)
{
    return MakeSlabMaterialBaseFromRow(surface.albedo, surface.metallic, DefaultOpenPBRMaterialInfo());
}

// The fragment of a terrain ray hit, as FillFragmentInfoDirect fills a material's.
void BrTerrainFillFragment(inout FragmentInfo fragment, TerrainSurface surface, float3 viewWS, float2 pixelCoords, uint screenSpaceAOMode,
    bool isFrontFace, uint materialFlags)
{
    fragment.selectedMaterialMipLevel = surface.hostFeedback.selectedMaterialMipLevel;
    fragment.selectedMaterialMipMaxLevel = surface.hostFeedback.selectedMaterialMipMaxLevel;
    fragment.parallaxApplied = surface.parallaxApplied;
    fragment.geometricHeightDebug = surface.geometricHeightDebug;
    FillFragmentInfoFromBase(fragment, BrTerrainSlabBase(surface), surface.normalWS, surface.roughness, surface.emissive, surface.opacity,
        surface.ambientOcclusion, viewWS, pixelCoords, screenSpaceAOMode, false, isFrontFace, materialFlags);
}

#endif // __BR_TERRAIN_MATERIAL_HLSLI__
