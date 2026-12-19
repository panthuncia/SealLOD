#ifndef SLAB_SURFACE_HLSLI
#define SLAB_SURFACE_HLSLI

// The shared closure lighting API (docs/material/Slab_Implementation_Plan.md P4.0): what every lighting path asks of an
// evaluated slab surface. The CPU twin is SlabCore's SlabSurfaceModel (SlabCore/SlabSurface.h), formula for formula and
// documented there; SlabSurfaceGpuTests compares the two on WARP over the same tables, and SlabSurfaceTests checks the CPU
// model against quadrature.
//
// World-space unit directions, L and V pointing away from the surface:
//   SlabSurfaceEvaluate(s, L, V)           f cos per closure normal, split diffuse/specular
//   SlabSurfaceDirectionalAlbedo(s, V)     closed-form hemispherical integral of Evaluate (guides, DLSS-RR albedos)
//   SlabSurfaceSample(s, V, u)             a direction from the lobe mixture, with the mixture's pdf and f cos / pdf
//   SlabSurfacePdf(s, L, V)                the mixture marginal
//   SlabSurfaceEmission(s, V)              emission under its cover's view throughput
//   SlabSurfaceMakeGuide / SlabSurfaceGuideImportance
//                                          the stochastic importance proxy; integrates to the surface's albedo
// A surface with covers must pass through SlabSurfaceResolveCovers once after it is built and before any of these: it
// computes each cover's interreflection from the closures beneath it (SlabCore/SlabCompose.h CoverInterreflection).
// The includer defines the table loaders (slabTables.hlsli).
//
// Closures and covers are of kinds (P5b, SlabCore/SlabKinds.h): a kind id and a payload of three float4 the kind interprets.
// A Distribution extension (the glint, registered ones) modulates one closure's specular D in Evaluate and nowhere else:
// albedos, the lobe mixture, Pdf and the guide stay the smooth lobe's, so Sample proposes from the smooth lobe and its value
// carries the modulation.
// This file owns what lies between kinds (the cover transfer, the lobe mixture, the guide) and reaches a kind only through
// slabKinds.hlsli's dispatch (SlabClosureKind*, SlabCoverKind*). Build closures and covers with the kinds' Make functions
// (SlabMakeSlabClosure, SlabMakeFuzzClosure, SlabMakeDielectricCover, SlabMakeFuzzCover). Covers nest (a fuzz over a coat):
// a closure names its innermost cover, a cover the one above it (parent), and a closure sees the product of their transfers.

#include "MaterialsShaders/include/slabTables.hlsli"
// The registry's limits alone (no kinds yet): whether some registered closure kind transmits.
#define SLAB_REGISTERED_KIND_LIMITS_ONLY
#include "MaterialsKinds/slabRegisteredKinds.hlsli"
#undef SLAB_REGISTERED_KIND_LIMITS_ONLY

#ifndef SLAB_SURFACE_MAX_CLOSURES
#define SLAB_SURFACE_MAX_CLOSURES 3
#endif
#ifndef SLAB_SURFACE_MAX_COVERS
#define SLAB_SURFACE_MAX_COVERS 2
#endif
#ifndef SLAB_SURFACE_MAX_EXTENSIONS
#define SLAB_SURFACE_MAX_EXTENSIONS 1
#endif
// Every closure kind has three lobes (OP10.4): the specular answers in the specular channel, the diffuse in the diffuse one, the
// transmission (l below the closure's horizon) in the transmission channel. The surface compiles the transmission lobe only when
// some kind can transmit (ClosureKindModel::Transmits: SLAB_BUILTIN_TRANSMITTING_CLOSURE_KIND_COUNT in slabKinds.hlsli, which is
// generated, plus the registered ones); without one it has two lobes per closure and its code is what it was before OP10.4. A
// sample's lobe index is numbered three per closure either way (SlabCore kLobesPerClosure).
#define SLAB_LOBE_SPECULAR 0u
#define SLAB_LOBE_DIFFUSE 1u
#define SLAB_LOBE_TRANSMISSION 2u
#define SLAB_LOBES_PER_CLOSURE_NUMBERED 3u
// The Slab kind transmits since OP10.5 (diffuse transmission; slabKinds.hlsli's SLAB_BUILTIN_TRANSMITTING_CLOSURE_KIND_COUNT is 1),
// so the lobe is compiled unless an includer that never meets a transmitting closure defines SLAB_SURFACE_TRANSMISSION 0 first
// (the simple class's lighting permutations: one Slab closure from the guide targets, which hold no transmission).
#ifndef SLAB_SURFACE_TRANSMISSION
#define SLAB_SURFACE_TRANSMISSION 1
#endif
#if SLAB_SURFACE_TRANSMISSION
#define SLAB_SURFACE_LOBES_PER_CLOSURE 3u
#else
#define SLAB_SURFACE_LOBES_PER_CLOSURE 2u
#endif
#define SLAB_SURFACE_MAX_LOBES (SLAB_SURFACE_LOBES_PER_CLOSURE * SLAB_SURFACE_MAX_CLOSURES)
#define SLAB_SURFACE_NO_COVER (-1)
// The lobe-selection floor: a lobe's probability is at least this fraction of the largest lobe's.
#define SLAB_SURFACE_LOBE_FLOOR 0.02f

struct SlabSurfaceClosure
{
    uint kind;              // SLAB_CLOSURE_KIND_*
    float4 p0;              // the kind's payload
    float4 p1;
    float4 p2;
    float3 normal;
    float weight;
    int cover;              // index into covers, or SLAB_SURFACE_NO_COVER
};

struct SlabSurfaceCover
{
    uint kind;              // SLAB_COVER_KIND_*
    float4 p0;              // the kind's payload
    float4 p1;
    float4 p2;
    float3 normal;
    float coverage;
    float weight;           // the Layer's area: the closures beneath sum to at most this
    int parent;             // the cover above this one, or SLAB_SURFACE_NO_COVER
    // Derived by SlabSurfaceResolveCovers: the interreflection g per lobe and for emission from below.
    float3 diffuseScale;
    float3 specularScale;
    float3 emissionScale;
};

// A closure extension (SlabCore SurfaceExtension): a factor on one closure's specular by its interface (Distribution: on D with
// mean 1; Fresnel: per channel, its F over the closure's; Frame: in the frame it turns, applied before the closure's local frame),
// so the closure's albedos, sampler and layering stay its own. Evaluate applies 1 + strength (S - 1). A surface holds at most SLAB_SURFACE_MAX_EXTENSIONS (extensionCount).
struct SlabSurfaceExtension
{
    uint kind;              // SLAB_EXTENSION_KIND_*
    float4 p0;              // the kind's payload
    float4 p1;
    float4 p2;
    uint closure;           // the closure whose specular it modulates
    float strength;         // in [0, 1]
};

struct SlabSurface
{
    SlabSurfaceClosure closures[SLAB_SURFACE_MAX_CLOSURES];
    uint closureCount;
    SlabSurfaceCover covers[SLAB_SURFACE_MAX_COVERS];
    uint coverCount;
    SlabSurfaceExtension extensions[SLAB_SURFACE_MAX_EXTENSIONS];
    uint extensionCount;    // a zeroed surface has none
    float3 emission;
    int emissionCover;
};

