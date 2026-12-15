#ifndef MATERIALS_SURFACE_COMPOSE_HLSLI
#define MATERIALS_SURFACE_COMPOSE_HLSLI

// Run-time composition on the GPU (Materials_Overhaul_Plan.md §7.1; Materials_Normal_Form.md N10, N11; Materials_Surface_Gpu.md
// §5): MixOver and LayerOver of a program's form with an overlay source's, as SlabFit.cpp ComposeOverlay lays the result out,
// so the compiler's overlay plan (PlanOverlayFit) names the same node ids:
//   - MixOver(program, source, w): a new root (Mix, 1); the program's closures first (scaled 1 - w), then the source's (w);
//     splits: the root, the program's, the source's.
//   - LayerOver(program, source, c, d): a new root (Layer, 1); the source's closures first (the top, scaled c, crossed over d
//     where they had no crossing), then the program's; splits: the root, the source's, the program's.
// Both inputs must be fresh forms (closures 0..C-1, splits C..C+S-1, nothing retired). The endpoints are branches, as N10 and
// N11 have them: MaterialsComposeEndpoint says which side a weight leaves whole, and the kernel then fits that side with its
// own plan instead of the overlay plan.

#include "MaterialsShaders/include/surfaceForm.hlsli"

#define MATERIALS_OVERLAY_MIX_OVER 0u
#define MATERIALS_OVERLAY_LAYER_OVER 1u

#define MATERIALS_COMPOSE_BOTH 0u    // compose and fit with the overlay plan
#define MATERIALS_COMPOSE_PROGRAM 1u // w <= 0 (either operator): the program alone
#define MATERIALS_COMPOSE_SOURCE 2u  // MixOver at w >= 1: the source alone

uint MaterialsComposeEndpoint(uint op, float weight, MaterialsForm program, MaterialsForm source)
{
    if (!(weight > 0.0f) || source.root < 0)
    {
        return MATERIALS_COMPOSE_PROGRAM;
    }
    if (op == MATERIALS_OVERLAY_MIX_OVER && (weight >= 1.0f || program.root < 0))
    {
        return MATERIALS_COMPOSE_SOURCE;
    }
    return MATERIALS_COMPOSE_BOTH;
}

// Copies `part` into `result`: its closures at closureBase, its splits at splitBase (node ids), its root under `result`'s root on
// `side`; weights scaled, crossings set where negative and crossing >= 0.
void MaterialsComposeAppend(inout MaterialsForm result, MaterialsForm part, uint closureBase, uint splitBase, uint side, float scale, float crossing)
{
    const uint pc = part.closureCount;
    [loop]
    for (uint n = 0; n < part.nodeCount; ++n)
    {
        const uint to = n < pc ? closureBase + n : splitBase + (n - pc);
        if (to >= (uint)MATERIALS_FORM_MAX_NODES)
        {
            continue;
        }
        if (n < pc && closureBase + n < (uint)MATERIALS_FORM_MAX_CLOSURES)
        {
            MaterialsClosure c = part.closures[n];
            if (c.crossing < 0.0f && crossing >= 0.0f)
            {
                c.crossing = crossing;
            }
            result.closures[to] = c;
            result.extensionWords[to] = part.extensionWords[n];
            result.extensionStrength[to] = part.extensionStrength[n];
        }
        result.kind[to] = part.kind[n];
        result.alive[to] = part.alive[n];
        result.weight[to] = part.weight[n] * scale;
        result.side[to] = part.side[n];
        const int p = part.parent[n];
        result.parent[to] = p < 0 ? MATERIALS_FORM_NONE : (int)(p < (int)pc ? closureBase + (uint)p : splitBase + ((uint)p - pc));
        const int c0 = part.child0[n];
        const int c1 = part.child1[n];
        result.child0[to] = c0 < 0 ? MATERIALS_FORM_NONE : (int)(c0 < (int)pc ? closureBase + (uint)c0 : splitBase + ((uint)c0 - pc));
        result.child1[to] = c1 < 0 ? MATERIALS_FORM_NONE : (int)(c1 < (int)pc ? closureBase + (uint)c1 : splitBase + ((uint)c1 - pc));
    }
    if (part.root >= 0)
    {
        const int r = part.root < (int)pc ? (int)(closureBase + (uint)part.root) : (int)(splitBase + ((uint)part.root - pc));
        MaterialsFormLink(result, result.root, side, r);
    }
}

// SlabFit.cpp ComposeOverlay: the composed form at any weight (the overlay plan's node ids), no branches.
MaterialsForm MaterialsComposeOverlay(MaterialsForm program, MaterialsForm source, uint op, float weight, float thickness)
{
    MaterialsForm result = MaterialsFormEmpty();
    const uint pc = program.closureCount;
    const uint sc = source.closureCount;
    const uint ps = program.nodeCount - pc;
    const uint ss = source.nodeCount - sc;
    const uint c = pc + sc;
    result.closureCount = c;
    result.nodeCount = c + 1u + ps + ss;
    result.root = (int)c;
    result.kind[c] = (int)(op == MATERIALS_OVERLAY_MIX_OVER ? MATERIALS_SPLIT_MIX : MATERIALS_SPLIT_LAYER);
    result.weight[c] = 1.0f;
    result.alive[c] = true;
    result.overlay = true;
    const float w = saturate(weight);
    // Transmission (C, U) by slabCompose.hlsli's rules: Mix lerps both; a Layer of top t (the source, weighted w) over bottom b
    // has C = Ct + Cb (1 - Ct) and U = Ut (1 - Cb) + Ub (1 - Ct) + Ut Ub.
    if (op == MATERIALS_OVERLAY_MIX_OVER)
    {
        result.coverage = lerp(program.coverage, source.coverage, w);
        result.occupied = lerp(program.occupied, source.occupied, w);
    }
    else
    {
        const float ct = source.coverage * w;
        const float3 ut = source.occupied * w;
        const float cb = program.coverage;
        const float3 ub = program.occupied;
        result.coverage = ct + cb * (1.0f - ct);
        result.occupied = ut * (1.0f - cb) + ub * (1.0f - ct) + ut * ub;
    }
    if (op == MATERIALS_OVERLAY_MIX_OVER)
    {
        result.occlusion = program.occlusion * (1.0f - w) + source.occlusion * w;
        MaterialsComposeAppend(result, program, 0u, c + 1u, 0u, 1.0f - w, -1.0f);
        MaterialsComposeAppend(result, source, pc, c + 1u + ps, 1u, w, -1.0f);
    }
    else
    {
        result.occlusion = program.occlusion;
        MaterialsComposeAppend(result, source, 0u, c + 1u, 0u, w, max(thickness, 0.0f));
        MaterialsComposeAppend(result, program, sc, c + 1u + ss, 1u, 1.0f, -1.0f);
    }
    return result;
}

#endif // MATERIALS_SURFACE_COMPOSE_HLSLI
