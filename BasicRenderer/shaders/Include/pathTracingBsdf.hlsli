#ifndef __PATH_TRACING_BSDF_HLSLI__
#define __PATH_TRACING_BSDF_HLSLI__

#include "include/lighting.hlsli"
#include "include/pathTracingRandom.hlsli"
#if !defined(PATH_TRACE_PROGRAM)
#include "MaterialsShaders/include/materialSurfaceTree.hlsli"
#include "include/materials/terrainSurfaceTree.hlsli"
#endif
#include "MaterialsShaders/include/surfaceSampling.hlsli"

// A hit's BSDF for the path tracer: the hit's normal form (OP5 stage 8, Materials_Cutover.md C7). The all-features material
// inputs become the canonical tree material evaluation would store (MaterialSurfaceTree), lit in registers through the
// module's state sum (MaterialsLightingPrepare, MaterialsLightingEvaluate), as deferred lights a stored pixel. f cos is
// MaterialsLightingEvaluate. A sample picks a lobe by its directional albedo times its chain's transfer and the pdf is the
// whole mixture's (MaterialsSamplingPrepare, surfaceSampling.hlsli). There are no delta or transmission lobes yet: every
// closure reflects.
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
    MaterialsLightingSurface lit;
    MaterialsSamplingLobes lobes;
    float3 emission;     // The root emission at V (N8).
    float3 guideNormal;  // The guide closure's normal and roughness, as deferred storage's NormalRoughness holds them (D6).
    float guideRoughness;
};

#if !defined(PATH_TRACE_PROGRAM)
// The tree material evaluation would store for these inputs (MaterialWriteSurfaceSample). normalWS is the shading normal on the
// hit's side (FillFragmentInfoDirect's two-sided flip), the coat's normal on the same side as it.
MaterialsTree PathBsdfMaterialTree(MaterialInputs m, float3 normalWS)
{
    SlabMaterialInfo slabRow = (SlabMaterialInfo)0;
    bool layered = true;
    if (m.openPBRMaterialDataIndex != 0xFFFFFFFFu)
    {
        slabRow = LoadSlabMaterialInfo(m.openPBRMaterialDataIndex);
        layered = slabRow.programTemplate == SLAB_TEMPLATE_LAYER || slabRow.programTemplate == SLAB_TEMPLATE_LAYER2;
    }
    m.normalWS = normalWS;
    m.coatNormalWS = dot(m.coatNormalWS, normalWS) < 0.0f ? -m.coatNormalWS : m.coatNormalWS;
    const SlabMaterialBase base = MakeSlabMaterialBase(m);
    return MaterialSurfaceTree(m, base, slabRow, layered && m.coatWeight > 0.0f, layered && m.fuzzWeight > 0.0f, m.glintEnabled != 0u);
}
#endif