struct SlabSurfaceResponse
{
    float3 diffuse;
    float3 specular;
    float3 transmission; // OP10.4: l below the closure's horizon; every kind writes it (0 when it does not transmit)
};

// The medium beneath a closure (OP10.4, an Interior extension's; SlabCore SurfaceInterior): absorption and scattering per channel
// (1/m), the Henyey-Greenstein anisotropy g, thin-walled.
struct SlabSurfaceInterior
{
    float3 sigmaA;
    float3 sigmaS;
    float g;
    bool thinWalled;
    float4 diffuseTransmission; // OP10.5: the thin sheet's diffuse transmission albedo (rgb, t times its colour) and weight t
    float subsurface; // OP10.6: the SUBSURFACE weight w (the medium above is its random walk's; the diffuse albedo holds the fallback)
    // OP10.9: specular transmission (SPECULAR_TRANSMISSION): rgb t times its tint, w the weight t; the dispersion 20 / V_d; and
    // whether this interior is a volume (an INTERIOR that is not thin-walled), which makes the closure's specular transmission thick.
    float4 specularTransmission;
    float dispersion;
    bool hasVolume;
};

SlabSurfaceInterior SlabSurfaceInteriorNone()
{
    SlabSurfaceInterior m;
    m.sigmaA = 0.0f.xxx;
    m.sigmaS = 0.0f.xxx;
    m.g = 0.0f;
    m.thinWalled = false;
    m.diffuseTransmission = 0.0f.xxxx;
    m.subsurface = 0.0f;
    m.specularTransmission = 0.0f.xxxx;
    m.dispersion = 0.0f;
    m.hasVolume = false;
    return m;
}

// A Slab closure's diffuse transmission albedo in its payload's p2.w (OP10.5; SlabCore PackSlabTransmission): three 8-bit codes of
// sqrt(albedo), red low, as an integer-valued float (exact); 0 is none. Only lighting sets it (the fold below); storage never holds it.
float SlabPackTransmission(float3 albedo)
{
    const uint3 q = uint3(floor(sqrt(saturate(albedo)) * 255.0f + 0.5f));
    return float(q.x | (q.y << 8) | (q.z << 16));
}

float3 SlabUnpackTransmission(float packed)
{
    const uint code = packed > 0.0f ? uint(packed) : 0u;
    const float3 x = float3(float(code & 255u), float((code >> 8) & 255u), float((code >> 16) & 255u)) * (1.0f / 255.0f);
    return x * x;
}

// A Slab closure's specular transmission in p2.w (OP10.9; SlabCore PackSlabSpecularTransmission): -(1 + code), the code three 6-bit
// codes of sqrt(albedo) (red low), bit 18 thin-walled, bits 19-23 the dispersion in sixteenths. Negative, so diffuse transmission's
// positive codes and its unpacking never see it.
float SlabPackSpecularTransmission(float3 albedo, bool thin, float dispersion)
{
    const uint3 q = uint3(floor(sqrt(saturate(albedo)) * 63.0f + 0.5f));
    const uint d = uint(floor(clamp(dispersion, 0.0f, 31.0f / 16.0f) * 16.0f + 0.5f));
    const uint code = q.x | (q.y << 6) | (q.z << 12) | (thin ? 1u << 18 : 0u) | (d << 19);
    return -float(code + 1u);
}

struct SlabSpecularTransmission
{
    float3 albedo; // t times the tint; 0 when p2.w holds none
    bool thin;
    float dispersion;
};

SlabSpecularTransmission SlabUnpackSpecularTransmission(float packed)
{
    SlabSpecularTransmission st;
    const uint code = packed < 0.0f ? uint(-packed) - 1u : 0u;
    const float3 x = float3(float(code & 63u), float((code >> 6) & 63u), float((code >> 12) & 63u)) * (1.0f / 63.0f);
    st.albedo = packed < 0.0f ? x * x : 0.0f.xxx;
    st.thin = ((code >> 18) & 1u) != 0u;
    st.dispersion = float((code >> 19) & 31u) * (1.0f / 16.0f);
    return st;
}

// The path tracer's side of a thick closure's interface (OP10.9): true while its closest hit shades a back face of the closure's
// closed object, from inside, where a Slab closure with thick specular transmission is the bare dielectric interface at 1 / ior.
// g_SlabTransmissionWavelength: the path's wavelength (nm) once a dispersive refraction has chosen one (0 before; the IOR then is
// the d line's). Static per invocation: raster never sets them.
static bool g_SlabTransmissionInside = false;
static float g_SlabTransmissionWavelength = 0.0f;

// What lighting asks of a closure beyond its BSDF (ISlabClosureKind.Shape).
struct SlabClosureShape
{
    float roughness;      // the specular lobe's perceptual roughness, clamped: the guide's shape, the prefiltered level
    float3 diffuseColor;  // for multi-bounce diffuse AO
    float3 specularColor; // normal-incidence specular colour, for specular AO
};

SlabClosureShape SlabClosureShapeDefault()
{
    SlabClosureShape shape;
    shape.roughness = 1.0f;
    shape.diffuseColor = 0.0f.xxx;
    shape.specularColor = 0.0f.xxx;
    return shape;
}

// A cover's interreflection g (ISlabCoverKind.Interreflection).
struct SlabCoverScale
{
    float3 diffuse;
    float3 specular;
    float3 emission;
};

SlabCoverScale SlabCoverScaleIdentity()
{
    SlabCoverScale g;
    g.diffuse = 1.0f.xxx;
    g.specular = 1.0f.xxx;
    g.emission = 1.0f.xxx;
    return g;
}

struct SlabSurfaceSampleResult
{
    float3 l;
    float pdf;    // the mixture marginal at l
    float3 value; // Evaluate(l, V) total / pdf; zero when invalid
    uint lobe;    // 3 i + SLAB_LOBE_SPECULAR, _DIFFUSE or _TRANSMISSION: closure i's lobe (SLAB_LOBES_PER_CLOSURE_NUMBERED)
    bool valid;
};

struct SlabSurfaceGuideClosure
{
    float3 normal;
    float roughness;  // perceptual, clamped
    float3 diffuse;   // directional albedos at V, weight and cover included
    float3 specular;
    float inverseEss; // 1 / Ess(mu_v)
    float transmission; // OP10.5: the transmission albedo's luminance at V, view-side throughput included (Lambert below)
};

struct SlabSurfaceGuide
{
    SlabSurfaceGuideClosure closures[SLAB_SURFACE_MAX_CLOSURES];
    uint closureCount;
};

struct SlabSurfaceLobes
{
    float p[SLAB_SURFACE_MAX_LOBES];
};

struct SlabFrame
{
    float3 t;
    float3 b;
    float3 n;
};

float SlabLuminance(float3 c)
{
    return dot(c, float3(0.2126f, 0.7152f, 0.0722f));
}

// Duff et al. 2017, "Building an Orthonormal Basis, Revisited".
SlabFrame SlabMakeFrame(float3 n)
{
    const float s = n.z >= 0.0f ? 1.0f : -1.0f;
    const float a = -1.0f / (s + n.z);
    const float b = n.x * n.y * a;
    SlabFrame f;
    f.t = float3(1.0f + s * n.x * n.x * a, s * b, -s * n.x);
    f.b = float3(b, s + n.y * n.y * a, -n.y);
    f.n = n;
    return f;
}

