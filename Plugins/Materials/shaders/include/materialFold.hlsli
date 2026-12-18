#ifndef MATERIALS_MATERIAL_FOLD_HLSLI
#define MATERIALS_MATERIAL_FOLD_HLSLI

// Folds (OP9.3; SlabCore MaterialGraph.h "Folds", docs/material/Materials_Codegen.md "Folds"). A generated program includes this
// file when it has a parameter fold: the fold's [loop] merges each element's closure into an accumulator as a parameter-mode
// mix of weight m = c_i / C_i would (C_i the elements' coefficients so far), then the default last at its fill, so the loop is
// the chain of pairwise merges the reference makes (MaterialReference.cpp MergeFold) and the unrolled expansion writes out
// (MaterialFold.h). The merge needs the fit tables (SLAB_TABLE_*) where the surface slice runs.
//
// The merge is done in the loop, at the accumulator's crossing (-1: the closure's own medium distance), not deferred to the
// kernel as a parameter mix's pending merge is: a parameter fold in a Layer's top merges its media at that crossing
// (Materials_Layered_Study.md §7, LS4).

#include "MaterialsShaders/include/surfaceFit.hlsli"

// The generated Merge (MaterialHlsl.cpp, a Closure under a parameter mix) and the kernel's pending merge, in one step.
void MaterialsFoldMerge(inout MaterialsClosure acc, MaterialsClosure e, float m)
{
    if (!(m > 0.0f))
    {
        return;
    }
    const float3 normal = MaterialsBlendNormal(acc.normal, e.normal, m);
    const float4 glint = lerp(acc.glint, e.glint, m);
    const float2 glintUv = lerp(acc.glintUv, e.glintUv, m);
    const float4 glintGrad = lerp(acc.glintGrad, e.glintGrad, m);
    const uint coordinate = (acc.flags | e.flags) & MATERIALS_CLOSURE_GLINT_COORD;
#if MATERIALS_REGISTERED_EXTENSIONS
    float4 extensionParameters[2 * MATERIALS_EXTENSION_PARAMETER_VECTORS];
    [unroll] for (uint j = 0; j < 2u * MATERIALS_EXTENSION_PARAMETER_VECTORS; ++j)
    {
        extensionParameters[j] = lerp(acc.extensionParameters[j], e.extensionParameters[j], m);
    }
#endif
    if (acc.kind == 0u || acc.kind == 1u)
    {
        MaterialsFitPendingMerge(acc, e, m);
    }
    else
    {
        acc.diffuseAlbedo = acc.diffuseAlbedo * (1.0f - m) + e.diffuseAlbedo * m;
        acc.f0 = acc.f0 * (1.0f - m) + e.f0 * m;
        acc.f90 = acc.f90 * (1.0f - m) + e.f90 * m;
        acc.roughness = acc.roughness * (1.0f - m) + e.roughness * m;
        acc.diffuseRoughness = acc.diffuseRoughness * (1.0f - m) + e.diffuseRoughness * m;
        acc.emission = acc.emission * (1.0f - m) + e.emission * m;
        acc.record = acc.record * (1.0f - m) + e.record * m;
#if SLAB_REGISTERED_RECORD_WORDS > 4
        acc.record1 = acc.record1 * (1.0f - m) + e.record1 * m;
#endif
    }
    acc.normal = normal;
    acc.glint = glint;
    acc.glintUv = glintUv;
    acc.glintGrad = glintGrad;
    acc.flags = (acc.flags & ~MATERIALS_CLOSURE_GLINT_COORD) | coordinate;
#if MATERIALS_REGISTERED_EXTENSIONS
    [unroll] for (uint k = 0; k < 2u * MATERIALS_EXTENSION_PARAMETER_VECTORS; ++k)
    {
        acc.extensionParameters[k] = extensionParameters[k];
    }
#endif
}

#endif // MATERIALS_MATERIAL_FOLD_HLSLI
