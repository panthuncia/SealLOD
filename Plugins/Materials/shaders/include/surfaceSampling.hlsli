#ifndef MATERIALS_SURFACE_SAMPLING_HLSLI
#define MATERIALS_SURFACE_SAMPLING_HLSLI

// Sampling the normal form's lighting (Materials_Cutover.md C7, OP5 stage 8): directions for a path tracer, over the surface
// MaterialsLightingPrepare builds (surfaceLighting.hlsli), for any number of closures.
//
// Each closure has two lobes, specular and diffuse, and a third, transmission, when some registered kind transmits
// (SLAB_SURFACE_TRANSMISSION, OP10.4; its probability the transmission albedo times the view side's attenuation). A lobe's probability is the luminance of the closure's directional albedo
// for that lobe at V times its transfer A_i (its chain's transmission and its weight). The specular transfer is taken at the
// reflection about the closure's normal, the diffuse one at the normal, as the split sum takes them. Probabilities are floored
// at MATERIALS_SAMPLING_LOBE_FLOOR of the largest, so a lobe the estimate misses is still sampled. A lobe the kind calls
// ineligible, and a closure V cannot see, get none.
//
// A sample picks a lobe with u.z and samples it in its closure's frame. Its pdf is the mixture's, summed over every lobe
// (MaterialsSamplingPdf, which the caller takes once: one call site keeps the shader small). Weight the value with
// MaterialsLightingEvaluate (the whole form, glints included) over that pdf.
//
//   MaterialsSamplingPrepare(s, v)               the lobe probabilities, once per hit
//   MaterialsSamplingPdf(s, lobes, l, v)         the solid-angle density of l
//   MaterialsSamplingSample(s, lobes, v, u, l)   a direction; false when no lobe has probability

#include "MaterialsShaders/include/surfaceLighting.hlsli"

#define MATERIALS_SAMPLING_LOBES_PER_CLOSURE SLAB_SURFACE_LOBES_PER_CLOSURE
#define MATERIALS_SAMPLING_LOBES (MATERIALS_SAMPLING_LOBES_PER_CLOSURE * MATERIALS_LIGHTING_MAX_CLOSURES)
#define MATERIALS_SAMPLING_LOBE_FLOOR 0.02f

struct MaterialsSamplingLobes
{
    float p[MATERIALS_SAMPLING_LOBES]; // closure i's lobe j at MATERIALS_SAMPLING_LOBES_PER_CLOSURE i + j; they sum to 1, or all 0
};

// Closure i as the sampler sees it: with registered Fresnel or Frame kinds, the closure with those extensions baked
// (MaterialsLightingImageClosure), so a lobe's probability follows the modified lobe's albedo (a Fresnel extension's filtered
// over the lobe at the view, MaterialsLightingImageAlbedo). A Slab closure samples its specular by bounded spherical caps
// (slabSurface.hlsli SlabSampleGgxVisibleNormalBounded) of its lobe, a Frame extension's anisotropic one in the turned frame
// (MaterialsLightingClosureLobe, OP10.1); other kinds by their own sampler.
// Without such kinds, the closure.
SlabSurfaceClosure MaterialsSamplingClosure(MaterialsLightingSurface s, uint i)
{
#if MATERIALS_LIGHTING_TYPED_EXTENSIONS
    return MaterialsLightingImageClosure(s, i);
#else
    return s.closures[i];
#endif
}

// The same for a run-time i.
SlabSurfaceClosure MaterialsSamplingClosureAt(MaterialsLightingSurface s, uint i)
{
#if MATERIALS_LIGHTING_TYPED_EXTENSIONS
    return MaterialsLightingImageClosure(s, i);
#else
    return MaterialsLightingClosureAt(s, i);
#endif
}

float MaterialsSamplingLuminance(float3 c)
{
    return dot(c, float3(0.2126f, 0.7152f, 0.0722f));
}