float3 SlabToLocal(SlabFrame f, float3 d)
{
    return float3(dot(d, f.t), dot(d, f.b), dot(d, f.n));
}

float3 SlabToWorld(SlabFrame f, float3 d)
{
    return f.t * d.x + f.b * d.y + f.n * d.z;
}

float3 SlabSampleCosine(float2 u)
{
    const float r = sqrt(u.x);
    const float phi = 2.0f * SLAB_PI * u.y;
    return float3(r * cos(phi), r * sin(phi), sqrt(max(0.0f, 1.0f - u.x)));
}

// Heitz 2018, "Sampling the GGX Distribution of Visible Normals", listing 1 (SlabCore SampleGgxVisibleNormal): the Slab kind's
// SampleLocal, whose fixed-point albedo quadratures are this mapping's.
float3 SlabSampleGgxVisibleNormal(float3 v, float alpha, float2 u)
{
    const float3 vh = normalize(float3(alpha * v.x, alpha * v.y, v.z));
    const float lensq = vh.x * vh.x + vh.y * vh.y;
    const float3 t1 = lensq > 0.0f ? float3(-vh.y, vh.x, 0.0f) * rsqrt(lensq) : float3(1.0f, 0.0f, 0.0f);
    const float3 t2 = cross(vh, t1);
    const float r = sqrt(u.x);
    const float phi = 2.0f * SLAB_PI * u.y;
    const float p1 = r * cos(phi);
    float p2 = r * sin(phi);
    const float s = 0.5f * (1.0f + vh.z);
    p2 = (1.0f - s) * sqrt(max(0.0f, 1.0f - p1 * p1)) + s * p2;
    const float3 nh = t1 * p1 + t2 * p2 + vh * sqrt(max(0.0f, 1.0f - p1 * p1 - p2 * p2));
    return normalize(float3(alpha * nh.x, alpha * nh.y, max(0.0f, nh.z)));
}

// The visible-normal GGX reflection density of l for view v (local frame).
float SlabGgxReflectionPdf(float alpha, float3 l, float3 v)
{
    if (v.z <= 0.0f)
    {
        return 0.0f;
    }
    const float3 sum = l + v;
    const float len = length(sum);
    if (len <= 1.0e-12f)
    {
        return 0.0f;
    }
    const float3 h = sum / len;
    if (dot(v, h) <= 0.0f || h.z <= 0.0f)
    {
        return 0.0f;
    }
    const float g1 = 1.0f / (1.0f + SlabSmithLambda(alpha, v.z));
    return g1 * SlabGgxD(alpha, h) / (4.0f * v.z);
}

// The bound's k (Tokuyoshi and Eto 2024, eq. 5): the spherical cap's lower end at -k vs.z instead of -vs.z (SlabCore
// BoundedVndfK). Its anisotropic form takes the smaller alpha.
float SlabBoundedVndfK(float2 alphas, float3 v)
{
    const float a = saturate(min(alphas.x, alphas.y));
    const float s = 1.0f + length(v.xy);
    const float a2 = a * a;
    const float s2 = s * s;
    return (1.0f - a2) * s2 / (s2 + a2 * v.z * v.z);
}

// The surfaces' sampler of a Slab closure's specular (OP10.1, SlabCore SampleGgxVisibleNormalBounded): visible normals of the anisotropic GGX
// (alphas along the local x and y) by spherical caps (Dupuy and Benyoub 2023, listing 3; Heitz 2018's density) with
// Tokuyoshi and Eto 2024's bounded cap for a view above the horizon. An isotropic lobe passes alpha.xx.
float3 SlabSampleGgxVisibleNormalBounded(float3 v, float2 alphas, float2 u)
{
    const float3 vs = normalize(float3(alphas * v.xy, v.z));
    const float b = v.z > 0.0f ? SlabBoundedVndfK(alphas, v) * vs.z : vs.z;
    const float phi = 2.0f * SLAB_PI * u.y;
    const float z = (1.0f - u.x) * (1.0f + b) - b;
    const float sinTheta = sqrt(saturate(1.0f - z * z));
    const float3 c = float3(sinTheta * cos(phi), sinTheta * sin(phi), z) + vs;
    return normalize(float3(alphas * c.xy, max(0.0f, c.z)));
}

// Its reflection density of l for view v (local frame; SlabCore GgxBoundedReflectionPdf).
float SlabGgxBoundedReflectionPdf(float2 alphas, float3 l, float3 v)
{
    if (v.z <= 0.0f)
    {
        return 0.0f;
    }
    const float3 sum = l + v;
    const float len = length(sum);
    if (len <= 1.0e-12f)
    {
        return 0.0f;
    }
    const float3 h = sum / len;
    if (dot(v, h) <= 0.0f || h.z <= 0.0f)
    {
        return 0.0f;
    }
    const float2 xy = h.xy / alphas;
    const float q = dot(xy, xy) + h.z * h.z;
    const float d = 1.0f / (SLAB_PI * alphas.x * alphas.y * q * q);
    // Only half vectors the bounded cap draws: in the stretched space, the cap point o = 2 (m . vs) m - vs of h's direction m lies
    // at o.z >= -k vs.z.
    const float3 vs = normalize(float3(alphas * v.xy, v.z));
    const float3 m = normalize(float3(h.xy / alphas, h.z));
    const float k = SlabBoundedVndfK(alphas, v);
    if (2.0f * dot(m, vs) * m.z - vs.z < -k * vs.z)
    {
        return 0.0f;
    }
    const float t = length(float3(alphas * v.xy, v.z));
    return d / (2.0f * (k * v.z + t));
}

// The index of refraction whose normal-incidence Fresnel is f0, with f0 capped below 1.
float SlabF0ToIorCapped(float f0)
{
    const float s = sqrt(clamp(f0, 0.0f, 0.998f));
    return (1.0f + s) / (1.0f - s);
}

#include "MaterialsShaders/include/slabKinds.hlsli"

// Whether an extension interface shapes its closure's specular lobe (Fresnel, Frame): what a closure bakes and what makes it
// typed. Distribution keeps the smooth lobe; Interior (OP10.4) describes the medium beneath and lighting skips it.
bool SlabExtensionInterfaceShapesSpecular(uint face)
{
    return face == SLAB_EXTENSION_INTERFACE_FRESNEL || face == SLAB_EXTENSION_INTERFACE_FRAME;
}

// Each cover's interreflection g from the closures beneath it, by its kind (SlabCore SlabCompose.h CoverInterreflection
// for the Dielectric kind, which derives it). A cover sees each closure beneath it by its area within the cover's Layer,
// through the mean round trip of the covers between them, without their interreflection (SlabCore
// ResolveCoverInterreflection).
// A Slab closure with diffuse transmission folded in (OP10.5; SlabCore FoldDiffuseTransmission): `transmission` is its Interior
// extensions' diffuse transmission at their strengths (albedo rgb, weight w); the diffuse albedo times 1 - w, the albedo packed in
// p2.w. Other kinds, and a closure without one, as they are.
SlabSurfaceClosure SlabFoldDiffuseTransmission(SlabSurfaceClosure c, float4 transmission)
{
    if (c.kind != SLAB_CLOSURE_KIND_SLAB || !(transmission.w > 0.0f || any(transmission.rgb > 0.0f)))
    {
        return c;
    }
    c.p0.rgb *= 1.0f - saturate(transmission.w);
    c.p2.w = SlabPackTransmission(transmission.rgb);
    return c;
}

