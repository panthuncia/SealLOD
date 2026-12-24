#ifndef HOST_MATERIALS_TERRAIN_OVERLAY_SOURCE_HLSLI
#define HOST_MATERIALS_TERRAIN_OVERLAY_SOURCE_HLSLI

// The terrain overlay source (Materials_Overhaul_Plan.md §7, OP7.4): a Field source BasicRenderer's terrain integration
// registers as "terrain" (BrTerrain.cpp). Its two functions (ORGMaterials/OverlaySources.h; OP7.6's R1: the weight first):
//   distance  the sample's depth below the terrain: the base surface's height (TerrainSampleSurfaceHeight) plus the terrain's
//             blend height (its layers' geometric height, TerrainSampleGeometricHeight*, times a.y), minus the sample's height;
//             the normal the base surface's (the view-depth policy's local plane)
//   surface   the terrain's surface at the sample's position projected onto the base surface, under the base surface's vertex
//             colour (TerrainSampleSurface; OP7.6b, R4: the terrain's tint where the band shows it), one Slab closure (the terrain
//             module's TerrainEvaluateSurface: the RVT's pages where resident, the direct layer evaluation where not; the dominant
//             layer's glint is dropped, the source's shape is one slab). The closure's normal is the terrain's (the RVT's normal
//             over the base surface's), so the composed pixel takes the terrain's normal where the terrain wins.
//
// The record's parameters: a.x the terrain set, a.y the terrain blend height's scale (0: the base surface alone). A sample
// outside the set's regions, or in a region with no base surface, is not composed.
//
// Why here and not in TerrainShaders/: the terrain module names no materials type (OD29).

#if defined(MATERIALS_HOST_RASTER_SAMPLE) || defined(MATERIALS_HOST_POINT_ONLY)

bool BrTerrainOverlayDistance(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out float distance, out float3 normal)
{
    distance = 0.0f;
    normal = float3(0.0f, 1.0f, 0.0f);
    return false;
}

bool BrTerrainOverlaySurface(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsTree t)
{
    t = MaterialsTreeEmpty();
    return false;
}

#else

#include "include/materials/terrainMaterial.hlsli"

bool BrTerrainOverlayDistance(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out float distance, out float3 normal)
{
    distance = 0.0f;
    normal = float3(0.0f, 1.0f, 0.0f);
    const uint terrainSet = uint(max(r.a.x, 0.0f));
    float surfaceHeight;
    float3 surfaceNormal;
    if (!TerrainSampleSurfaceHeight(terrainSet, q.positionWS, surfaceHeight, surfaceNormal))
    {
        return false;
    }
    float terrainBlendHeight = 0.0f;
    if (q.bound)
    {
        terrainBlendHeight = max(r.a.y, 0.0f); // the layers' height is in [0, 1]
    }
    else if (r.a.y != 0.0f)
    {
        const float3 position = float3(q.positionWS.x, surfaceHeight, q.positionWS.z);
        terrainBlendHeight = r.a.y * TerrainSampleGeometricHeightRvtOnlyOrDirectFallback(terrainSet, position, q.dpdxWS, q.dpdyWS);
    }
    distance = surfaceHeight + terrainBlendHeight - q.positionWS.y;
    normal = surfaceNormal;
    return true;
}

bool BrTerrainOverlaySurface(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsTree t)
{
    t = MaterialsTreeEmpty();
    const uint terrainSet = uint(max(r.a.x, 0.0f));
    float surfaceHeight;
    float3 surfaceNormal;
    float3 vertexColor;
    if (!TerrainSampleSurface(terrainSet, q.positionWS, surfaceHeight, surfaceNormal, vertexColor))
    {
        return false;
    }
    // The terrain at the sample's position projected onto it (world +Y), its gradients the sample's.
    const float3 position = float3(q.positionWS.x, surfaceHeight, q.positionWS.z);
    TerrainSurface surface = BrTerrainSurfaceEmpty();
    TerrainEvaluateSurface(0u, terrainSet, position, q.dpdxWS, q.dpdyWS, surfaceNormal, vertexColor, surface);
    const SlabMaterialBase base = BrTerrainSlabBase(surface);
    MaterialsClosure c = MaterialsDefaultClosure();
    c.kind = 0u;
    c.diffuseAlbedo = base.diffuseAlbedo;
    c.f0 = base.f0;
    c.f90 = saturate(base.f0 * 50.0f); // MaterialsF90FromF0
    c.roughness = saturate(surface.roughness);
    c.diffuseRoughness = base.diffuseRoughness;
    const float normalLengthSq = dot(surface.normalWS, surface.normalWS);
    c.normal = normalLengthSq > 1.0e-8f ? surface.normalWS * rsqrt(normalLengthSq) : surfaceNormal;
    c.emission = surface.emissive;
    t = MaterialsTreeFromClosure(c);
    return true;
}

#endif

#endif // HOST_MATERIALS_TERRAIN_OVERLAY_SOURCE_HLSLI
