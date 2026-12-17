#ifndef MATERIALS_SURFACE_SAMPLING_HLSLI
#define MATERIALS_SURFACE_SAMPLING_HLSLI

// Sampling the normal form's lighting (Materials_Cutover.md C7, OP5 stage 8): directions for a path tracer, over the surface
// MaterialsLightingPrepare builds (surfaceLighting.hlsli), for any number of closures.
//
// Each closure has two lobes, specular and diffuse. A lobe's probability is the luminance of the closure's directional albedo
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

#define MATERIALS_SAMPLING_LOBES (2 * MATERIALS_LIGHTING_MAX_CLOSURES)
#define MATERIALS_SAMPLING_LOBE_FLOOR 0.02f

struct MaterialsSamplingLobes
{
    float p[MATERIALS_SAMPLING_LOBES]; // closure i's specular at 2 i, its diffuse at 2 i + 1; they sum to 1, or all 0
};

// Closure i as the sampler sees it: with registered Fresnel or Frame kinds, the closure with those extensions baked
// (MaterialsLightingImageClosure; Materials_Cutover.md W126), so a lobe's probability follows the modified lobe's albedo and the
// specular lobe samples the visible normals of its matched roughness (a Frame extension's RMS roughness). The kinds' sampling is
// isotropic: an anisotropic lobe is sampled through its isotropic match, an unbiased estimate (the pdf is the one sampled) whose
// variance grows with the anisotropy. Without such kinds, the closure.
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
        const uint specular = 2u * i + SLAB_LOBE_SPECULAR;
        const uint diffuse = 2u * i + SLAB_LOBE_DIFFUSE;
        lobes.p[specular] = 0.0f;
        lobes.p[diffuse] = 0.0f;
        eligible[specular] = false;
        eligible[diffuse] = false;
        const SlabSurfaceClosure closure = MaterialsSamplingClosure(s, i);
        const float muV = dot(closure.normal, v);
        if (closure.weight <= 0.0f || muV <= 0.0f)
        {
            continue;
        }
        const SlabSurfaceResponse albedo = SlabClosureKindAlbedo(closure, muV);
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

float MaterialsSamplingPdf(MaterialsLightingSurface s, MaterialsSamplingLobes lobes, float3 l, float3 v)
{
    float pdf = 0.0f;
    [unroll]
    for (uint i = 0; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i)
    {
        const float ps = lobes.p[2u * i + SLAB_LOBE_SPECULAR];
        const float pd = lobes.p[2u * i + SLAB_LOBE_DIFFUSE];
        if (ps + pd <= 0.0f)
        {
            continue;
        }
        const SlabSurfaceClosure closure = MaterialsSamplingClosure(s, i);
        const SlabFrame frame = SlabMakeFrame(closure.normal);
        const float3 ll = SlabToLocal(frame, l);
        const float3 vl = SlabToLocal(frame, v);
        if (ps > 0.0f)
        {
            pdf += ps * SlabClosureKindPdfLocal(closure, ll, vl, SLAB_LOBE_SPECULAR);
        }
        if (pd > 0.0f)
        {
            pdf += pd * SlabClosureKindPdfLocal(closure, ll, vl, SLAB_LOBE_DIFFUSE);
        }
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
    const SlabSurfaceClosure closure = MaterialsSamplingClosureAt(s, lobe / 2u);
    const SlabFrame frame = SlabMakeFrame(closure.normal);
    const float3 ll = SlabClosureKindSampleLocal(closure, SlabToLocal(frame, v), u.xy, lobe % 2u);
    l = normalize(SlabToWorld(frame, ll));
    return all(isfinite(l));
}

#endif // MATERIALS_SURFACE_SAMPLING_HLSLI
