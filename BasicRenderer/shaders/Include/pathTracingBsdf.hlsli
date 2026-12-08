#ifndef __PATH_TRACING_BSDF_HLSLI__
#define __PATH_TRACING_BSDF_HLSLI__

#include "include/lighting.hlsli"
#include "include/pathTracingRandom.hlsli"

// A hit's BSDF for the path tracer: the hit's slab surface (BuildSlabMaterialSurface, the same closures deferred, forward and
// stochastic lighting take; docs/material/Slab_Implementation_Plan.md P4.4, P5b.4) through the shared closure API. f cos is
// SlabSurfaceEvaluate; a sample picks a lobe (2 per closure, probabilities from each lobe's directional albedo, floored at
// SLAB_SURFACE_LOBE_FLOOR of the largest) and the PDF is the full mixture marginal SlabSurfacePdfWithLobes, never the chosen
// lobe's alone (TG 7.3). There are no delta or transmission lobes yet: every slab closure reflects.
//
// A direction under the geometric horizon is not resampled. It is a sample with zero contribution, because the evaluation is
// zero there, so rejecting it stays unbiased. That is why the PDF is zero below the horizon and integrates to at most 1 over
// directions, rather than to 1.

struct PathBsdfContext
{
    float3 normal;
    float3 geometricNormal; // Faces V.
    float3 viewDir;
    float normDotView;
    float specularAlpha;
    float4 lobeProbabilities; // x is 1 when any lobe has probability, else all zero (nothing reflects).
    SlabSurface slabSurface;
    SlabSurfaceLobes slabLobes;
};

PathBsdfContext PathBsdfMakeContext(FragmentInfo fragmentInfo, SlabSurface slabSurface, float3 geometricNormal, float3 viewDir)
{
    PathBsdfContext context = (PathBsdfContext)0;
    context.slabSurface = slabSurface;
    context.normal = fragmentInfo.normalWS;
    context.viewDir = viewDir;
    context.geometricNormal = dot(geometricNormal, viewDir) < 0.0f ? -geometricNormal : geometricNormal;
    context.normDotView = saturate(dot(context.normal, viewDir));
    context.specularAlpha = fragmentInfo.roughness;
    context.slabLobes = SlabSurfaceLobeProbabilities(slabSurface, viewDir);
    float total = 0.0f;
    [unroll]
    for (uint k = 0; k < SLAB_SURFACE_MAX_LOBES; ++k)
    {
        total += context.slabLobes.p[k];
    }
    context.lobeProbabilities = float4(total > 0.0f ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
    return context;
}

// Returns f(V, L) * NdotL, zero under the geometric horizon (each closure applies its own shading horizon).
float3 PathBsdfEval(PathBsdfContext context, float3 lightDir)
{
    if (dot(context.geometricNormal, lightDir) <= 0.0f)
    {
        return 0.0f.xxx;
    }
    const SlabSurfaceResponse response = SlabSurfaceEvaluate(context.slabSurface, lightDir, context.viewDir);
    return response.diffuse + response.specular;
}

// Solid-angle density of PathBsdfSample returning lightDir.
float PathBsdfPdf(PathBsdfContext context, float3 lightDir)
{
    return dot(context.geometricNormal, lightDir) <= 0.0f ? 0.0f : SlabSurfacePdfWithLobes(context.slabSurface, context.slabLobes, lightDir, context.viewDir);
}

// Returns false when the path should end: nothing reflects, or the sample fell under a horizon,
// which counts as a zero-contribution sample. On true, weightOverPdf is f * NdotL / pdf, the
// factor to multiply throughput by.
bool PathBsdfSample(PathBsdfContext context, inout PathRng rng, out float3 lightDir, out float pdf, out float3 weightOverPdf)
{
    lightDir = 0.0f.xxx;
    pdf = 0.0f;
    weightOverPdf = 0.0f.xxx;
    if (all(context.lobeProbabilities == 0.0f))
    {
        return false;
    }

    const float lobe = PathRngNext1(rng);
    const float2 u = PathRngNext2(rng);
    // SlabSurfaceSample's lobe choice and direction, then this context's PDF and value (the geometric horizon).
    const SlabSurfaceSampleResult sampled = SlabSurfaceSample(context.slabSurface, context.viewDir, float3(u, lobe));
    if (!sampled.valid)
    {
        return false;
    }
    lightDir = sampled.l;
    pdf = PathBsdfPdf(context, lightDir);
    if (!(pdf > 0.0f))
    {
        return false;
    }
    weightOverPdf = PathBsdfEval(context, lightDir) / pdf;
    return all(isfinite(weightOverPdf));
}

#endif // __PATH_TRACING_BSDF_HLSLI__
