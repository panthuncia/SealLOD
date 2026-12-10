#ifndef MATERIALS_MATERIAL_SURFACE_TREE_HLSLI
#define MATERIALS_MATERIAL_SURFACE_TREE_HLSLI

// The transitional surface's canonical tree, from a material's OpenPBR inputs (materialSurfaceWrite.hlsli). The writer encodes
// it for storage; the path tracer lights and samples it in registers (OP5 stage 8, Materials_Cutover.md). Goes with the
// transitional writer at OP5 stage 14.
//
// The includer sets MATERIALS_FORM_MAX_CLOSURES (3 holds every tree this builds) and the closure table loaders.

#include "MaterialsShaders/include/materialSurface.hlsli"
#include "MaterialsShaders/include/surfaceRecord.hlsli" // MaterialsF90FromF0; its encoder and decoder only with the pool macros

// The transitional surface of a complex pixel as its canonical tree, built directly (no form, nothing indexed at run time).
// Preorder: the fuzz (if any), the coat (if any), the base last.
MaterialsTree MaterialSurfaceTree(MaterialInputs material, SlabMaterialBase base, SlabMaterialInfo slabRow, bool hasCoat, bool hasFuzz, bool hasGlint)
{
    MaterialsTree t = MaterialsTreeEmpty();
    const uint n = 1u + (hasCoat ? 1u : 0u) + (hasFuzz ? 1u : 0u);
    t.count = n;
    t.coverage = saturate(material.opacity);
    t.occlusion = saturate(material.ambientOcclusion);

    // The base: as forward and ray hits build it (MakeSlabMaterialBase); a registered kind (P5b.5) takes its record from the
    // slab row.
    MaterialsClosure c = MaterialsDefaultClosure();
    c.kind = slabRow.extensionKind;
    c.diffuseAlbedo = base.diffuseAlbedo;
    c.f0 = base.f0;
    c.f90 = MaterialsF90FromF0(base.f0);
    c.roughness = saturate(material.roughness);
    c.diffuseRoughness = base.diffuseRoughness;
    c.normal = normalize(material.normalWS);
    c.emission = material.emissive;
    c.record = asfloat(uint4(slabRow.extensionRecord[0], slabRow.extensionRecord[1], slabRow.extensionRecord[2], slabRow.extensionRecord[3]));
    uint4 glintWords = 0u.xxxx;
    if (hasGlint)
    {
        // The glint (P5b.2) at the pixel's UV footprint, the visibility buffer's gradients; full strength.
        c.flags |= MATERIALS_CLOSURE_GLINT;
        glintWords = SlabEncodeGlint(SlabGlintPrepare(SlabUnpackGlintParameters(material.glintParameters), material.glintUv,
            material.glintDUVdx, material.glintDUVdy));
    }

    // The coat: a medium slab, T(1) = sqrt(coat_color) for one passage (OpenPBR's coat_color is the round trip;
    // MaterialDescriptionLowering), F0 from coat_ior, its own roughness and normal, present with coverage coat_weight.
    MaterialsClosure coat = MaterialsDefaultClosure();
    coat.flags = MATERIALS_CLOSURE_MEDIUM;
    coat.diffuseAlbedo = 0.0f.xxx;
    coat.mediumTransmittance = sqrt(saturate(material.coatColor));
    coat.mediumDistance = 1.0f;
    coat.crossing = 1.0f;
    coat.f0 = base.coatF0.xxx;
    coat.f90 = MaterialsF90FromF0(coat.f0);
    coat.roughness = saturate(material.coatRoughness);
    coat.normal = normalize(material.coatNormalWS);

    // The fuzz layer (P5b.1), present with weight fuzz_weight, on the top interface beneath it.
    MaterialsClosure fuzz = MaterialsDefaultClosure();
    fuzz.kind = 1u;
    fuzz.diffuseAlbedo = saturate(material.fuzzColor);
    fuzz.roughness = saturate(material.fuzzRoughness);
    fuzz.normal = hasCoat ? coat.normal : c.normal;
    fuzz.crossing = 1.0f;
    fuzz.emission = 0.0f.xxx;

    // Closures, weights and the Layers: Layer(fuzz, Layer(coat, base)), absent tops left out. Every split's weight is 1.
    const float coatWeight = saturate(material.coatWeight);
    const float fuzzWeight = saturate(material.fuzzWeight);
    if (n == 1u)
    {
        t.closures[0] = c;
        t.glintWords[0] = glintWords;
        t.weight[0] = 1.0f;
    }
    else if (n == 2u)
    {
        if (hasFuzz)
        {
            t.closures[0] = fuzz;
        }
        else
        {
            t.closures[0] = coat;
        }
        t.closures[1] = c;
        t.glintWords[1] = glintWords;
        t.weight[0] = hasFuzz ? fuzzWeight : coatWeight;
        t.weight[1] = 1.0f;
        t.weight[MaterialsTreeSlot(0u, 1u)] = 1.0f;
        MaterialsTreeSetSplit(t, 0u, 1u, 0u, true);
    }
#if MATERIALS_TREE_CLOSURES > 2
    else
    {
        t.closures[0] = fuzz;
        t.closures[1] = coat;
        t.closures[2] = c;
        t.glintWords[2] = glintWords;
        t.weight[0] = fuzzWeight;
        t.weight[1] = coatWeight;
        t.weight[2] = 1.0f;
        t.weight[MaterialsTreeSlot(0u, 2u)] = 1.0f;
        t.weight[MaterialsTreeSlot(1u, 2u)] = 1.0f;
        MaterialsTreeSetSplit(t, 0u, 2u, 0u, true);
        MaterialsTreeSetSplit(t, 1u, 2u, 1u, true);
    }
#endif
    return t;
}

#endif // MATERIALS_MATERIAL_SURFACE_TREE_HLSLI
