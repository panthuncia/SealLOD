#ifndef SLAB_EXTENSION_GLINT_HLSLI
#define SLAB_EXTENSION_GLINT_HLSLI

// The Glint extension (SLAB_EXTENSION_KIND_GLINT, a Distribution extension): Kemppinen et al. 2025's glinty NDF over a
// closure's GGX (slabGlint.hlsli). CPU twin: SlabCore SlabKinds.cpp GlintExtensionModel. Included by slabKinds.hlsli.
//
// Payload: p0 = (cell.x, cell.y, fraction.x, fraction.y), p1 = (sigma.xx, sigma.xy, sigma.yy, microRoughness),
// p2 = (level, blend, 0, 0): the context as SlabGlint storage holds it (one 16-byte unit, SlabEncodeGlint).

#include "MaterialsShaders/include/slabGlint.hlsli"

SlabSurfaceExtension SlabMakeGlintExtension(SlabGlintContext g, uint closure)
{
    SlabSurfaceExtension e;
    e.kind = SLAB_EXTENSION_KIND_GLINT;
    e.p0 = float4((float2)g.cell, g.fraction);
    e.p1 = float4(g.sigma, g.microRoughness);
    e.p2 = float4((float)g.level, g.blend, 0.0f, 0.0f);
    e.closure = closure;
    e.strength = 1.0f;
    return e;
}

SlabGlintContext SlabGlintExtensionContext(SlabSurfaceExtension e)
{
    SlabGlintContext g;
    g.cell = (uint2)e.p0.xy;
    g.fraction = e.p0.zw;
    g.sigma = e.p1.xyz;
    g.microRoughness = e.p1.w;
    g.level = (uint)e.p2.x;
    g.blend = e.p2.y;
    return g;
}

struct SlabExtensionGlint : ISlabDistributionExtension
{
    float Modulation(SlabSurfaceExtension e, float alpha, float3 h, SlabFrame frame)
    {
        return SlabGlintModulation(SlabGlintExtensionContext(e), alpha, h);
    }

    // SlabDecodeGlint reads word 1's low bits only, so the strength in its bits 26-31 needs no clearing.
    SlabSurfaceExtension PayloadOf(uint4 words0, uint4 words1)
    {
        return SlabMakeGlintExtension(SlabDecodeGlint(words0), 0u);
    }
};

#endif // SLAB_EXTENSION_GLINT_HLSLI