MaterialsSamplingLobes MaterialsSamplingPrepare(MaterialsLightingSurface s, float3 v)
{
    MaterialsSamplingLobes lobes;
    bool eligible[MATERIALS_SAMPLING_LOBES];
    float largest = 0.0f;
    [unroll]
    for (uint i = 0; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
    {
        const uint specular = MATERIALS_SAMPLING_LOBES_PER_CLOSURE * i + SLAB_LOBE_SPECULAR;
        const uint diffuse = MATERIALS_SAMPLING_LOBES_PER_CLOSURE * i + SLAB_LOBE_DIFFUSE;
        lobes.p[specular] = 0.0f;
        lobes.p[diffuse] = 0.0f;
        eligible[specular] = false;
        eligible[diffuse] = false;
#if SLAB_SURFACE_TRANSMISSION
        const uint transmission = MATERIALS_SAMPLING_LOBES_PER_CLOSURE * i + SLAB_LOBE_TRANSMISSION;
        lobes.p[transmission] = 0.0f;
        eligible[transmission] = false;
#endif
        const SlabSurfaceClosure closure = MaterialsSamplingClosure(s, i);
        const float muV = dot(closure.normal, v);
        if (closure.weight <= 0.0f || muV <= 0.0f)
        {
            continue;
        }
#if MATERIALS_LIGHTING_TYPED_EXTENSIONS
        const SlabSurfaceResponse albedo = MaterialsLightingImageAlbedo(s, i, closure, muV);
#else
        const SlabSurfaceResponse albedo = SlabClosureKindAlbedo(closure, muV);
#endif
        float3 tauL[MATERIALS_LIGHTING_MAX_CLOSURES];
        MaterialsLightingCoverTransmission(s, reflect(-v, closure.normal), tauL);
        const float3 specularTransfer = MaterialsLightingTransfer(s, i, tauL).specular;
        MaterialsLightingCoverTransmission(s, closure.normal, tauL);
        const float3 diffuseTransfer = MaterialsLightingTransfer(s, i, tauL).diffuse;
        eligible[specular] = SlabClosureKindLobeEligible(closure, SLAB_LOBE_SPECULAR);
        eligible[diffuse] = SlabClosureKindLobeEligible(closure, SLAB_LOBE_DIFFUSE);
        lobes.p[specular] = eligible[specular] ? max(MaterialsSamplingLuminance(albedo.specular * specularTransfer), 0.0f) : 0.0f;
        lobes.p[diffuse] = eligible[diffuse] ? max(MaterialsSamplingLuminance(albedo.diffuse * diffuseTransfer), 0.0f) : 0.0f;
        largest = max(largest, max(lobes.p[specular], lobes.p[diffuse]));
#if SLAB_SURFACE_TRANSMISSION
        eligible[transmission] = SlabClosureKindLobeEligible(closure, SLAB_LOBE_TRANSMISSION);
        lobes.p[transmission] = eligible[transmission] ?
            max(MaterialsSamplingLuminance(albedo.transmission * MaterialsLightingTransmissionTransfer(s, i)), 0.0f) : 0.0f;
        largest = max(largest, lobes.p[transmission]);
#endif
    }
    float total = 0.0f;
    [unroll]
    for (uint k = 0; k < MATERIALS_SAMPLING_LOBES; ++k)
    {
        lobes.p[k] = eligible[k] ? max(lobes.p[k], MATERIALS_SAMPLING_LOBE_FLOOR * largest) : 0.0f;
        total += lobes.p[k];
    }
    const float inverse = total > 0.0f ? 1.0f / total : 0.0f;
    [unroll]
    for (uint j = 0; j < MATERIALS_SAMPLING_LOBES; ++j)
    {
        lobes.p[j] *= inverse;
    }
    return lobes;
}

bool MaterialsSamplingAny(MaterialsSamplingLobes lobes)
{
    float total = 0.0f;
    [unroll]
    for (uint k = 0; k < MATERIALS_SAMPLING_LOBES; ++k)
    {
        total += lobes.p[k];
    }
    return total > 0.0f;
}

// A Slab closure's specular density as MaterialsSamplingSample draws it (OP10.1; SlabCore SlabSurfaceModel::SpecularPdf): bounded
// spherical caps of its lobe; a Frame lobe mixed with its baked (RMS) isotropic lobe at `share` (MaterialsSamplingSpecularMixture),
// which covers the compensation lobe an anisotropic lobe's narrow axis misses (variance 0.07-0.52x the isotropic match's at
// anisotropy 0.9; without the share up to 10x at roughness 0.3).
float MaterialsSamplingSpecularMixture(SlabSurfaceClosure baked, bool shaped, float3 v)
{
    if (!shaped)
    {
        return 0.0f;
    }
    const SlabGgxAlbedo ggx = SlabLookupGgx(SlabClosureSlabRoughness(baked), dot(baked.normal, v));
    return clamp(1.0f - (ggx.a + ggx.b), SLAB_SURFACE_SPECULAR_MIXTURE_MIN, SLAB_SURFACE_SPECULAR_MIXTURE_MAX);
}

float MaterialsSamplingSpecularPdf(SlabSurfaceClosure baked, bool shaped, SlabFrame lobeFrame, float2 alphas, float3 l, float3 v)
{
    const float anisotropic = SlabGgxBoundedReflectionPdf(alphas, SlabToLocal(lobeFrame, l), SlabToLocal(lobeFrame, v));
    const float share = MaterialsSamplingSpecularMixture(baked, shaped, v);
    if (!(share > 0.0f))
    {
        return anisotropic;
    }
    const SlabFrame frame = SlabMakeFrame(baked.normal);
    const float alpha = SlabRoughnessToAlpha(SlabClosureSlabRoughness(baked));
    return (1.0f - share) * anisotropic + share * SlabGgxBoundedReflectionPdf(alpha.xx, SlabToLocal(frame, l), SlabToLocal(frame, v));
}

float MaterialsSamplingPdf(MaterialsLightingSurface s, MaterialsSamplingLobes lobes, float3 l, float3 v)
{
    float pdf = 0.0f;
    [unroll]
    for (uint i = 0; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
    {
        const float ps = lobes.p[MATERIALS_SAMPLING_LOBES_PER_CLOSURE * i + SLAB_LOBE_SPECULAR];
        const float pd = lobes.p[MATERIALS_SAMPLING_LOBES_PER_CLOSURE * i + SLAB_LOBE_DIFFUSE];
#if SLAB_SURFACE_TRANSMISSION
        const float pt = lobes.p[MATERIALS_SAMPLING_LOBES_PER_CLOSURE * i + SLAB_LOBE_TRANSMISSION];
#else
        const float pt = 0.0f;
#endif
        if (ps + pd + pt <= 0.0f)
        {
            continue;
        }
        const SlabSurfaceClosure closure = MaterialsSamplingClosure(s, i);
        const SlabFrame frame = SlabMakeFrame(closure.normal);
        const float3 ll = SlabToLocal(frame, l);
        const float3 vl = SlabToLocal(frame, v);
        if (ps > 0.0f)
        {
            SlabFrame lobeFrame;
            float2 alphas;
            const bool shaped = MaterialsLightingClosureLobe(s, i, lobeFrame, alphas);
            [branch]
            if (closure.kind == SLAB_CLOSURE_KIND_SLAB)
            {
                pdf += ps * MaterialsSamplingSpecularPdf(closure, shaped, lobeFrame, alphas, l, v);
            }
            else
            {
                pdf += ps * SlabClosureKindPdfLocal(closure, ll, vl, SLAB_LOBE_SPECULAR);
            }
        }
        if (pd > 0.0f)
        {
            pdf += pd * SlabClosureKindPdfLocal(closure, ll, vl, SLAB_LOBE_DIFFUSE);
        }
#if SLAB_SURFACE_TRANSMISSION
        if (pt > 0.0f)
        {
            pdf += pt * SlabClosureKindPdfLocal(closure, ll, vl, SLAB_LOBE_TRANSMISSION);
        }
#endif
    }
    return pdf;
}

// u in [0, 1)^3: u.z picks the lobe, u.xy sample it.
bool MaterialsSamplingSample(MaterialsLightingSurface s, MaterialsSamplingLobes lobes, float3 v, float3 u, out float3 l)
{
    l = 0.0f.xxx;
    uint lobe = MATERIALS_SAMPLING_LOBES;
    uint lastNonZero = MATERIALS_SAMPLING_LOBES;
    float cumulative = 0.0f;
    [unroll]
    for (uint k = 0; k < MATERIALS_SAMPLING_LOBES; ++k)
    {
        cumulative += lobes.p[k];
        if (lobes.p[k] > 0.0f)
        {
            lastNonZero = k;
            if (lobe == MATERIALS_SAMPLING_LOBES && u.z < cumulative)
            {
                lobe = k;
            }
        }
    }
    // u.z rounded past the last boundary: the last lobe with probability.
    lobe = lobe == MATERIALS_SAMPLING_LOBES ? lastNonZero : lobe;
    if (lobe == MATERIALS_SAMPLING_LOBES)
    {
        return false;
    }
    SlabFrame lobeFrame;
    float2 alphas;
    const uint owner = lobe / MATERIALS_SAMPLING_LOBES_PER_CLOSURE;
    const uint part = lobe % MATERIALS_SAMPLING_LOBES_PER_CLOSURE;
    const bool shaped = MaterialsLightingClosureLobe(s, owner, lobeFrame, alphas);
    [branch]
    if (part == SLAB_LOBE_SPECULAR && MaterialsLightingClosureAt(s, owner).kind == SLAB_CLOSURE_KIND_SLAB)
    {
        // Where u.z falls inside the lobe's interval picks the Frame mixture's part.
        float before = 0.0f;
        float width = 0.0f;
        [unroll]
        for (uint j = 0; j < MATERIALS_SAMPLING_LOBES; ++j)
        {
            before += j < lobe ? lobes.p[j] : 0.0f;
            width = j == lobe ? lobes.p[j] : width;
        }
        const SlabSurfaceClosure baked = MaterialsSamplingClosureAt(s, owner);
        if (saturate((u.z - before) / max(width, 1.0e-30f)) < MaterialsSamplingSpecularMixture(baked, shaped, v))
        {
            lobeFrame = SlabMakeFrame(baked.normal);
            alphas = SlabRoughnessToAlpha(SlabClosureSlabRoughness(baked)).xx;
        }
        // A Slab closure's specular: bounded spherical caps of its lobe, a Frame extension's anisotropic lobe in its turned frame
        // (OP10.1).
        const float3 vl = SlabToLocal(lobeFrame, v);
        const float3 h = SlabSampleGgxVisibleNormalBounded(vl, alphas, u.xy);
        l = normalize(SlabToWorld(lobeFrame, h * (2.0f * dot(vl, h)) - vl));
        return all(isfinite(l));
    }
    const SlabSurfaceClosure closure = MaterialsSamplingClosureAt(s, owner);
    const SlabFrame frame = SlabMakeFrame(closure.normal);
    const float3 ll = SlabClosureKindSampleLocal(closure, SlabToLocal(frame, v), u.xy, part);
    l = normalize(SlabToWorld(frame, ll));
    return all(isfinite(l));
}

#endif // MATERIALS_SURFACE_SAMPLING_HLSLI
