#ifndef SLAB_VARIANT_GLINT_HLSLI
#define SLAB_VARIANT_GLINT_HLSLI

// The Glint distribution variant (SLAB_VARIANT_KIND_GLINT): Kemppinen et al. 2025's glinty NDF over a closure's GGX
// (slabGlint.hlsli). CPU twin: SlabCore SlabKinds.cpp GlintVariantModel. Included by slabKinds.hlsli.
//
// Payload: p0 = (cell.x, cell.y, fraction.x, fraction.y), p1 = (sigma.xx, sigma.xy, sigma.yy, microRoughness),
// p2 = (level, blend, 0, 0): the context as SlabGlint storage holds it.

#include "MaterialsShaders/include/slabGlint.hlsli"

SlabSurfaceVariant SlabMakeGlintVariant(SlabGlintContext g, uint closure)
{
    SlabSurfaceVariant d;
    d.kind = SLAB_VARIANT_KIND_GLINT;
    d.p0 = float4((float2)g.cell, g.fraction);
    d.p1 = float4(g.sigma, g.microRoughness);
    d.p2 = float4((float)g.level, g.blend, 0.0f, 0.0f);
    d.closure = closure;
    return d;
}

SlabGlintContext SlabGlintVariantContext(SlabSurfaceVariant d)
{
    SlabGlintContext g;
    g.cell = (uint2)d.p0.xy;
    g.fraction = d.p0.zw;
    g.sigma = d.p1.xyz;
    g.microRoughness = d.p1.w;
    g.level = (uint)d.p2.x;
    g.blend = d.p2.y;
    return g;
}

struct SlabVariantGlint : ISlabDistributionVariant
{
    float Modulation(SlabSurfaceVariant d, float alpha, float3 h)
    {
        return SlabGlintModulation(SlabGlintVariantContext(d), alpha, h);
    }
};

#endif // SLAB_VARIANT_GLINT_HLSLI
