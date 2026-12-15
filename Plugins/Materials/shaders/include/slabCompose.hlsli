#ifndef SLAB_COMPOSE_HLSLI
#define SLAB_COMPOSE_HLSLI

// Slab composition on the GPU (docs/material/Slab_Implementation_Plan.md P2.3): the GPU twin of SlabCore's ComposeSurface and
// SurfaceReference (SlabCore/SlabCompose.h, which states the model and the choices it makes). SlabComposeGpuTests checks it
// against the f64 reference.
//
// The surface arrives compiled: a tree (the compiler expands a DAG into contextual instances and rewrites correlated masks,
// plan P2.4/P2.5) of at most SLAB_MAX_NODES nodes in topological order (children before parents), weights and thicknesses
// already evaluated at the shading point. Composition is then three loops instead of recursion:
//   1. root to leaves: the thickness each node's media are crossed over (a Layer's thickness for its top subtree);
//   2. leaves to root: coverage C, occupied transmission U and the area-summed interface of every node;
//   3. root to leaves: each node's area weight and the Layer nodes covering it; each slab becomes a closure.
// Lighting evaluates each closure under its covers' per-light transfer (1 - C) + C tau(L) tau(V) g, g the cover's
// interreflection per lobe (SlabComposedResolveCovers; only the evaluation twins below need it, storage does not).
// The loops run a fixed SLAB_MAX_NODES trips, unrolled, and stop past the root. Data-dependent [loop] forms of the same
// loops never finished on WARP (SlabComposeGpuTests hung in its dispatch), though their DXIL terminates.
//
// Needs slabTables.hlsli's loaders defined by the includer.

#include "MaterialsShaders/include/slabTables.hlsli"

#ifndef SLAB_MAX_NODES
#define SLAB_MAX_NODES 8
#endif
#ifndef SLAB_MAX_SLABS
#define SLAB_MAX_SLABS 4
#endif
#ifndef SLAB_MAX_COVERS
#define SLAB_MAX_COVERS 2
#endif

#define SLAB_NODE_SLAB 0u
#define SLAB_NODE_MIX 1u
#define SLAB_NODE_WEIGHT 2u
#define SLAB_NODE_LAYER 3u

struct SlabNode
{
    uint kind;
    uint a;          // Mix: a; Weight: the weighted child; Layer: the top
    uint b;          // Mix: b; Layer: the bottom
    uint slab;       // Slab: its index
    float weight;    // Mix and Weight, evaluated
    float thickness; // Layer, meters
};

// One slab's inputs, evaluated (SlabCore SlabParameters).
struct SlabInputs
{
    float3 diffuseAlbedo;
    float3 f0;
    float3 f90;
    float roughness;
    float diffuseRoughness;
    float3 emission;
    uint hasMedium;
    float3 mediumTransmittance;
    float mediumDistance;
};

struct SlabCover
{
    float coverage;
    float3 transmittance; // T(1), given the top is present
    float3 f0;            // the top's area-averaged interface
    float3 f90;
    float roughness;
    float weight;         // the Layer's area weight
    float3 diffuseScale;  // the interreflection g, from SlabComposedResolveCovers
    float3 specularScale;
    float3 emissionScale;
};

struct SlabComposedClosure
{
    uint slab;
    float weight;
    uint coverCount;
    uint covers[SLAB_MAX_COVERS]; // Layer node indices, outermost first
};

struct SlabComposed
{
    uint closureCount;
    SlabComposedClosure closures[SLAB_MAX_SLABS];
    SlabCover covers[SLAB_MAX_NODES]; // by Layer node index
    float coverage;
    float3 occupied;
};

float3 SlabMediumTransmittance(SlabInputs s, float thickness)
{
    if (s.hasMedium == 0u)
    {
        return 0.0f.xxx;
    }
    if (thickness <= 0.0f)
    {
        return 1.0f.xxx;
    }
    return pow(saturate(s.mediumTransmittance), thickness / max(s.mediumDistance, 1.0e-12f));
}