// OP10.9 (SlabCore FoldSpecularTransmission): specular transmission (albedo rgb, weight w) folded the same way, thin-walled unless
// the closure's interiors give it a volume; it takes the place of diffuse transmission (W228).
SlabSurfaceClosure SlabFoldSpecularTransmission(SlabSurfaceClosure c, float4 transmission, bool thin, float dispersion)
{
    if (c.kind != SLAB_CLOSURE_KIND_SLAB || !(transmission.w > 0.0f || any(transmission.rgb > 0.0f)))
    {
        return c;
    }
    c.p0.rgb *= 1.0f - saturate(transmission.w);
    c.p2.w = SlabPackSpecularTransmission(transmission.rgb, thin, dispersion);
    return c;
}

// Every closure's Interior extensions folded in (SlabCore SlabSurfaceModel's FoldInteriors); SlabSurfaceResolveCovers runs it first.
void SlabSurfaceFoldInteriors(inout SlabSurface s)
{
    [unroll]
    for (uint i = 0; i < SLAB_SURFACE_MAX_CLOSURES; ++i)
    {
        float4 transmission = 0.0f.xxxx;
        float4 specular = 0.0f.xxxx;
        float dispersion = 0.0f;
        bool volume = false;
        [unroll]
        for (uint k = 0; k < SLAB_SURFACE_MAX_EXTENSIONS; ++k)
        {
            const SlabSurfaceExtension e = s.extensions[k];
            if (k < s.extensionCount && e.closure == i && SlabExtensionKindInterface(e.kind) == SLAB_EXTENSION_INTERFACE_INTERIOR)
            {
                const SlabSurfaceInterior m = SlabExtensionKindInterior(e);
                transmission += m.diffuseTransmission * saturate(e.strength);
                specular += m.specularTransmission * saturate(e.strength);
                dispersion = max(dispersion, m.dispersion);
                volume = volume || m.hasVolume;
            }
        }
        if (i < s.closureCount)
        {
            // An if, not ?: (struct operands need HLSL 2021).
            if (specular.w > 0.0f || any(specular.rgb > 0.0f))
            {
                s.closures[i] = SlabFoldSpecularTransmission(s.closures[i], specular, !volume, dispersion);
            }
            else
            {
                s.closures[i] = SlabFoldDiffuseTransmission(s.closures[i], transmission);
            }
        }
    }
}

void SlabSurfaceResolveCovers(inout SlabSurface s)
{
    SlabSurfaceFoldInteriors(s);
    float3 belowDiffuse[SLAB_SURFACE_MAX_COVERS];
    float3 belowSpecular[SLAB_SURFACE_MAX_COVERS];
    [unroll]
    for (uint k = 0; k < SLAB_SURFACE_MAX_COVERS; ++k)
    {
        belowDiffuse[k] = 0.0f.xxx;
        belowSpecular[k] = 0.0f.xxx;
    }
    [unroll]
    for (uint i = 0; i < SLAB_SURFACE_MAX_CLOSURES; ++i)
    {
        if (i >= s.closureCount || s.closures[i].cover == SLAB_SURFACE_NO_COVER)
        {
            continue;
        }
        const SlabSurfaceResponse a = SlabClosureKindAverageAlbedo(s.closures[i]);
        float3 deeper = 1.0f.xxx;
        int c = s.closures[i].cover;
        [unroll]
        for (uint step = 0; step < SLAB_SURFACE_MAX_COVERS; ++step)
        {
            if (c == SLAB_SURFACE_NO_COVER)
            {
                break;
            }
            const SlabSurfaceCover cover = s.covers[c];
            const float3 share = deeper * (s.closures[i].weight / max(cover.weight, 1.0e-30f));
            belowDiffuse[c] += a.diffuse * share;
            belowSpecular[c] += a.specular * share;
            deeper *= (1.0f - cover.coverage) + SlabCoverKindMeanRoundTrip(cover) * cover.coverage;
            c = cover.parent;
        }
    }
    [unroll]
    for (uint j = 0; j < SLAB_SURFACE_MAX_COVERS; ++j)
    {
        if (j >= s.coverCount)
        {
            break;
        }
        const SlabCoverScale g = SlabCoverKindInterreflection(s.covers[j], belowDiffuse[j], belowSpecular[j]);
        s.covers[j].diffuseScale = g.diffuse;
        s.covers[j].specularScale = g.specular;
        s.covers[j].emissionScale = g.emission;
    }
}

// The product over a closure's covers of ((1 - C) + C tau(n_c . L) tau(n_c . V) g) for one lobe's g.
float3 SlabSurfaceCoverChain(SlabSurface s, int cover, float3 l, float3 v, bool diffuse)
{
    float3 product = 1.0f.xxx;
    int k = cover;
    [loop]
    for (uint step = 0; step < SLAB_SURFACE_MAX_COVERS; ++step)
    {
        if (k == SLAB_SURFACE_NO_COVER)
        {
            break;
        }
        const SlabSurfaceCover c = s.covers[k];
        const float3 through = SlabCoverKindTransmission(c, dot(c.normal, l)) * SlabCoverKindTransmission(c, dot(c.normal, v)) * c.coverage;
        product *= (1.0f - c.coverage) + through * (diffuse ? c.diffuseScale : c.specularScale);
        k = c.parent;
    }
    return product;
}

// The transfer a closure sees for one light and view, per lobe: its weight times its covers' product.
SlabSurfaceResponse SlabSurfaceClosureTransfer(SlabSurface s, SlabSurfaceClosure closure, float3 l, float3 v)
{
    SlabSurfaceResponse transfer;
    transfer.diffuse = closure.weight.xxx;
    transfer.specular = closure.weight.xxx;
    transfer.transmission = 0.0f.xxx;
    if (closure.cover != SLAB_SURFACE_NO_COVER)
    {
        transfer.diffuse *= SlabSurfaceCoverChain(s, closure.cover, l, v, true);
        transfer.specular *= SlabSurfaceCoverChain(s, closure.cover, l, v, false);
    }
    return transfer;
}

