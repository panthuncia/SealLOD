#ifndef HOST_TERRAIN_RVT_BAKE_HLSLI
#define HOST_TERRAIN_RVT_BAKE_HLSLI

// BasicRenderer's host bake for the terrain module's RVT (terrain::Options::rvtBake; Plugins/Terrain README.md "Host bake"), set
// when the terrain renders in its graph form (BrTerrain.h BrTerrainMaterialForm::Land): each texel of a generated page is the
// graph form's surface slice (Plugins/Terrain/shaders/terrain_material.mtlx M_terrain_land), run in a Field context (the texel's
// world position on the terrain plane, its gradients one texel, the normal up, vertex colour 1), so the RVT holds what the
// direct evaluation would give. TerrainRvt.hlsl includes this file after the module's terrain.hlsli.
//
// The pipeline's defines are the program's (org::materials::RegisterContributorProgram: MATERIAL_PROGRAM_FILE, MATERIAL_PROGRAM) and its
// instance block inline (MATERIALS_PROGRAM_INLINE_ROWS, MATERIALS_PROGRAM_INLINE_BLOCK: the bake's row, its sample flags the
// geometric displacement's, so no layer marches parallax). The program host is terrain_rvt_bake_host.hlsli. The pass declares the
// slab fit tables (the fold's merges read them) and the record list terrain.layers (BrTerrain.cpp DeclareBrTerrainBake).
//
// The RVT stores albedo and metallic; the closure has the slab's diffuse albedo D and F0. The graph builds them from albedo A
// and metallic m with the dielectric's F0 d0 (D = A (1 - m), F0 = lerp(d0, A, m)), merged across layers, so m is recovered from
// their luminances (the quadratic below) and A from D (or from F0 where m is high). d0 is the layers' own, blended by paint weight
// from the samples the program took (g_brTerrainBakeDielectric), and goes to the page. The paint weight is the fold's at
// land_sharpness 0; at another sharpness d0 is the paint weights' while m still gives back the closure's F0. The height page and the
// height scale are the module's (TerrainSampleGeometricHeightGrad, TerrainSampleBlendedHeightScale), as the displacement reads
// them.

#define BR_TERRAIN_RVT_BAKE_HOST 1
#define MATERIALS_PROGRAM_HOST_FILE "TerrainHost/terrain_rvt_bake_host.hlsli"

#include "MaterialsShaders/include/slabTableLoads.hlsli"
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIAL_PROGRAM_FILE

bool TerrainHostBakeSurface(uint terrainSet, float3 positionWS, float3 dpdxWS, float3 dpdyWS, inout TerrainSurface surface)
{
    if (MATERIAL_PROGRAM::kClosureCount == 0u)
    {
        return false;
    }
    MaterialsHostSample s;
    s.positionWS = positionWS;
    s.dpdxWS = dpdxWS;
    s.dpdyWS = dpdyWS;
    const MaterialsInstanceRow row = (MaterialsInstanceRow)0;
    g_brTerrainBakeDielectric = 0.0f.xx;
    MATERIAL_PROGRAM::Surface o = MATERIAL_PROGRAM::EvaluateSurface(s, row);
    [unroll]
    for (uint m = 0; m < MATERIAL_PROGRAM::kMergeCount; ++m)
    {
        MaterialsFitPendingMerge(o.closures[MATERIAL_PROGRAM::kMergeTargets[m]], o.mergeSources[m], o.mergeWeights[m]);
    }
    MATERIAL_PROGRAM::RoughenSurface(o);
    const MaterialsClosure c = o.closures[0];
    const float3 luma = float3(0.2126f, 0.7152f, 0.0722f);
    const float dielectricF0 = TERRAIN_DEFAULT_DIELECTRIC_F0 +
        (g_brTerrainBakeDielectric.y > 1.0e-6f ? g_brTerrainBakeDielectric.x / g_brTerrainBakeDielectric.y : 0.0f);
    const float d0 = max(dielectricF0, 1.0e-3f); // the quadratic divides by it; one page step is 0.0008
    const float dl = dot(max(c.diffuseAlbedo, 0.0f.xxx), luma);
    const float fl = dot(max(c.f0, 0.0f.xxx), luma);
    // d0 m^2 + b m - (fl - d0) = 0 with b = dl + fl - 2 d0. Above d0 one root is in [0, 1]. At or below it (a layer darker
    // than d0) both m and 1 - A / d0 are roots, and both give the same D and F0: the smaller is taken.
    const float b = dl + fl - 2.0f * d0;
    const float root = sqrt(max(b * b + 4.0f * d0 * (fl - d0), 0.0f));
    const float metallic = saturate((-b + (fl > d0 ? root : -root)) / (2.0f * d0));
    const float3 albedo = metallic < 0.5f
        ? c.diffuseAlbedo / max(1.0f - metallic, 1.0e-4f)
        : (c.f0 - d0 * (1.0f - metallic)) / max(metallic, 1.0e-4f);
    surface.albedo = saturate(albedo);
    surface.metallic = metallic;
    surface.dielectricF0 = dielectricF0;
    surface.roughness = saturate(c.roughness);
    const float normalLengthSq = dot(c.normal, c.normal);
    surface.normalWS = normalLengthSq > 1.0e-8f ? c.normal * rsqrt(normalLengthSq) : float3(0.0f, 1.0f, 0.0f);
    surface.ambientOcclusion = saturate(o.occlusion);
    surface.opacity = 1.0f;
    surface.emissive = 0.0f.xxx;
    surface.rvtHeightScale = TerrainSampleBlendedHeightScale(terrainSet, positionWS);
    surface.geometricHeightDebug = TerrainSampleGeometricHeightGrad(terrainSet, positionWS, dpdxWS, dpdyWS);
    return true;
}

#endif // HOST_TERRAIN_RVT_BAKE_HLSLI