SlabComposed SlabCompose(SlabNode nodes[SLAB_MAX_NODES], uint root, SlabInputs slabs[SLAB_MAX_SLABS])
{
    float thicknessContext[SLAB_MAX_NODES];
    float coverage[SLAB_MAX_NODES];
    float3 occupied[SLAB_MAX_NODES];
    float4 interfaceF0[SLAB_MAX_NODES]; // rgb: area-weighted F0 sum; a: area weight
    float4 interfaceF90[SLAB_MAX_NODES]; // rgb: F90 sum; a: roughness sum
    float weight[SLAB_MAX_NODES];
    uint coverCount[SLAB_MAX_NODES];
    uint coverList[SLAB_MAX_NODES][SLAB_MAX_COVERS];

    [unroll]
    for (uint i = 0; i < SLAB_MAX_NODES; ++i)
    {
        thicknessContext[i] = 0.0f;
        coverage[i] = 0.0f;
        occupied[i] = 0.0f.xxx;
        interfaceF0[i] = 0.0f.xxxx;
        interfaceF90[i] = 0.0f.xxxx;
        weight[i] = 0.0f;
        coverCount[i] = 0u;
        [unroll]
        for (uint c = 0; c < SLAB_MAX_COVERS; ++c)
        {
            coverList[i][c] = 0u;
        }
    }

    // 1. Root to leaves: the distance media are crossed over.
    [unroll]
    for (uint downStep = 0u; downStep < SLAB_MAX_NODES; ++downStep)
    {
        if (downStep > root)
        {
            break;
        }
        const uint down = root - downStep;
        const SlabNode n = nodes[down];
        const float context = thicknessContext[down];
        if (n.kind == SLAB_NODE_LAYER)
        {
            thicknessContext[n.a] = n.thickness;
            thicknessContext[n.b] = context;
        }
        else if (n.kind == SLAB_NODE_MIX)
        {
            thicknessContext[n.a] = context;
            thicknessContext[n.b] = context;
        }
        else if (n.kind == SLAB_NODE_WEIGHT)
        {
            thicknessContext[n.a] = context;
        }
    }

    // 2. Leaves to root: straight-through statistics and the interface each subtree shows from above.
    [unroll]
    for (uint upStep = 0u; upStep < SLAB_MAX_NODES; ++upStep)
    {
        if (upStep > root)
        {
            break;
        }
        const uint up = upStep;
        const SlabNode n = nodes[up];
        if (n.kind == SLAB_NODE_SLAB)
        {
            const SlabInputs s = slabs[n.slab];
            coverage[up] = 1.0f;
            occupied[up] = SlabMediumTransmittance(s, thicknessContext[up]);
            interfaceF0[up] = float4(s.f0, 1.0f);
            interfaceF90[up] = float4(s.f90, s.roughness);
        }
        else if (n.kind == SLAB_NODE_MIX)
        {
            const float m = n.weight;
            coverage[up] = lerp(coverage[n.a], coverage[n.b], m);
            occupied[up] = lerp(occupied[n.a], occupied[n.b], m);
            interfaceF0[up] = interfaceF0[n.a] * (1.0f - m) + interfaceF0[n.b] * m;
            interfaceF90[up] = interfaceF90[n.a] * (1.0f - m) + interfaceF90[n.b] * m;
        }
        else if (n.kind == SLAB_NODE_WEIGHT)
        {
            coverage[up] = coverage[n.a] * n.weight;
            occupied[up] = occupied[n.a] * n.weight;
            interfaceF0[up] = interfaceF0[n.a] * n.weight;
            interfaceF90[up] = interfaceF90[n.a] * n.weight;
        }
        else
        {
            const float ct = coverage[n.a];
            const float cb = coverage[n.b];
            coverage[up] = ct + cb * (1.0f - ct);
            occupied[up] = occupied[n.a] * (1.0f - cb) + occupied[n.b] * (1.0f - ct) + occupied[n.a] * occupied[n.b];
            interfaceF0[up] = interfaceF0[n.a];
            interfaceF90[up] = interfaceF90[n.a];
        }
    }

    SlabComposed result = (SlabComposed)0;
    result.coverage = coverage[root];
    result.occupied = occupied[root];

    // 3. Root to leaves: area weights, covers, closures.
    weight[root] = 1.0f;
    [unroll]
    for (uint ctxStep = 0u; ctxStep < SLAB_MAX_NODES; ++ctxStep)
    {
        if (ctxStep > root)
        {
            break;
        }
        const uint ctx = root - ctxStep;
        const SlabNode n = nodes[ctx];
        const float w = weight[ctx];
        if (w <= 0.0f)
        {
            continue;
        }
        if (n.kind == SLAB_NODE_SLAB)
        {
            if (result.closureCount < SLAB_MAX_SLABS)
            {
                SlabComposedClosure closure = (SlabComposedClosure)0;
                closure.slab = n.slab;
                closure.weight = w;
                closure.coverCount = coverCount[ctx];
                closure.covers = coverList[ctx];
                result.closures[result.closureCount] = closure;
                result.closureCount += 1u;
            }
            continue;
        }
        if (n.kind == SLAB_NODE_MIX)
        {
            weight[n.a] = w * (1.0f - n.weight);
            weight[n.b] = w * n.weight;
            coverCount[n.a] = coverCount[ctx];
            coverCount[n.b] = coverCount[ctx];
            coverList[n.a] = coverList[ctx];
            coverList[n.b] = coverList[ctx];
        }
        else if (n.kind == SLAB_NODE_WEIGHT)
        {
            weight[n.a] = w * n.weight;
            coverCount[n.a] = coverCount[ctx];
            coverList[n.a] = coverList[ctx];
        }
        else
        {
            SlabCover cover;
            cover.coverage = coverage[n.a];
            cover.transmittance = coverage[n.a] > 0.0f ? occupied[n.a] / coverage[n.a] : 0.0f.xxx;
            const float area = interfaceF0[n.a].a;
            cover.f0 = area > 0.0f ? interfaceF0[n.a].rgb / area : 0.0f.xxx;
            cover.f90 = area > 0.0f ? interfaceF90[n.a].rgb / area : 0.0f.xxx;
            cover.roughness = area > 0.0f ? interfaceF90[n.a].a / area : 1.0f;
            cover.weight = w;
            cover.diffuseScale = 1.0f.xxx;
            cover.specularScale = 1.0f.xxx;
            cover.emissionScale = 1.0f.xxx;
            result.covers[ctx] = cover;

            weight[n.a] = w;
            coverCount[n.a] = coverCount[ctx];
            coverList[n.a] = coverList[ctx];
            weight[n.b] = w;
            coverList[n.b] = coverList[ctx];
            const uint depth = coverCount[ctx];
            if (depth < SLAB_MAX_COVERS)
            {
                coverList[n.b][depth] = ctx;
                coverCount[n.b] = depth + 1u;
            }
            else
            {
                coverCount[n.b] = depth; // past the budget: the deepest covers are dropped (the compiler reports it)
            }
        }
    }
    return result;
}

