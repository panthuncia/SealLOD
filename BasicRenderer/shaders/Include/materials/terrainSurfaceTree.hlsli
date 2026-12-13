#ifndef __BR_TERRAIN_SURFACE_TREE_HLSLI__
#define __BR_TERRAIN_SURFACE_TREE_HLSLI__

// The terrain's surface as a canonical tree (terrainMaterial.hlsli): one slab closure, the base layer with the OpenPBR defaults,
// with the dominant layer's glint, as the terrain surface node's closure (MaterialsHost/terrain_surface_node.hlsli). The path
// tracer and the reflections' terrain shade light it in registers until OP7.3.
//
// The includer sets MATERIALS_FORM_MAX_CLOSURES (1 holds this tree) and the closure table loaders.

#include "include/materials/terrainMaterial.hlsli"
#include "MaterialsShaders/include/surfaceRecord.hlsli" // MaterialsTree, MaterialsF90FromF0; its encoder only with the pool macros
#include "MaterialsShaders/include/slabGlint.hlsli"

// normalWS is the closure's shading normal (a ray hit passes it on the hit's side).
MaterialsTree BrTerrainSurfaceTree(TerrainSurface surface, float3 normalWS)
{
    const SlabMaterialBase base = BrTerrainSlabBase(surface);
    MaterialsClosure c = MaterialsDefaultClosure();
    c.diffuseAlbedo = base.diffuseAlbedo;
    c.f0 = base.f0;
    c.f90 = MaterialsF90FromF0(base.f0);
    c.roughness = saturate(surface.roughness);
    c.diffuseRoughness = base.diffuseRoughness;
    c.normal = normalize(normalWS);
    c.emission = surface.emissive;

    MaterialsTree t = MaterialsTreeEmpty();
    t.count = 1u;
    t.coverage = saturate(surface.opacity);
    t.occlusion = saturate(surface.ambientOcclusion);
    t.weight[0] = 1.0f;
    if (surface.glintEnabled != 0u)
    {
        // The glint (P5b.2) at the layer's UV footprint; full strength.
        c.flags |= MATERIALS_CLOSURE_GLINT;
        t.glintWords[0] = SlabEncodeGlint(SlabGlintPrepare(SlabUnpackGlintParameters(float4(surface.glintDensity, surface.glintMicroRoughness, surface.glintFilterWidth, 0.0f)), surface.glintUv,
            surface.glintDUVdx, surface.glintDUVdy));
    }
    t.closures[0] = c;
    return t;
}

#endif // __BR_TERRAIN_SURFACE_TREE_HLSLI__
