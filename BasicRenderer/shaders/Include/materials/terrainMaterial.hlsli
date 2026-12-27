#ifndef __BR_TERRAIN_MATERIAL_HLSLI__
#define __BR_TERRAIN_MATERIAL_HLSLI__

// BasicRenderer's terrain material: the terrain module's terrain.sample (Plugins/Terrain, TerrainShaders/include/terrain.hlsli)
// for the terrain program's nodes (TerrainHost/terrain_material_nodes.hlsli). Terrain keeps its own surface, TerrainSurface:
// material parameters and its RVT lookup's debug state (Materials_Cutover.md C5). Its closure is the slab's base layer with the
// OpenPBR defaults (terrain has no OpenPBR row, materialSurface.hlsli), which the surface node builds.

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

// A surface before evaluation: no RVT lookup, no selected mip, no glint.
TerrainSurface BrTerrainSurfaceEmpty()
{
    TerrainSurface surface = (TerrainSurface)0;
    surface.hostFeedback.selectedMaterialMipLevel = MATERIAL_DEBUG_INVALID_MIP_LEVEL;
    surface.hostFeedback.selectedMaterialMipMaxLevel = 0u;
    surface.dielectricF0 = TERRAIN_DEFAULT_DIELECTRIC_F0;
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

// The terrain's closure 0: the slab's base layer from its albedo and metalness with the OpenPBR defaults, whose dielectric F0 (IOR
// 1.5) is TERRAIN_DEFAULT_DIELECTRIC_F0, moved to the surface's.
SlabMaterialBase BrTerrainSlabBase(TerrainSurface surface)
{
    SlabMaterialBase base = MakeSlabMaterialBaseOpenPBRDefaults(surface.albedo, surface.metallic);
    base.f0 = saturate(base.f0 + (surface.dielectricF0 - TERRAIN_DEFAULT_DIELECTRIC_F0) * (1.0f - saturate(surface.metallic)));
    return base;
}

#endif // __BR_TERRAIN_MATERIAL_HLSLI__