SlabClosure SlabClosureFromInputs(SlabInputs s)
{
    SlabClosure closure;
    closure.diffuseAlbedo = s.hasMedium != 0u ? 0.0f.xxx : s.diffuseAlbedo;
    closure.f0 = saturate(s.f0);
    closure.f90 = saturate(s.f90);
    closure.alpha = SlabRoughnessToAlpha(s.roughness);
    closure.diffuseRoughness = saturate(s.diffuseRoughness);
    return closure;
}

// The IOR whose normal-incidence Fresnel is f0 (SlabCore F0ToIor).
float SlabF0ToIorCapped(float f0)
{
    const float s = sqrt(clamp(f0, 0.0f, 0.998f));
    return (1.0f + s) / (1.0f - s);
}

// tau(w) = (1 - E(mu)) T(1)^(1 / mu_inside).
float3 SlabCoverTransmission(SlabCover cover, float mu)
{
    const float m = clamp(mu, 1.0e-6f, 1.0f);
    SlabClosure top;
    top.diffuseAlbedo = 0.0f.xxx;
    top.f0 = cover.f0;
    top.f90 = cover.f90;
    top.alpha = SlabRoughnessToAlpha(cover.roughness);
    top.diffuseRoughness = 0.0f;
    const float3 reflected = SlabSpecularAlbedo(top, SlabLookupGgx(cover.roughness, m), SlabLookupGgxAverage(cover.roughness));
    const float ior = SlabF0ToIorCapped((cover.f0.r + cover.f0.g + cover.f0.b) * (1.0f / 3.0f));
    const float inside = max(sqrt(max(0.0f, 1.0f - (1.0f - m * m) / (ior * ior))), 1.0e-6f);
    return saturate(1.0f - reflected) * pow(saturate(cover.transmittance), 1.0f / inside);
}