// The covers' product for one lobe averaged over a 3 x 3 grid of the kind's own sampler for it, each direction weighted by
// its f cos / pdf (SlabCore kSurfaceAlbedoTransferPoints); the plain mean where no direction sees the lobe.
float3 SlabSurfaceLobeThroughput(SlabSurface s, SlabSurfaceClosure closure, SlabFrame frame, float3 vl, float3 v, uint lobe)
{
    float3 sum = 0.0f.xxx;
    float3 weights = 0.0f.xxx;
    float3 plain = 0.0f.xxx;
    // A loop, not unrolled: nine samples of every kind's sampler, BSDF and the cover chain would multiply the code.
    [loop]
    for (uint k = 0; k < 9u; ++k)
    {
        const float2 u = (float2(k % 3u, k / 3u) * 2.0f + 1.0f) / 6.0f;
        const float3 ll = SlabClosureKindSampleLocal(closure, vl, u, lobe);
        const float3 product = SlabSurfaceCoverChain(s, closure.cover, SlabToWorld(frame, ll), v, lobe == SLAB_LOBE_DIFFUSE);
        const float pdf = SlabClosureKindPdfLocal(closure, ll, vl, lobe);
        float3 weight = 0.0f.xxx;
        if (ll.z > 0.0f && pdf > 0.0f)
        {
            const SlabSurfaceResponse f = SlabClosureKindEvaluateLocal(closure, ll, vl);
            weight = (lobe == SLAB_LOBE_DIFFUSE ? f.diffuse : f.specular) * (ll.z / pdf);
        }
        sum += product * weight;
        weights += weight;
        plain += product;
    }
    return float3(weights.x > 0.0f ? sum.x / weights.x : plain.x / 9.0f, weights.y > 0.0f ? sum.y / weights.y : plain.y / 9.0f,
        weights.z > 0.0f ? sum.z / weights.z : plain.z / 9.0f);
}

// The transfer DirectionalAlbedo and MakeGuide apply to each lobe.
// The transfer of a closure's transmission (OP10.4; SlabCore TransmissionThroughput): its weight times, over its covers,
// (1 - C) + C tau(V).
float3 SlabSurfaceTransmissionThroughput(SlabSurface s, SlabSurfaceClosure closure, float3 v)
{
    float3 through = closure.weight.xxx;
    int k = closure.cover;
    [unroll]
    for (uint depth = 0; depth < SLAB_SURFACE_MAX_COVERS; ++depth)
    {
        if (k == SLAB_SURFACE_NO_COVER)
        {
            break;
        }
        const SlabSurfaceCover c = s.covers[k];
        through *= (1.0f - c.coverage) + SlabCoverKindTransmission(c, dot(c.normal, v)) * c.coverage;
        k = c.parent;
    }
    return through;
}

SlabSurfaceResponse SlabSurfaceAlbedoThroughput(SlabSurface s, SlabSurfaceClosure closure, float3 v)
{
    SlabSurfaceResponse through;
    through.diffuse = closure.weight.xxx;
    through.specular = closure.weight.xxx;
    through.transmission = closure.weight.xxx;
    if (closure.cover == SLAB_SURFACE_NO_COVER)
    {
        return through;
    }
    const SlabFrame frame = SlabMakeFrame(closure.normal);
    const float3 vl = SlabToLocal(frame, v);
    through.specular *= SlabSurfaceLobeThroughput(s, closure, frame, vl, v, SLAB_LOBE_SPECULAR);
    through.diffuse *= SlabSurfaceLobeThroughput(s, closure, frame, vl, v, SLAB_LOBE_DIFFUSE);
    return through;
}

// A Fresnel extension's factor filtered over the reflected lobe's spread of l . h (OP10.1; SlabCore FilteredFresnelFactor): the
// thin film's mirror-direction factor oversaturated rough iridescent surfaces in image-based light (W157). The factor at the
// mirror direction (l . h = muV) and at half vectors tilted by atan(alpha) in and across the plane of incidence, weights 1/3, 1/6,
// 1/6 and 1/3. Image-based light's albedo and path tracing's lobe choice take it; a light's evaluation takes its own l . h.
float3 SlabFilteredFresnelFactor(SlabSurfaceExtension e, float3 f0, float3 f90, float muV, float alpha)
{
    const float thetaV = acos(saturate(muV));
    const float thetaS = atan(alpha);
    float3 f = SlabExtensionKindFresnelFactor(e, f0, f90, saturate(muV)) * (1.0f / 3.0f);
    f += SlabExtensionKindFresnelFactor(e, f0, f90, saturate(cos(thetaV - thetaS))) * (1.0f / 6.0f);
    f += SlabExtensionKindFresnelFactor(e, f0, f90, saturate(cos(thetaV + thetaS))) * (1.0f / 6.0f);
    f += SlabExtensionKindFresnelFactor(e, f0, f90, saturate(muV * cos(thetaS))) * (1.0f / 3.0f);
    return f;
}

// Closure i with its Fresnel and Frame extensions baked by each kind's Bake, in order (a Slab closure; others as they are):
// what lighting takes the compensation lobe and the diffuse from, and what sampling samples
// (surfaceLighting.hlsli MaterialsLightingImageClosure, surfaceSampling.hlsli MaterialsSamplingClosure).
SlabSurfaceClosure SlabSurfaceBakedClosure(SlabSurface s, uint i)
{
    SlabSurfaceClosure closure = s.closures[i];
    if (closure.kind != SLAB_CLOSURE_KIND_SLAB)
    {
        return closure;
    }
    [unroll]
    for (uint e = 0; e < SLAB_SURFACE_MAX_EXTENSIONS; ++e)
    {
        [branch]
        if (e < s.extensionCount && s.extensions[e].closure == i && SlabExtensionInterfaceShapesSpecular(SlabExtensionKindInterface(s.extensions[e].kind)))
        {
            closure = SlabExtensionKindBake(s.extensions[e], s.extensions[e].strength, closure);
        }
    }
    return closure;
}

// Closure i's specular lobe as its Frame extension shapes it (OP10.1; SlabCore SlabSurfaceModel::SpecularLobe,
// surfaceLighting.hlsli MaterialsLightingClosureLobe): the turned frame and the GGX alphas along its t and b.
bool SlabSurfaceSpecularLobe(SlabSurface s, uint i, out SlabFrame frame, out float2 alphas)
{
    const SlabSurfaceClosure closure = s.closures[i];
    frame = SlabMakeFrame(closure.normal);
    const float alpha = SlabRoughnessToAlpha(SlabClosureKindShape(closure).roughness);
    alphas = alpha.xx;
    bool shaped = false;
    if (closure.kind != SLAB_CLOSURE_KIND_SLAB)
    {
        return false;
    }
    [unroll]
    for (uint e = 0; e < SLAB_SURFACE_MAX_EXTENSIONS; ++e)
    {
        [branch]
        if (e < s.extensionCount && s.extensions[e].closure == i && SlabExtensionKindInterface(s.extensions[e].kind) == SLAB_EXTENSION_INTERFACE_FRAME)
        {
            frame = SlabExtensionKindTangentFrame(s.extensions[e], frame);
            alphas = alpha + saturate(s.extensions[e].strength) * (SlabExtensionKindLobeAlphas(s.extensions[e], alpha) - alpha);
            shaped = true;
        }
    }
    return shaped;
}

// A Frame lobe's isotropic share in its specular sampler (SlabCore kSurfaceSpecularMixtureMin, ...Max).
#define SLAB_SURFACE_SPECULAR_MIXTURE_MIN 0.1f
#define SLAB_SURFACE_SPECULAR_MIXTURE_MAX 0.5f

