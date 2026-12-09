#ifndef FORM_SURFACE_HLSLI
#define FORM_SURFACE_HLSLI

// A stored pixel of storage layout 7 as the lighting passes light it (docs/material/Materials_Renderer_Storage.md;
// docs/material/Materials_Storage_Layout.md). The header picks the pixel's lighting class (surfaceHeader.hlsli):
//   - simple: one Slab closure from the guide targets, as the fragment holds them (GetFragmentInfoCanonicalSurface). Lit by
//     the closure alone (MaterialsLightingSimple), exactly as layout 6 lit a one-closure slab.
//   - small, general: the record decoded into its normal form (MaterialsDecodeSurface), every closure's normal turned toward
//     the view as the fragment's is, and lit through the module's generic surface lighting (MaterialsLightingPrepare once,
//     MaterialsLightingEvaluate per light: surfaceLighting.hlsli).
// Emission is the stored root emission, folded at the view when it was written (normal form N8): no cover attenuates it here.
//
// FORM_SURFACE_CLASS compiles one class (a permutation per class, plan §6.3): 2 simple only, 3 small (the form sized for 2
// closures), 4 general. Undefined, the surface takes any pixel: a runtime branch between the simple closure and the general
// form (the stochastic host, specular IBL and the unclassified deferred dispatches).
//
// The light loop's interface (lighting.hlsli): LightingSurfaceFacesLight, LightingSurfaceEvaluate, LightingSurfaceIBL,
// LightingSurfaceEmission. Image-based light is the split sum per closure (as EvaluateSlabIBL): each closure's directional
// albedo times its transfer, the generic lighting's terms with every present cover's transmission taken at the lobe's
// dominant direction (the reflection for the specular lobe, the closure's normal for the diffuse one).
//
// Needs slabLighting.hlsli (the tables, SlabLightingFaceView, SlabSheenPrefilteredRadiance) and IBL.hlsli before it. The pass
// declares the surface (materials::DeclareClosureLighting: the header, the record offset and the pool).

#include "MaterialsShaders/include/surfaceHeader.hlsli"

#if defined(FORM_SURFACE_CLASS) && FORM_SURFACE_CLASS == 2
#define FORM_SURFACE_COMPLEX 0
#else
#define FORM_SURFACE_COMPLEX 1
#if defined(FORM_SURFACE_CLASS) && FORM_SURFACE_CLASS == 3 && !defined(MATERIALS_FORM_MAX_CLOSURES)
#define MATERIALS_FORM_MAX_CLOSURES 2
#endif
// The general class and the any-class surface hold 3 closures while the transitional writer stores at most 3 (base, coat,
// fuzz: materialSurfaceWrite.hlsli). Sizing them for the format's 4 doubled the stochastic guide on simple pixels and cost the
// general class 60% more (Materials_Renderer_Storage.md §5). A pixel with more closures than the surface holds is lit by its
// simple projection (FormSurfaceLoad). Compiled programs (stage 3) lift this with a 4-closure permutation.
#if !defined(MATERIALS_FORM_MAX_CLOSURES)
#define MATERIALS_FORM_MAX_CLOSURES 3
#endif
#endif

#if FORM_SURFACE_COMPLEX
uint FormSurfacePoolLoad(uint address)
{
    StructuredBuffer<uint> pool = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::RecordPool)];
    return pool[address];
}
#define MATERIALS_RECORD_POOL_LOAD(address) FormSurfacePoolLoad(address)
#endif
#include "MaterialsShaders/include/surfaceRecord.hlsli"
#include "MaterialsShaders/include/surfaceLighting.hlsli"
#if FORM_SURFACE_COMPLEX
#define FORM_SURFACE_MAX_CLOSURES MATERIALS_LIGHTING_MAX_CLOSURES
#else
#define FORM_SURFACE_MAX_CLOSURES 1
#endif

struct FormSurface
{
    uint lightingClass;             // MATERIALS_LIGHTING_*: simple, small or general once loaded
    SlabSurfaceClosure simple;      // the simple class's closure
#if FORM_SURFACE_COMPLEX
    MaterialsLightingSurface lit;   // the complex classes' prepared form
    uint baseMask;                  // closures in no top: their diffuse irradiance bends toward the bent normal
    uint traced;                    // the closure the traced reflection sample stands for
#endif
    float3 emission;
};

uint FormSurfaceHeader(uint2 pixel)
{
    Texture2D<uint> headers = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];
    return headers[pixel];
}

bool FormSurfaceIsComplex(FormSurface s)
{
#if FORM_SURFACE_COMPLEX
    return s.lightingClass > MATERIALS_LIGHTING_SIMPLE;
#else
    return false;
#endif
}

