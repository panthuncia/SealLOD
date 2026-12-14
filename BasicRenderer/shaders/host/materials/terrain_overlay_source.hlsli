#ifndef HOST_MATERIALS_TERRAIN_OVERLAY_SOURCE_HLSLI
#define HOST_MATERIALS_TERRAIN_OVERLAY_SOURCE_HLSLI

// The terrain overlay source (Materials_Overhaul_Plan.md §7, OP7.4): a Field source BasicRenderer's terrain integration
// registers as "terrain" (BrTerrainOverlaySource.cpp). At the sample's world position it gives the terrain's surface below or
// above it, one Slab closure (the terrain module's terrain.sample, TerrainEvaluateSurface: the RVT's pages where resident, the
// direct layer evaluation where not; the dominant layer's glint is dropped, the source's shape is one slab), and the sample's
// depth below the terrain: the base surface's height (TerrainSampleSurfaceHeight) plus the terrain's blend height (its layers'
// geometric height, TerrainSampleGeometricHeight*, times a.y). The closure's normal is the terrain's (the RVT's normal over the
// base surface's), so the composed pixel takes the terrain's normal where the terrain wins.
//
// The record's parameters: a.x the terrain set, a.y the terrain blend height's scale (0: the base surface alone). A sample
// outside the set's regions, or in a region with no base surface, is not composed.
//
// Why here and not in TerrainShaders/: the terrain module names no materials type (OD29, Materials_Cutover.md W26).

#if defined(MATERIALS_HOST_RASTER_SAMPLE) || defined(MATERIALS_HOST_POINT_ONLY)

bool BrTerrainOverlaySource(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsOverlaySample o)
{
    o = MaterialsOverlaySampleNone();
    return false;
}

#else

#include "include/materials/terrainMaterial.hlsli"

bool BrTerrainOverlaySource(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsOverlaySample o)
{
    o = MaterialsOverlaySampleNone();
    const uint terrainSet = uint(max(r.a.x, 0.0f));
    float surfaceHeight;
    float3 surfaceNormal;
    if (!TerrainSampleSurfaceHeight(terrainSet, q.positionWS, surfaceHeight, surfaceNormal))
    {
        return false;
    }
    // The terrain at the sample's position projected onto it (world +Y), its gradients the sample's.
    const float3 position = float3(q.positionWS.x, surfaceHeight, q.positionWS.z);
    float terrainBlendHeight = 0.0f;
    if (r.a.y != 0.0f)
    {
        terrainBlendHeight = r.a.y * TerrainSampleGeometricHeightRvtOnlyOrDirectFallback(terrainSet, position, q.dpdxWS, q.dpdyWS);
    }
    TerrainSurface surface = BrTerrainSurfaceEmpty();
    TerrainEvaluateSurface(0u, terrainSet, position, q.dpdxWS, q.dpdyWS, surfaceNormal, 1.0f.xxx, surface);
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
    o.source = MaterialsOverlayFormFromClosure(c);
    o.distance = surfaceHeight + terrainBlendHeight - q.positionWS.y;
    return true;
}

#endif

#endif // HOST_MATERIALS_TERRAIN_OVERLAY_SOURCE_HLSLI