// SlabCore SlabSurfaceModel::SpecularMixture: 1 - Ess of the baked roughness at the view, clamped; 0 without a Frame extension.
float SlabSurfaceSpecularMixture(SlabSurface s, uint i, float3 v)
{
    SlabFrame frame;
    float2 alphas;
    if (!SlabSurfaceSpecularLobe(s, i, frame, alphas))
    {
        return 0.0f;
    }
    const SlabSurfaceClosure baked = SlabSurfaceBakedClosure(s, i);
    const SlabGgxAlbedo ggx = SlabLookupGgx(SlabClosureSlabRoughness(baked), dot(baked.normal, v));
    return clamp(1.0f - (ggx.a + ggx.b), SLAB_SURFACE_SPECULAR_MIXTURE_MIN, SLAB_SURFACE_SPECULAR_MIXTURE_MAX);
}

// SlabCore SlabSurfaceModel::SpecularPdf: a Slab closure's specular density as SlabSurfaceSample draws it.
float SlabSurfaceSpecularPdf(SlabSurface s, uint i, float3 l, float3 v)
{
    SlabFrame lobeFrame;
    float2 alphas;
    SlabSurfaceSpecularLobe(s, i, lobeFrame, alphas);
    const float anisotropic = SlabGgxBoundedReflectionPdf(alphas, SlabToLocal(lobeFrame, l), SlabToLocal(lobeFrame, v));
    const float share = SlabSurfaceSpecularMixture(s, i, v);
    if (!(share > 0.0f))
    {
        return anisotropic;
    }
    const SlabSurfaceClosure baked = SlabSurfaceBakedClosure(s, i);
    const SlabFrame frame = SlabMakeFrame(baked.normal);
    const float alpha = SlabRoughnessToAlpha(SlabClosureSlabRoughness(baked));
    return (1.0f - share) * anisotropic + share * SlabGgxBoundedReflectionPdf(alpha.xx, SlabToLocal(frame, l), SlabToLocal(frame, v));
}

// Closure i's albedo at muV as the lobe choice takes it (SlabCore SlabSurfaceModel::LobeAlbedo): the baked closure's, with a Slab
// closure's single-scattering albedo from its own F0 and F90 times its Fresnel extensions' filtered factors.
SlabSurfaceResponse SlabSurfaceLobeAlbedo(SlabSurface s, uint i, float muV)
{
    const SlabSurfaceClosure baked = SlabSurfaceBakedClosure(s, i);
    SlabSurfaceResponse a = SlabClosureKindAlbedo(baked, muV);
    if (s.closures[i].kind != SLAB_CLOSURE_KIND_SLAB || muV <= 0.0f)
    {
        return a;
    }
    const SlabClosure own = SlabClosureSlabParameters(s.closures[i]);
    const SlabClosure p = SlabClosureSlabParameters(baked);
    const float roughness = SlabClosureSlabRoughness(baked);
    const float alpha = SlabRoughnessToAlpha(roughness);
    float3 factor = 1.0f.xxx;
    bool fresnel = false;
    [unroll]
    for (uint e = 0; e < SLAB_SURFACE_MAX_EXTENSIONS; ++e)
    {
        [branch]
        if (e < s.extensionCount && s.extensions[e].closure == i && SlabExtensionKindInterface(s.extensions[e].kind) == SLAB_EXTENSION_INTERFACE_FRESNEL)
        {
            factor *= 1.0f + s.extensions[e].strength * (SlabFilteredFresnelFactor(s.extensions[e], own.f0, own.f90, muV, alpha) - 1.0f);
            fresnel = true;
        }
    }
    if (fresnel)
    {
        const SlabGgxAlbedo ggx = SlabLookupGgx(roughness, muV);
        a.specular = (own.f0 * ggx.a + own.f90 * ggx.b) * factor + SlabMultipleScatteringFresnel(p.f0, p.f90, SlabLookupGgxAverage(roughness)) * max(ggx.complement, 0.0f);
    }
    return a;
}

SlabSurfaceResponse SlabSurfaceEvaluate(SlabSurface s, float3 l, float3 v)
{
    SlabSurfaceResponse sum;
    sum.diffuse = 0.0f.xxx;
    sum.specular = 0.0f.xxx;
    sum.transmission = 0.0f.xxx;
    [unroll]
    for (uint i = 0; i < SLAB_SURFACE_MAX_CLOSURES; ++i)
    {
        if (i >= s.closureCount)
        {
            break;
        }
        const SlabSurfaceClosure closure = s.closures[i];
        // A Frame extension turns the closure's frame before anything reads directions in it (OP9.5b).
        SlabFrame frame = SlabMakeFrame(closure.normal);
        [unroll]
        for (uint f = 0; f < SLAB_SURFACE_MAX_EXTENSIONS; ++f)
        {
            [branch]
            if (f < s.extensionCount && s.extensions[f].closure == i && SlabExtensionKindInterface(s.extensions[f].kind) == SLAB_EXTENSION_INTERFACE_FRAME)
            {
                frame = SlabExtensionKindTangentFrame(s.extensions[f], frame);
            }
        }
        const float3 ll = SlabToLocal(frame, l);
        const float3 vl = SlabToLocal(frame, v);
#if SLAB_SURFACE_TRANSMISSION
        // Below the closure's horizon: its transmission lobe (OP10.4; SlabCore Evaluate), leaving through its covers toward V.
        [branch]
        if (ll.z < 0.0f && vl.z > 0.0f)
        {
            const SlabSurfaceResponse t = SlabClosureKindEvaluateLocal(closure, ll, vl);
            sum.transmission += t.transmission * SlabSurfaceTransmissionThroughput(s, closure, v) * (-ll.z);
            continue;
        }
#endif
        if (ll.z <= 0.0f || vl.z <= 0.0f)
        {
            continue;
        }
        float3 factor = 1.0f.xxx;
        bool typed = false;
        [unroll]
        for (uint e = 0; e < SLAB_SURFACE_MAX_EXTENSIONS; ++e)
        {
            // An Interior extension describes the medium beneath, not the reflection (OP10.4).
            [branch]
            if (e < s.extensionCount && s.extensions[e].closure == i && SlabExtensionKindInterface(s.extensions[e].kind) != SLAB_EXTENSION_INTERFACE_INTERIOR)
            {
                // Each interface's factor on the specular (surfaceLighting.hlsli MaterialsLightingExtension's rule).
                const SlabClosureShape shape = SlabClosureKindShape(closure);
                const float alpha = shape.roughness * shape.roughness;
                const float3 h = normalize(ll + vl);
                const uint face = SlabExtensionKindInterface(s.extensions[e].kind);
                float3 m;
                if (face == SLAB_EXTENSION_INTERFACE_FRESNEL)
                {
                    const float3 f90 = closure.kind == SLAB_CLOSURE_KIND_SLAB ? closure.p2.rgb : 1.0f.xxx;
                    m = SlabExtensionKindFresnelFactor(s.extensions[e], shape.specularColor, f90, saturate(dot(ll, h)));
                }
                else if (face == SLAB_EXTENSION_INTERFACE_FRAME)
                {
                    m = SlabExtensionKindFrameModulation(s.extensions[e], alpha, ll, vl).xxx;
                }
                else
                {
                    m = SlabExtensionKindModulation(s.extensions[e], alpha, h, frame).xxx;
                }
                factor *= 1.0f + s.extensions[e].strength * (m - 1.0f);
                typed = typed || face != SLAB_EXTENSION_INTERFACE_DISTRIBUTION;
            }
        }
        // A Slab closure with a Fresnel or Frame extension: the factor on its single-scattering lobe, the compensation lobe and the
        // diffuse from its baked closure; else the factor on its whole specular.
        SlabSurfaceResponse r;
        if (typed && closure.kind == SLAB_CLOSURE_KIND_SLAB)
        {
            r = SlabClosureSlabEvaluateExtended(closure, SlabSurfaceBakedClosure(s, i), ll, vl, factor);
        }
        else
        {
            r = SlabClosureKindEvaluateLocal(closure, ll, vl);
            r.specular *= factor;
        }
        const SlabSurfaceResponse transfer = SlabSurfaceClosureTransfer(s, closure, l, v);
        sum.diffuse += r.diffuse * transfer.diffuse * ll.z;
        sum.specular += r.specular * transfer.specular * ll.z;
    }
    return sum;
}