#if FORM_SURFACE_COMPLEX
// The top-interface closure with the largest weight (ties: the first in preorder), the one NormalRoughness holds (basis 0,
// Materials_Storage_Layout.md §2.2): non-Fuzz, beneath no Layer whose top holds a non-Fuzz closure. The reflection sample was
// traced for it (D6).
uint FormSurfaceTracedClosure(MaterialsForm f)
{
    int best = -1;
    float bestWeight = -1.0f;
    [loop]
    for (uint i = 0; i < f.closureCount; ++i)
    {
        if (!f.alive[i] || f.closures[i].kind == 1u)
        {
            continue;
        }
        bool beneath = false;
        int n = (int)i;
        [loop]
        for (uint k = 0; k < MATERIALS_FORM_MAX_NODES; ++k)
        {
            const int p = f.parent[n];
            if (p < 0)
            {
                break;
            }
            if (MaterialsFormIsLayer(f, p) && f.side[n] == 1u)
            {
                const uint top = MaterialsFormLeafMask(f, f.child0[p]);
                [unroll]
                for (uint c = 0; c < MATERIALS_FORM_MAX_CLOSURES; ++c)
                {
                    beneath = beneath || ((top & (1u << c)) != 0u && f.closures[c].kind != 1u);
                }
            }
            n = p;
        }
        if (!beneath && f.weight[i] > bestWeight)
        {
            bestWeight = f.weight[i];
            best = (int)i;
        }
    }
    return best < 0 ? 0u : (uint)best;
}
#endif

// The pixel's surface from its header and the fragment GetFragmentInfoCanonicalSurface read; false for a background or
// domain pixel (no closure to light).
bool FormSurfaceLoad(FragmentInfo f, uint header, out FormSurface s)
{
    s = (FormSurface)0;
    s.lightingClass = MaterialsClassifyHeader(header);
    s.emission = f.emissive;
    if (s.lightingClass < MATERIALS_LIGHTING_SIMPLE)
    {
        return false;
    }
#if FORM_SURFACE_COMPLEX
    [branch]
    if (s.lightingClass > MATERIALS_LIGHTING_SIMPLE && MaterialsHeaderClosures(header) <= MATERIALS_FORM_MAX_CLOSURES)
    {
        const uint2 pixel = uint2(f.pixelCoords);
        Texture2D<float4> baseColorOpacity = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::BaseColorOpacity)];
        Texture2D<float4> normalRoughness = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::NormalRoughness)];
        Texture2D<float4> specularAo = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SpecularAo)];
        Texture2D<float4> emissive = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Emissive)];
        Texture2D<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::RecordOffset)];
        MaterialsForm form = MaterialsDecodeSurface(header, baseColorOpacity[pixel], normalRoughness[pixel], specularAo[pixel], emissive[pixel],
            offsets[pixel]);
        // Every closure's normal toward the view, as the fragment's (and layout 6's cover normal) is turned.
        [unroll]
        for (uint i = 0; i < MATERIALS_FORM_MAX_CLOSURES; ++i)
        {
            form.closures[i].normal = SlabLightingFaceView(form.closures[i].normal, f.viewWS);
            s.baseMask |= i < form.closureCount && form.closures[i].crossing < 0.0f && form.closures[i].kind != 1u ? 1u << i : 0u;
        }
        s.traced = FormSurfaceTracedClosure(form);
        s.lit = MaterialsLightingPrepare(form, f.viewWS);
        return true;
    }
    s.lightingClass = MATERIALS_LIGHTING_SIMPLE;
#endif
    s.simple = SlabMakeSlabClosure(f.diffuseColor, f.perceptualRoughnessUnclamped, f.F0, f.baseDiffuseRoughness, SlabF90FromF0(f.F0), f.normalWS,
        1.0f, SLAB_SURFACE_NO_COVER);
    return true;
}

// Every closure and cover on one normal (the stochastic guide's geometric-normal sum). A complex pixel's prepared terms keep
// their view-side values: an approximation the guide's importance tolerates.
FormSurface FormSurfaceWithNormal(FormSurface s, float3 normal)
{
    FormSurface result = s;
    result.simple.normal = normal;
#if FORM_SURFACE_COMPLEX
    [unroll]
    for (uint c = 0; c < FORM_SURFACE_MAX_CLOSURES; ++c)
    {
        result.lit.closures[c].normal = normal;
        result.lit.covers[c].normal = normal;
    }
#endif
    return result;
}