// The context for a canonical tree (normals as evaluation made them, on the hit's side): what a material program's closest hit
// evaluates (pathTrace.lib.hlsl PATH_TRACE_PROGRAM), and the end of PathBsdfMakeContext. The shading normal and roughness are
// the guide closure's.
PathBsdfContext PathBsdfMakeContextFromTree(MaterialsTree tree, float3 geometricNormal, float3 viewDir)
{
    PathBsdfContext context = (PathBsdfContext)0;
    context.viewDir = viewDir;
    context.geometricNormal = dot(geometricNormal, viewDir) < 0.0f ? -geometricNormal : geometricNormal;
    context.emission = tree.emission + MaterialsTreeEmissionAt(tree, viewDir);
    // Every closure's normal turned toward the view, as FormSurfaceFromTree turns a stored pixel's.
    [unroll]
    for (uint i = 0; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        tree.closures[i].normal = SlabLightingFaceView(tree.closures[i].normal, viewDir);
    }
    const int guide = max(MaterialsTreeGuideClosure(tree), 0);
    context.guideNormal = tree.closures[0].normal;
    context.guideRoughness = tree.closures[0].roughness;
    [unroll]
    for (uint g = 1; g < MATERIALS_TREE_CLOSURES; ++g)
    {
        context.guideNormal = int(g) == guide ? tree.closures[g].normal : context.guideNormal;
        context.guideRoughness = int(g) == guide ? tree.closures[g].roughness : context.guideRoughness;
    }
    context.normal = context.guideNormal;
    context.normDotView = saturate(dot(context.normal, viewDir));
    context.specularAlpha = context.guideRoughness;
    context.lit = MaterialsLightingPrepare(tree, viewDir);
    context.lobes = MaterialsSamplingPrepare(context.lit, viewDir);
    context.lobeProbabilities = float4(MaterialsSamplingAny(context.lobes) ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
    return context;
}

#if !defined(PATH_TRACE_PROGRAM)
// A fixed material's context: its inputs become the tree material evaluation would store. The shading normal and roughness are
// the fragment's (the pixel watch reads them).
PathBsdfContext PathBsdfMakeContext(FragmentInfo fragmentInfo, MaterialInputs material, bool flipNormal, float3 geometricNormal, float3 viewDir)
{
    const float3 materialNormal = normalize(material.normalWS);
    PathBsdfContext context = PathBsdfMakeContextFromTree(PathBsdfMaterialTree(material, flipNormal ? -materialNormal : materialNormal),
        geometricNormal, viewDir);
    context.normal = fragmentInfo.normalWS;
    context.normDotView = saturate(dot(context.normal, viewDir));
    context.specularAlpha = fragmentInfo.roughness;
    return context;
}

// A terrain hit's context: its own surface's tree (terrainSurfaceTree.hlsli), as evaluation stores it. The shading normal and
// roughness are the fragment's (BrTerrainFillFragment), as PathBsdfMakeContext takes them.
PathBsdfContext PathBsdfMakeContextTerrain(FragmentInfo fragmentInfo, TerrainSurface surface, bool flipNormal, float3 geometricNormal, float3 viewDir)
{
    const float3 surfaceNormal = normalize(surface.normalWS);
    PathBsdfContext context = PathBsdfMakeContextFromTree(BrTerrainSurfaceTree(surface, flipNormal ? -surfaceNormal : surfaceNormal),
        geometricNormal, viewDir);
    context.normal = fragmentInfo.normalWS;
    context.normDotView = saturate(dot(context.normal, viewDir));
    context.specularAlpha = fragmentInfo.roughness;
    return context;
}
#endif

// The directional albedo summed over closures, each through its transfer (the guides' albedos): diffuse and specular.
SlabSurfaceResponse PathBsdfDirectionalAlbedo(PathBsdfContext context)
{
    SlabSurfaceResponse sum = (SlabSurfaceResponse)0;
    [unroll]
    for (uint i = 0; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
    {
        const SlabSurfaceClosure closure = context.lit.closures[i];
        const float muV = dot(closure.normal, context.viewDir);
        if (closure.weight <= 0.0f || muV <= 0.0f)
        {
            continue;
        }
        const SlabSurfaceResponse albedo = SlabClosureKindAlbedo(closure, muV);
        float3 tauL[MATERIALS_LIGHTING_MAX_CLOSURES];
        MaterialsLightingCoverTransmission(context.lit, reflect(-context.viewDir, closure.normal), tauL);
        sum.specular += albedo.specular * MaterialsLightingTransfer(context.lit, i, tauL).specular;
        MaterialsLightingCoverTransmission(context.lit, closure.normal, tauL);
        sum.diffuse += albedo.diffuse * MaterialsLightingTransfer(context.lit, i, tauL).diffuse;
    }
    return sum;
}

// Returns f(V, L) * NdotL, zero under the geometric horizon (each closure applies its own shading horizon).
float3 PathBsdfEval(PathBsdfContext context, float3 lightDir)
{
    if (dot(context.geometricNormal, lightDir) <= 0.0f)
    {
        return 0.0f.xxx;
    }
    const SlabSurfaceResponse response = MaterialsLightingEvaluate(context.lit, lightDir, context.viewDir);
    return response.diffuse + response.specular;
}

// Solid-angle density of PathBsdfSample returning lightDir.
float PathBsdfPdf(PathBsdfContext context, float3 lightDir)
{
    return dot(context.geometricNormal, lightDir) <= 0.0f ? 0.0f : MaterialsSamplingPdf(context.lit, context.lobes, lightDir, context.viewDir);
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
    if (!MaterialsSamplingSample(context.lit, context.lobes, context.viewDir, float3(u, lobe), lightDir))
    {
        return false;
    }
    pdf = PathBsdfPdf(context, lightDir);
    if (!(pdf > 0.0f))
    {
        return false;
    }
    weightOverPdf = PathBsdfEval(context, lightDir) / pdf;
    return all(isfinite(weightOverPdf));
}

#endif // __PATH_TRACING_BSDF_HLSLI__