SlabSurfaceResponse SlabSurfaceDirectionalAlbedo(SlabSurface s, float3 v)
{
    SlabSurfaceResponse sum;
    sum.diffuse = 0.0f.xxx;
    sum.specular = 0.0f.xxx;
    sum.transmission = 0.0f.xxx;
    [unroll]
    for (uint i = 0; i < SLAB_SURFACE_MAX_CLOSURES; ++i)
    {
        if (i >= s.closureCount)
        {
            break;
        }
        const SlabSurfaceClosure closure = s.closures[i];
        const float muV = dot(closure.normal, v);
        if (muV <= 0.0f)
        {
            continue;
        }
        const SlabSurfaceResponse a = SlabClosureKindAlbedo(closure, muV);
        const SlabSurfaceResponse through = SlabSurfaceAlbedoThroughput(s, closure, v);
        sum.diffuse += a.diffuse * through.diffuse;
        sum.specular += a.specular * through.specular;
#if SLAB_SURFACE_TRANSMISSION
        sum.transmission += a.transmission * SlabSurfaceTransmissionThroughput(s, closure, v);
#endif
    }
    return sum;
}

// Lobe probabilities for Sample and Pdf, SLAB_SURFACE_LOBES_PER_CLOSURE per closure: the albedo's luminance, floored at
// SLAB_SURFACE_LOBE_FLOOR of the largest, normalized; zero for a lobe its kind calls ineligible and for a closure V cannot see.
SlabSurfaceLobes SlabSurfaceLobeProbabilities(SlabSurface s, float3 v)
{
    SlabSurfaceLobes lobes;
    bool eligible[SLAB_SURFACE_MAX_LOBES];
    float largest = 0.0f;
    [unroll]
    for (uint i = 0; i < SLAB_SURFACE_MAX_CLOSURES; ++i)
    {
        const uint specular = SLAB_SURFACE_LOBES_PER_CLOSURE * i + SLAB_LOBE_SPECULAR;
        const uint diffuse = SLAB_SURFACE_LOBES_PER_CLOSURE * i + SLAB_LOBE_DIFFUSE;
        lobes.p[specular] = 0.0f;
        lobes.p[diffuse] = 0.0f;
        eligible[specular] = false;
        eligible[diffuse] = false;
#if SLAB_SURFACE_TRANSMISSION
        const uint transmission = SLAB_SURFACE_LOBES_PER_CLOSURE * i + SLAB_LOBE_TRANSMISSION;
        lobes.p[transmission] = 0.0f;
        eligible[transmission] = false;
#endif
        if (i >= s.closureCount)
        {
            continue;
        }
        const SlabSurfaceClosure closure = SlabSurfaceBakedClosure(s, i);
        const float muV = dot(closure.normal, v);
        if (muV <= 0.0f || closure.weight <= 0.0f)
        {
            continue;
        }
        const SlabSurfaceResponse a = SlabSurfaceLobeAlbedo(s, i, muV);
        eligible[specular] = SlabClosureKindLobeEligible(closure, SLAB_LOBE_SPECULAR);
        eligible[diffuse] = SlabClosureKindLobeEligible(closure, SLAB_LOBE_DIFFUSE);
        lobes.p[specular] = eligible[specular] ? closure.weight * SlabLuminance(a.specular) : 0.0f;
        lobes.p[diffuse] = eligible[diffuse] ? closure.weight * SlabLuminance(a.diffuse) : 0.0f;
        largest = max(largest, max(lobes.p[specular], lobes.p[diffuse]));
#if SLAB_SURFACE_TRANSMISSION
        eligible[transmission] = SlabClosureKindLobeEligible(closure, SLAB_LOBE_TRANSMISSION);
        lobes.p[transmission] = eligible[transmission] ? closure.weight * SlabLuminance(a.transmission) : 0.0f;
        largest = max(largest, lobes.p[transmission]);
#endif
    }
    float total = 0.0f;
    [unroll]
    for (uint k = 0; k < SLAB_SURFACE_MAX_LOBES; ++k)
    {
        if (eligible[k])
        {
            lobes.p[k] = max(lobes.p[k], SLAB_SURFACE_LOBE_FLOOR * largest);
        }
        total += lobes.p[k];
    }
    const float inverse = total > 0.0f ? 1.0f / total : 0.0f;
    [unroll]
    for (uint j = 0; j < SLAB_SURFACE_MAX_LOBES; ++j)
    {
        lobes.p[j] *= inverse;
    }
    return lobes;
}

float SlabSurfacePdfWithLobes(SlabSurface s, SlabSurfaceLobes lobes, float3 l, float3 v)
{
    float pdf = 0.0f;
    [unroll]
    for (uint i = 0; i < SLAB_SURFACE_MAX_CLOSURES; ++i)
    {
        if (i >= s.closureCount)
        {
            break;
        }
        const SlabSurfaceClosure closure = SlabSurfaceBakedClosure(s, i);
        const SlabFrame frame = SlabMakeFrame(closure.normal);
        const float3 ll = SlabToLocal(frame, l);
        const float3 vl = SlabToLocal(frame, v);
        const bool shaped = closure.kind == SLAB_CLOSURE_KIND_SLAB;
        [unroll]
        for (uint lobe = 0; lobe < SLAB_SURFACE_LOBES_PER_CLOSURE; ++lobe)
        {
            const float p = lobes.p[SLAB_SURFACE_LOBES_PER_CLOSURE * i + lobe];
            if (p > 0.0f)
            {
                // A Slab closure's specular: bounded spherical caps of its lobe, a Frame extension's anisotropic lobe in its turned
                // frame (OP10.1).
                pdf += p * (lobe == SLAB_LOBE_SPECULAR && shaped ? SlabSurfaceSpecularPdf(s, i, l, v)
                    : SlabClosureKindPdfLocal(closure, ll, vl, lobe));
            }
        }
    }
    return pdf;
}

float SlabSurfacePdf(SlabSurface s, float3 l, float3 v)
{
    return SlabSurfacePdfWithLobes(s, SlabSurfaceLobeProbabilities(s, v), l, v);
}