#if FORM_SURFACE_COMPLEX
// Closure i's transfer for light from l, per lobe: its terms' view-side products times every present cover's tau(l), times
// its weight (MaterialsLightingEvaluate's factor on the BSDF).
SlabSurfaceResponse FormSurfaceTransfer(MaterialsLightingSurface s, uint i, float3 l)
{
    float3 tauL[MATERIALS_LIGHTING_MAX_CLOSURES];
    [unroll]
    for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
    {
        tauL[c] = (s.coverMask & (1u << c)) != 0u ? SlabCoverKindTransmission(s.covers[c], dot(s.covers[c].normal, l)) : 1.0f.xxx;
    }
    SlabSurfaceResponse r = (SlabSurfaceResponse)0;
    [unroll]
    for (uint t = 0; t < MATERIALS_LIGHTING_MAX_TERMS; ++t)
    {
        if (t >= s.termCount)
        {
            break;
        }
        if (s.termClosure[t] != i)
        {
            continue;
        }
        float3 through = 1.0f.xxx;
        [unroll]
        for (uint c = 0; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c)
        {
            through *= (s.termState[t] & (1u << c)) != 0u ? tauL[c] : 1.0f.xxx;
        }
        r.diffuse += s.termDiffuse[t] * through;
        r.specular += s.termSpecular[t] * through;
    }
    r.diffuse *= s.closures[i].weight;
    r.specular *= s.closures[i].weight;
    return r;
}

// Closure i's transfer for the split sum: the specular lobe's at its reflection direction, the diffuse lobe's at its normal.
SlabSurfaceResponse FormSurfaceAlbedoTransfer(MaterialsLightingSurface s, uint i, float3 v)
{
    const float3 n = s.closures[i].normal;
    SlabSurfaceResponse r;
    r.specular = FormSurfaceTransfer(s, i, reflect(-v, n)).specular;
    r.diffuse = FormSurfaceTransfer(s, i, n).diffuse;
    return r;
}
#endif

bool LightingSurfaceFacesLight(FormSurface s, float3 l, float3 v)
{
#if FORM_SURFACE_COMPLEX
    [branch]
    if (FormSurfaceIsComplex(s))
    {
        bool faces = false;
        [unroll]
        for (uint i = 0; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
        {
            const float3 n = s.lit.closures[i].normal;
            faces = faces || (s.lit.closures[i].weight > 0.0f && dot(n, l) > 0.0f && dot(n, v) > 0.0f);
        }
        return faces;
    }
#endif
    return dot(s.simple.normal, l) > 0.0f && dot(s.simple.normal, v) > 0.0f;
}

SlabSurfaceResponse LightingSurfaceEvaluate(FormSurface s, float3 l, float3 v)
{
#if FORM_SURFACE_COMPLEX
    [branch]
    if (FormSurfaceIsComplex(s))
    {
        return MaterialsLightingEvaluate(s.lit, l, v);
    }
#endif
    return MaterialsLightingSimple(s.simple, l, v);
}

float3 LightingSurfaceEmission(FormSurface s, float3 v)
{
    return s.emission;
}

// One closure's split sum (EvaluateSlabIBL's per-closure body): its directional albedo times its transfer, the environment's
// radiance over the lobe, AO as the legacy path applies it.
void FormSurfaceClosureIBL(SlabSurfaceClosure closure, SlabSurfaceResponse through, bool bend, bool traced, float3 v, float3 bentNormal,
    float diffuseAO, uint environmentIndex, bool diffuse, bool specular, bool hasTracedSample, float3 tracedSample, inout SlabLightingResponse result)
{
    const float muV = dot(closure.normal, v);
    if (muV <= 0.0f)
    {
        return;
    }
    StructuredBuffer<EnvironmentInfo> environments = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::InfoBuffer)];
    const SlabSurfaceResponse albedo = SlabClosureKindAlbedo(closure, muV);
    const SlabClosureShape shape = SlabClosureKindShape(closure);
    if (diffuse && SlabClosureKindLobeEligible(closure, SLAB_LOBE_DIFFUSE))
    {
        const float3 irradianceNormal = bend ? normalize(closure.normal + bentNormal) : closure.normal;
        float3 scattered = max(irradianceSH(irradianceNormal, environmentIndex), 0.0f) * Fd_Lambert() * albedo.diffuse * through.diffuse * diffuseAO;
        multiBounceAO(diffuseAO, shape.diffuseColor, scattered);
        result.diffuse += scattered;
    }
    if (specular)
    {
        const float perceptualRoughness = shape.roughness;
        const float alpha = perceptualRoughness * perceptualRoughness;
        float3 radiance;
        if (hasTracedSample && traced)
        {
            radiance = tracedSample;
        }
        else if (closure.kind == SLAB_CLOSURE_KIND_FUZZ)
        {
            radiance = SlabSheenPrefilteredRadiance(closure, v, environments[environmentIndex].prefilteredCubemapDescriptorIndex);
        }
        else
        {
            const float3 r = getReflectedVector(reflect(-v, closure.normal), closure.normal, alpha);
            radiance = prefilteredRadiance(r, perceptualRoughness, environments[environmentIndex].prefilteredCubemapDescriptorIndex);
        }
        float3 reflected = radiance * albedo.specular * through.specular;
        multiBounceSpecularAO(computeSpecularAO(muV, diffuseAO, alpha), shape.specularColor, reflected);
        result.specular += reflected;
    }
}

