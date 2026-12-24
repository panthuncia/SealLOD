#ifndef HOST_MATERIALS_TERRAIN_OVERLAY_SOURCE_HLSLI
#define HOST_MATERIALS_TERRAIN_OVERLAY_SOURCE_HLSLI

// The terrain overlay source (Materials_Overhaul_Plan.md §7, OP7.4): a Field source BasicRenderer's terrain integration
// registers as "terrain" (BrTerrain.cpp). Its two functions (ORGMaterials/OverlaySources.h; OP7.6's R1: the weight first):
//   weight    a ramp with an edge (overlayWeights.hlsli) over the sample's depth below the terrain: the base surface's height
//             (TerrainSampleSurfaceHeight) plus the terrain's blend height (its layers' geometric height,
//             TerrainSampleGeometricHeight*, scaled), minus the sample's height; the normal the base surface's
//   surface   the terrain's surface at the sample's position projected onto the base surface, under the base surface's vertex
//             colour (TerrainSampleSurface; OP7.6b, R4: the terrain's tint where the band shows it), one Slab closure (the terrain
//             module's TerrainEvaluateSurface: the RVT's pages where resident, the direct layer evaluation where not; the dominant
//             layer's glint is dropped, the source's shape is one slab). The closure's normal is the terrain's (the RVT's normal
//             over the base surface's), so the composed pixel takes the terrain's normal where the terrain wins.
//
// The record's mode is a ramp's (OverlaySources.h OverlayRamp). Its parameters, 0 leaving each of the edge's features out:
//   [0]  the ramp's weight, offset and band
//   [1]  the terrain set; the terrain blend height's scale (0: the base surface alone); unfold (> 0: above the ground a face reads the terrain
//        folded up along it, so the ground does not stretch down a steep one); relief (with kOverlayFlagRelief)
//   [2]  noise, its wavelength, flatten (MaterialsOverlayEdge)
// Community Shaders' look over a band of 12 units is kOverlayRampSmooth, [0] (1, -12, 12), [1] (set, 0, 1, 1), [2] (1, 0, 0.75).
// A sample outside the set's regions, or in a region with no base surface, is not composed.
//
// Why here and not in TerrainShaders/: the terrain module names no materials type (OD29).

#if defined(MATERIALS_HOST_RASTER_SAMPLE) || defined(MATERIALS_HOST_POINT_ONLY)

bool BrTerrainOverlayWeight(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsOverlayBlend b)
{
    b = (MaterialsOverlayBlend)0;
    return false;
}

bool BrTerrainOverlaySurface(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsTree t)
{
    t = MaterialsTreeEmpty();
    return false;
}

#else

#include "include/materials/terrainMaterial.hlsli"
#include "MaterialsShaders/include/overlayWeights.hlsli"

// Where the sample reads the terrain, and its gradients there: straight below it, or along the unfolded face.
void BrTerrainOverlayPlace(MaterialsOverlayQuery q, MaterialsOverlayRecord r, float surfaceHeight, out float3 position, out float3 dpdx, out float3 dpdy)
{
    position = float3(q.positionWS.x, surfaceHeight, q.positionWS.z);
    dpdx = q.dpdxWS;
    dpdy = q.dpdyWS;
    const float above = q.positionWS.y - surfaceHeight;
    const float band = r.parameters[0].z;
    if (r.parameters[1].z > 0.0f && above > 0.0f)
    {
        const float2 fold = MaterialsOverlayUnfold(q.normalWS);
        position.xz += fold * min(above, band);
        if (above < band)
        {
            dpdx.xz += fold * dpdx.y;
            dpdy.xz += fold * dpdy.y;
        }
    }
}

bool BrTerrainOverlayWeight(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsOverlayBlend b)
{
    b = (MaterialsOverlayBlend)0;
    const uint terrainSet = uint(max(r.parameters[1].x, 0.0f));
    float surfaceHeight;
    float3 surfaceNormal;
    if (!TerrainSampleSurfaceHeight(terrainSet, q.positionWS, surfaceHeight, surfaceNormal))
    {
        return false;
    }
    const float heightScale = r.parameters[1].y;
    float terrainBlendHeight = 0.0f;
    if (q.bound)
    {
        terrainBlendHeight = max(heightScale, 0.0f); // the layers' height is in [0, 1]
    }
    else if (heightScale != 0.0f)
    {
        float3 position, dpdx, dpdy;
        BrTerrainOverlayPlace(q, r, surfaceHeight, position, dpdx, dpdy);
        terrainBlendHeight = heightScale * TerrainSampleGeometricHeightRvtOnlyOrDirectFallback(terrainSet, position, dpdx, dpdy);
    }
    MaterialsOverlayEdge edge;
    edge.noise = r.parameters[2].x;
    edge.wavelength = r.parameters[2].y;
    edge.flatten = r.parameters[2].z;
    edge.relief = r.parameters[1].w;
    b = MaterialsOverlayEdgeBlend(q, r.mode, r.parameters[0].xyz, edge, surfaceHeight + terrainBlendHeight - q.positionWS.y, surfaceNormal);
    return true;
}

bool BrTerrainOverlaySurface(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsTree t)
{
    t = MaterialsTreeEmpty();
    const uint terrainSet = uint(max(r.parameters[1].x, 0.0f));
    float surfaceHeight;
    float3 surfaceNormal;
    float3 vertexColor;
    if (!TerrainSampleSurface(terrainSet, q.positionWS, surfaceHeight, surfaceNormal, vertexColor))
    {
        return false;
    }
    float3 position, dpdx, dpdy;
    BrTerrainOverlayPlace(q, r, surfaceHeight, position, dpdx, dpdy);
    TerrainSurface surface = BrTerrainSurfaceEmpty();
    TerrainEvaluateSurface(0u, terrainSet, position, dpdx, dpdy, surfaceNormal, vertexColor, surface);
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