// u in [0, 1)^3: u.z picks the lobe, u.xy sample it.
SlabSurfaceSampleResult SlabSurfaceSample(SlabSurface s, float3 v, float3 u)
{
    SlabSurfaceSampleResult result;
    result.l = 0.0f.xxx;
    result.pdf = 0.0f;
    result.value = 0.0f.xxx;
    result.lobe = 0u;
    result.valid = false;
    const SlabSurfaceLobes lobes = SlabSurfaceLobeProbabilities(s, v);
    uint lobe = SLAB_SURFACE_MAX_LOBES;
    uint lastNonZero = SLAB_SURFACE_MAX_LOBES;
    float cumulative = 0.0f;
    [unroll]
    for (uint k = 0; k < SLAB_SURFACE_MAX_LOBES; ++k)
    {
        cumulative += lobes.p[k];
        if (lobes.p[k] > 0.0f)
        {
            lastNonZero = k;
            if (lobe == SLAB_SURFACE_MAX_LOBES && u.z < cumulative)
            {
                lobe = k;
            }
        }
    }
    // u.z rounded past the last boundary: the last lobe with probability.
    lobe = lobe == SLAB_SURFACE_MAX_LOBES ? lastNonZero : lobe;
    if (lobe == SLAB_SURFACE_MAX_LOBES)
    {
        return result;
    }
    // Where u.z falls inside the chosen lobe's interval: it picks the Frame mixture's part (SlabSurfaceSpecularMixture).
    float before = 0.0f;
    [unroll]
    for (uint j = 0; j < SLAB_SURFACE_MAX_LOBES; ++j)
    {
        before += j < lobe ? lobes.p[j] : 0.0f;
    }
    const float within = saturate((u.z - before) / max(lobes.p[lobe], 1.0e-30f));
    const SlabSurfaceClosure closure = SlabSurfaceBakedClosure(s, lobe / SLAB_SURFACE_LOBES_PER_CLOSURE);
    SlabFrame lobeFrame;
    float2 alphas;
    SlabSurfaceSpecularLobe(s, lobe / SLAB_SURFACE_LOBES_PER_CLOSURE, lobeFrame, alphas);
    if (lobe % SLAB_SURFACE_LOBES_PER_CLOSURE == SLAB_LOBE_SPECULAR && closure.kind == SLAB_CLOSURE_KIND_SLAB)
    {
        if (within < SlabSurfaceSpecularMixture(s, lobe / SLAB_SURFACE_LOBES_PER_CLOSURE, v))
        {
            // The isotropic part of a Frame lobe's mixture: the baked (RMS) lobe in the closure's own frame.
            lobeFrame = SlabMakeFrame(closure.normal);
            alphas = SlabRoughnessToAlpha(SlabClosureSlabRoughness(closure)).xx;
        }
        const float3 vl = SlabToLocal(lobeFrame, v);
        const float3 h = SlabSampleGgxVisibleNormalBounded(vl, alphas, u.xy);
        result.l = normalize(SlabToWorld(lobeFrame, h * (2.0f * dot(vl, h)) - vl));
    }
    else
    {
        const SlabFrame frame = SlabMakeFrame(closure.normal);
        const float3 ll = SlabClosureKindSampleLocal(closure, SlabToLocal(frame, v), u.xy, lobe % SLAB_SURFACE_LOBES_PER_CLOSURE);
        result.l = normalize(SlabToWorld(frame, ll));
    }
    result.lobe = (lobe / SLAB_SURFACE_LOBES_PER_CLOSURE) * SLAB_LOBES_PER_CLOSURE_NUMBERED + lobe % SLAB_SURFACE_LOBES_PER_CLOSURE;
    result.pdf = SlabSurfacePdfWithLobes(s, lobes, result.l, v);
    result.valid = result.pdf > 0.0f;
    if (result.valid)
    {
        const SlabSurfaceResponse f = SlabSurfaceEvaluate(s, result.l, v);
#if SLAB_SURFACE_TRANSMISSION
        result.value = (f.diffuse + f.specular + f.transmission) / result.pdf;
#else
        result.value = (f.diffuse + f.specular) / result.pdf;
#endif
    }
    return result;
}

float3 SlabSurfaceEmission(SlabSurface s, float3 v)
{
    float3 e = s.emission;
    int k = s.emissionCover;
    [unroll]
    for (uint step = 0; step < SLAB_SURFACE_MAX_COVERS; ++step)
    {
        if (k == SLAB_SURFACE_NO_COVER)
        {
            break;
        }
        const SlabSurfaceCover c = s.covers[k];
        e *= (1.0f - c.coverage) + SlabCoverKindTransmission(c, dot(c.normal, v)) * c.emissionScale * c.coverage;
        k = c.parent;
    }
    return e;
}

SlabSurfaceGuide SlabSurfaceMakeGuide(SlabSurface s, float3 v)
{
    SlabSurfaceGuide guide;
    guide.closureCount = s.closureCount;
    [unroll]
    for (uint i = 0; i < SLAB_SURFACE_MAX_CLOSURES; ++i)
    {
        SlabSurfaceGuideClosure g;
        g.normal = float3(0.0f, 0.0f, 1.0f);
        g.roughness = 1.0f;
        g.diffuse = 0.0f.xxx;
        g.specular = 0.0f.xxx;
        g.inverseEss = 1.0f;
        g.transmission = 0.0f;
        if (i < s.closureCount)
        {
            const SlabSurfaceClosure closure = s.closures[i];
            g.normal = closure.normal;
            g.roughness = SlabClosureKindShape(closure).roughness;
            const float muV = dot(closure.normal, v);
            if (muV > 0.0f)
            {
                const SlabSurfaceResponse a = SlabClosureKindAlbedo(closure, muV);
                const SlabSurfaceResponse through = SlabSurfaceAlbedoThroughput(s, closure, v);
                g.diffuse = a.diffuse * through.diffuse;
                g.specular = a.specular * through.specular;
                g.inverseEss = SlabClosureKindGuideInverseEss(closure, muV);
#if SLAB_SURFACE_TRANSMISSION
                g.transmission = SlabLuminance(a.transmission * SlabSurfaceTransmissionThroughput(s, closure, v));
#endif
            }
        }
        guide.closures[i] = g;
    }
    return guide;
}

// The importance proxy: per closure, diffuse albedo n.L / pi plus specular albedo D G2 / (4 mu_v Ess), no Fresnel.
float SlabSurfaceGuideImportance(SlabSurfaceGuide guide, float3 l, float3 v)
{
    float importance = 0.0f;
    [unroll]
    for (uint i = 0; i < SLAB_SURFACE_MAX_CLOSURES; ++i)
    {
        if (i >= guide.closureCount)
        {
            break;
        }
        const SlabSurfaceGuideClosure g = guide.closures[i];
        const SlabFrame frame = SlabMakeFrame(g.normal);
        const float3 ll = SlabToLocal(frame, l);
        const float3 vl = SlabToLocal(frame, v);
#if SLAB_SURFACE_TRANSMISSION
        // Below the horizon, the transmission lobe's Lambert (OP10.5).
        importance += vl.z > 0.0f && ll.z < 0.0f ? g.transmission * -ll.z * SLAB_INV_PI : 0.0f;
#endif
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

#endif // SLAB_SURFACE_HLSLI