// Every cover's interreflection g (SlabCore SurfaceReference, CoverInterreflection): the closures beneath it by their share
// of the Layer's area, their lobes' average albedos seen through deeper covers' mean round trip.
void SlabComposedResolveCovers(inout SlabComposed s, SlabInputs slabs[SLAB_MAX_SLABS])
{
    float3 belowDiffuse[SLAB_MAX_NODES];
    float3 belowSpecular[SLAB_MAX_NODES];
    [unroll]
    for (uint n = 0; n < SLAB_MAX_NODES; ++n)
    {
        belowDiffuse[n] = 0.0f.xxx;
        belowSpecular[n] = 0.0f.xxx;
    }
    [unroll]
    for (uint i = 0; i < SLAB_MAX_SLABS; ++i)
    {
        if (i < s.closureCount)
        {
            const SlabComposedClosure closure = s.closures[i];
            const SlabInputs inputs = slabs[closure.slab];
            const SlabClosure c = SlabClosureFromInputs(inputs);
            const float3 specular = saturate(SlabSpecularAverage(c.f0, c.f90, inputs.roughness));
            const float fonAverage = SlabFonAverage(c.diffuseRoughness);
            const float3 rho = saturate(c.diffuseAlbedo);
            const float3 multiple = rho * rho * fonAverage / (1.0f - rho * (1.0f - fonAverage));
            const float3 diffuse = (rho * fonAverage + multiple * (1.0f - fonAverage)) * (1.0f - specular);
            [unroll]
            for (uint k = 0; k < SLAB_MAX_COVERS; ++k)
            {
                if (k < closure.coverCount)
                {
                    float3 deeper = (closure.weight / max(s.covers[closure.covers[k]].weight, 1.0e-30f)).xxx;
                    [unroll]
                    for (uint j = k + 1u; j < SLAB_MAX_COVERS; ++j)
                    {
                        if (j < closure.coverCount)
                        {
                            const SlabCover d = s.covers[closure.covers[j]];
                            const float3 t2 = saturate(d.transmittance) * saturate(d.transmittance);
                            const float3 crossing = (1.0f - saturate(SlabSpecularAverage(saturate(d.f0), saturate(d.f90), d.roughness))) * t2;
                            deeper *= (1.0f - d.coverage) + crossing * crossing * d.coverage;
                        }
                    }
                    belowDiffuse[closure.covers[k]] += diffuse * deeper;
                    belowSpecular[closure.covers[k]] += specular * deeper;
                }
            }
        }
    }
    [unroll]
    for (uint m = 0; m < SLAB_MAX_NODES; ++m)
    {
        const SlabCover c = s.covers[m];
        const float ior = SlabF0ToIorCapped((c.f0.r + c.f0.g + c.f0.b) * (1.0f / 3.0f));
        SlabCoverInterreflection(SlabSpecularAverage(saturate(c.f0), saturate(c.f90), c.roughness), ior, c.transmittance, belowDiffuse[m],
            belowSpecular[m], s.covers[m].diffuseScale, s.covers[m].specularScale, s.covers[m].emissionScale);
    }
}

// The transfer a closure sees, per lobe.
void SlabClosureTransfer(SlabComposed s, SlabComposedClosure closure, float muL, float muV, out float3 diffuse, out float3 specular)
{
    diffuse = closure.weight.xxx;
    specular = closure.weight.xxx;
    [unroll]
    for (uint c = 0; c < SLAB_MAX_COVERS; ++c)
    {
        if (c < closure.coverCount)
        {
            const SlabCover cover = s.covers[closure.covers[c]];
            const float3 through = cover.coverage * SlabCoverTransmission(cover, muL) * SlabCoverTransmission(cover, muV);
            diffuse *= (1.0f - cover.coverage) + through * cover.diffuseScale;
            specular *= (1.0f - cover.coverage) + through * cover.specularScale;
        }
    }
}

// The composed BSDF (not multiplied by the cosine), local frame with the shading normal on +z.
float3 SlabComposedEvaluate(SlabComposed s, SlabInputs slabs[SLAB_MAX_SLABS], float3 l, float3 v)
{
    float3 sum = 0.0f.xxx;
    if (l.z <= 0.0f || v.z <= 0.0f)
    {
        return sum;
    }
    SlabComposedResolveCovers(s, slabs);
    [unroll]
    for (uint i = 0; i < SLAB_MAX_SLABS; ++i)
    {
        if (i < s.closureCount)
        {
            const SlabComposedClosure closure = s.closures[i];
            const SlabInputs inputs = slabs[closure.slab];
            const SlabClosure c = SlabClosureFromInputs(inputs);
            const SlabClosureTerms terms = SlabLookupTerms(c, inputs.roughness, l.z, v.z);
            float3 diffuseTransfer;
            float3 specularTransfer;
            SlabClosureTransfer(s, closure, l.z, v.z, diffuseTransfer, specularTransfer);
            sum += specularTransfer * SlabEvaluateSpecular(c, terms, l, v) + diffuseTransfer * SlabEvaluateDiffuse(c, terms, l, v);
        }
    }
    return sum;
}

float3 SlabComposedEmission(SlabComposed s, SlabInputs slabs[SLAB_MAX_SLABS], float muV)
{
    float3 sum = 0.0f.xxx;
    if (muV <= 0.0f)
    {
        return sum;
    }
    SlabComposedResolveCovers(s, slabs);
    [unroll]
    for (uint i = 0; i < SLAB_MAX_SLABS; ++i)
    {
        if (i < s.closureCount)
        {
            const SlabComposedClosure closure = s.closures[i];
            float3 throughput = closure.weight.xxx;
            [unroll]
            for (uint c = 0; c < SLAB_MAX_COVERS; ++c)
            {
                if (c < closure.coverCount)
                {
                    const SlabCover cover = s.covers[closure.covers[c]];
                    throughput *= (1.0f - cover.coverage) + cover.coverage * SlabCoverTransmission(cover, muV) * cover.emissionScale;
                }
            }
            sum += throughput * slabs[closure.slab].emission;
        }
    }
    return sum;
}

#endif // SLAB_COMPOSE_HLSLI