SlabLightingResponse LightingSurfaceIBL(FormSurface s, float3 v, float3 bentNormal, float diffuseAO, uint environmentIndex, bool diffuse,
    bool specular, bool hasTracedSample, float3 tracedSample)
{
    SlabLightingResponse result;
    result.diffuse = 0.0f.xxx;
    result.specular = 0.0f.xxx;
#if FORM_SURFACE_COMPLEX
    [branch]
    if (FormSurfaceIsComplex(s))
    {
        [loop]
        for (uint i = 0; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
        {
            if (!(s.lit.closures[i].weight > 0.0f))
            {
                continue;
            }
            FormSurfaceClosureIBL(s.lit.closures[i], FormSurfaceAlbedoTransfer(s.lit, i, v), (s.baseMask & (1u << i)) != 0u, i == s.traced, v,
                bentNormal, diffuseAO, environmentIndex, diffuse, specular, hasTracedSample, tracedSample, result);
        }
        return result;
    }
#endif
    SlabSurfaceResponse one;
    one.diffuse = 1.0f.xxx;
    one.specular = 1.0f.xxx;
    FormSurfaceClosureIBL(s.simple, one, true, true, v, bentNormal, diffuseAO, environmentIndex, diffuse, specular, hasTracedSample, tracedSample,
        result);
    return result;
}

// The stochastic guide's importance proxy (SlabSurfaceMakeGuide's, per closure: directional albedos at V with the transfer).
struct FormSurfaceGuide
{
    SlabSurfaceGuideClosure closures[FORM_SURFACE_MAX_CLOSURES];
    uint closureCount;
};

SlabSurfaceGuideClosure FormSurfaceGuideClosure(SlabSurfaceClosure closure, SlabSurfaceResponse through, float3 v)
{
    SlabSurfaceGuideClosure g;
    g.normal = closure.normal;
    g.roughness = SlabClosureKindShape(closure).roughness;
    g.diffuse = 0.0f.xxx;
    g.specular = 0.0f.xxx;
    g.inverseEss = 1.0f;
    const float muV = dot(closure.normal, v);
    if (muV > 0.0f && closure.weight > 0.0f)
    {
        const SlabSurfaceResponse a = SlabClosureKindAlbedo(closure, muV);
        g.diffuse = a.diffuse * through.diffuse;
        g.specular = a.specular * through.specular;
        g.inverseEss = SlabClosureKindGuideInverseEss(closure, muV);
    }
    return g;
}

FormSurfaceGuide FormSurfaceMakeGuide(FormSurface s, float3 v)
{
    FormSurfaceGuide guide = (FormSurfaceGuide)0;
#if FORM_SURFACE_COMPLEX
    [branch]
    if (FormSurfaceIsComplex(s))
    {
        guide.closureCount = MATERIALS_LIGHTING_MAX_CLOSURES;
        [loop]
        for (uint i = 0; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
        {
            guide.closures[i] = FormSurfaceGuideClosure(s.lit.closures[i], FormSurfaceAlbedoTransfer(s.lit, i, v), v);
        }
        return guide;
    }
#endif
    SlabSurfaceResponse one;
    one.diffuse = 1.0f.xxx;
    one.specular = 1.0f.xxx;
    guide.closureCount = 1u;
    guide.closures[0] = FormSurfaceGuideClosure(s.simple, one, v);
    return guide;
}

// SlabSurfaceGuideImportance over a FormSurfaceGuide.
float FormSurfaceGuideImportance(FormSurfaceGuide guide, float3 l, float3 v)
{
    float importance = 0.0f;
    [unroll]
    for (uint i = 0; i < FORM_SURFACE_MAX_CLOSURES; ++i)
    {
        if (i >= guide.closureCount)
        {
            break;
        }
        const SlabSurfaceGuideClosure g = guide.closures[i];
        const SlabFrame frame = SlabMakeFrame(g.normal);
        const float3 ll = SlabToLocal(frame, l);
        const float3 vl = SlabToLocal(frame, v);
        if (ll.z <= 0.0f || vl.z <= 0.0f)
        {
            continue;
        }
        const float alpha = g.roughness * g.roughness;
        const float3 h = normalize(ll + vl);
        const float shape = SlabGgxD(alpha, h) / (1.0f + SlabSmithLambda(alpha, ll.z) + SlabSmithLambda(alpha, vl.z)) / (4.0f * vl.z);
        importance += SlabLuminance(g.diffuse) * ll.z * SLAB_INV_PI + SlabLuminance(g.specular) * shape * g.inverseEss;
    }
    return importance;
}

#endif // FORM_SURFACE_HLSLI
