#ifndef __BR_TERRAIN_MATERIAL_HLSLI__
#define __BR_TERRAIN_MATERIAL_HLSLI__

// BasicRenderer's terrain material: the terrain module's terrain.sample (Plugins/Terrain, TerrainShaders/include/terrain.hlsli)
// for a MATERIAL_TERRAIN material. Terrain keeps its own surface, TerrainSurface: material parameters and its RVT lookup's debug
// state (Materials_Cutover.md C5). Its closure is the slab's base layer with the OpenPBR defaults (terrain has no OpenPBR row,
// materialSurface.hlsli). The terrain program's surface node turns it into a closure (MaterialsHost/terrain_surface_node.hlsli); ray hits
// light it from the same closure (terrainSurfaceTree.hlsli, BrTerrainFillFragment).

#include "include/structs.hlsli"
#include "include/materialFlags.hlsli"
#include "include/utilities.hlsli"
#include "MaterialsShaders/include/materialSurface.hlsli"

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
    surface.glintDensity = 1.0e6f;
    surface.glintMicroRoughness = 0.02f;
    surface.glintFilterWidth = 1.0f;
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
    return MakeSlabMaterialBaseOpenPBRDefaults(surface.albedo, surface.metallic);
}

// The fragment of an opaque surface where nothing stored it, from its closure 0 (MakeSlabMaterialBaseOpenPBRDefaults) and its own values:
// what a terrain ray hit fills from its surface (BrTerrainFillFragment).
void FillFragmentInfoFromBase(inout FragmentInfo ret, in SlabMaterialBase base, in float3 normalWS, in float perceptualRoughness, in float3 emissive,
    in float ambientOcclusion, in float3 viewWS, in float2 pixelCoords, in uint screenSpaceAOMode, in bool isFrontFace, in uint materialFlags)
{
    ret.materialFlags = materialFlags;
    ret.perceptualRoughnessUnclamped = perceptualRoughness;
    // Clamp the roughness to a minimum value to avoid divisions by 0 during lighting
    ret.perceptualRoughness = clamp(perceptualRoughness, MIN_PERCEPTUAL_ROUGHNESS, 1.0);
    // Remaps the roughness to a perceptually linear roughness (roughness^2)
    ret.roughness = PerceptualRoughnessToRoughness(ret.perceptualRoughness);

    ret.normalWS = normalWS;
    if (!isFrontFace && ((materialFlags & MATERIAL_DOUBLE_SIDED) != 0u)) {
        ret.normalWS = -ret.normalWS;
    }

    ret.viewWS = viewWS;
    ret.NdotV = dot(ret.normalWS, ret.viewWS);
    ret.normalWS = normalize(ret.normalWS + max(0, -ret.NdotV + MIN_N_DOT_V) * ret.viewWS);
    ret.NdotV = max(MIN_N_DOT_V, ret.NdotV);

    ret.reflectedWS = reflect(-ret.viewWS, ret.normalWS);

    ret.diffuseColor = base.diffuseAlbedo;
    ret.F0 = base.f0;
    ret.baseDiffuseRoughness = base.diffuseRoughness;
    ret.coatF0 = base.coatF0;
    ret.coatDarkening = base.coatDarkening;
    ret.emissive = emissive;

    ret.alpha = 1.0;
    ApplyScreenSpaceAO(screenSpaceAOMode, uint2(pixelCoords), ambientOcclusion, ret.normalWS, ret.diffuseAmbientOcclusion, ret.bentNormalWS);
}

// The fragment of a terrain ray hit, from its base (FillFragmentInfoFromBase).
void BrTerrainFillFragment(inout FragmentInfo fragment, TerrainSurface surface, float3 viewWS, float2 pixelCoords, uint screenSpaceAOMode,
    bool isFrontFace, uint materialFlags)
{
    fragment.selectedMaterialMipLevel = surface.hostFeedback.selectedMaterialMipLevel;
    fragment.selectedMaterialMipMaxLevel = surface.hostFeedback.selectedMaterialMipMaxLevel;
    fragment.parallaxApplied = surface.parallaxApplied;
    fragment.geometricHeightDebug = surface.geometricHeightDebug;
    FillFragmentInfoFromBase(fragment, BrTerrainSlabBase(surface), surface.normalWS, surface.roughness, surface.emissive,
        surface.ambientOcclusion, viewWS, pixelCoords, screenSpaceAOMode, isFrontFace, materialFlags);
}

#endif // __BR_TERRAIN_MATERIAL_HLSLI__
