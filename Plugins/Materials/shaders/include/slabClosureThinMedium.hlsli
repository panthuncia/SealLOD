#ifndef SLAB_CLOSURE_THIN_MEDIUM_HLSLI
#define SLAB_CLOSURE_THIN_MEDIUM_HLSLI

// THIN_MEDIUM (SLAB_CLOSURE_KIND_THIN_MEDIUM and SLAB_COVER_KIND_THIN_MEDIUM, id 19; Materials_Cutover.md D139): the materials
// module's thin scattering medium, a registered closure kind with its own cover role. A film of a scattering medium (single-
// scattering albedo a, optical thickness tau = thickness / mean free path, per channel, isotropic phase) behind a specular
// interface. The closure reflects: the interface's GGX (the Slab kind's specular) and the medium's BRDF S_R / (2 pi) from the
// slab random walk's table, scaled by the interface's energy complement at both directions over its average's (as the Slab
// kind's diffuse); it does not transmit. Its cover passes (1 - E_spec(mu)) (e^{-tau / mu} + T_dir(mu)) to the base and returns
// the base's light by the table's hemispherical R and T. CPU twins: SlabCore SlabThinMedium.cpp ThinMediumClosureModel,
// ThinMediumCoverModel. Included by the registered kinds' dispatch (MaterialsKinds/slabRegisteredKinds.hlsli) when a host
// registers the kind (materials::RegisterThinMediumKind).
//
// Payload: p0 = (albedo, roughness), p1 = (F0, mean F90), p2 = (tau, 0). Record (32 bytes): words 0-2 the albedo, 3 the
// thickness, 4-6 the mean free path (floats), 7 zero.
//
// Albedo is exact for the BRDF above (the Fresnel moments block); AverageAlbedo, the cover's MeanRoundTrip and its
// MeanTransmission read the hemispherical blocks (W259, D176).
//
// The table (SlabCore SlabThinMedium.h ThinMediumGpuTexels) follows the dielectric's (E_R, E_T) texels in the same texture, read
// through SLAB_TABLE_DIELECTRIC(i) (no resource of its own: the path tracer's library is at its 64 named resources, W236). A
// pass without the table (no SLAB_TABLE_DIELECTRIC: material programs' coverage statistics, the rasterizers' hooks) reads the
// two-flux Kubelka-Munk closed form instead (the low tier): R and T for diffuse light at every angle.

#define SLAB_THIN_MEDIUM_NODES 16u
// Offsets in texel pairs: the dielectric's 2 x 16 x 16 rows of 32, then ThinMediumGpuTexels' blocks. The BRDF and directional
// blocks hold a value at a node and at the next node of the last axis, so each corner of a lookup is one load (D176).
#define SLAB_THIN_MEDIUM_BRDF_BASE 16384u
#define SLAB_THIN_MEDIUM_DIRECTIONAL_R_BASE 81920u
#define SLAB_THIN_MEDIUM_DIRECTIONAL_T_BASE 86016u
#define SLAB_THIN_MEDIUM_HEMISPHERICAL_BASE 90112u
#define SLAB_THIN_MEDIUM_FRESNEL_BASE 90368u
#define SLAB_THIN_MEDIUM_HEMISPHERICAL_FRESNEL_BASE 123136u
// The Fresnel moments' roughness axis: 8 nodes over [SLAB_MIN_ROUGHNESS, 1].
#define SLAB_THIN_MEDIUM_ROUGHNESS_NODES 8u
// The axes' ends: albedo as 1 - sqrt(1 - a) up to 1 - sqrt(0.001), thickness as tau / (1 + tau) up to 64 / 65.
#define SLAB_THIN_MEDIUM_ALBEDO_AXIS 0.96837722339831620f
#define SLAB_THIN_MEDIUM_TAU_AXIS 0.98461538461538461f
#define SLAB_THIN_MEDIUM_MAX_TAU 1.0e4f

// x on the 16-node axis, clamped to its ends: the lower node and the fraction (SlabThinMedium.cpp Cell).
void SlabThinMediumCell(float x, out uint k0, out float f)
{
    x = clamp(x, 0.0f, float(SLAB_THIN_MEDIUM_NODES - 1u));
    k0 = min(uint(x), SLAB_THIN_MEDIUM_NODES - 2u);
    f = x - float(k0);
}

float SlabThinMediumAlbedoCoordinate(float a)
{
    return (1.0f - sqrt(1.0f - saturate(a))) / SLAB_THIN_MEDIUM_ALBEDO_AXIS * float(SLAB_THIN_MEDIUM_NODES - 1u);
}

float SlabThinMediumTauCoordinate(float tau)
{
    const float t = max(tau, 0.0f);
    return t / (1.0f + t) / SLAB_THIN_MEDIUM_TAU_AXIS * float(SLAB_THIN_MEDIUM_NODES - 1u);
}

// Two-flux Kubelka-Munk for diffuse light (SlabCore ThinMediumKubelkaMunk): (R, T), T with the unscattered.
float2 SlabThinMediumKubelkaMunk(float albedo, float tau)
{
    const float a = saturate(albedo);
    const float t = max(tau, 0.0f);
    const float s = a * t;
    const float k = 2.0f * (1.0f - a) * t;
    if (s <= 1.0e-12f)
    {
        return float2(0.0f, exp(-k));
    }
    if (k <= 1.0e-12f)
    {
        return float2(s / (1.0f + s), 1.0f / (1.0f + s));
    }
    const float alpha = 1.0f + k / s;
    const float beta = sqrt(alpha * alpha - 1.0f);
    const float x = beta * s;
    if (x > 40.0f)
    {
        return float2(1.0f / (alpha + beta), 0.0f);
    }
    const float sh = sinh(x);
    const float ch = cosh(x);
    const float d = alpha * sh + beta * ch;
    return float2(sh / d, beta / d);
}

// S_R at (a, tau, mu_i, mu_o): the slab's BRDF times 2 pi, quadrilinear (8 loads: each holds mu_o's node and the next). Without
// the table, a Lambertian's 2 R_KM.
float SlabThinMediumBrdf(float albedo, float tau, float muI, float muO)
{
#ifdef SLAB_TABLE_DIELECTRIC
    uint a0, t0, i0, o0;
    float fa, ft, fi, fo;
    SlabThinMediumCell(SlabThinMediumAlbedoCoordinate(albedo), a0, fa);
    SlabThinMediumCell(SlabThinMediumTauCoordinate(tau), t0, ft);
    SlabThinMediumCell(muI * float(SLAB_THIN_MEDIUM_NODES) - 0.5f, i0, fi);
    SlabThinMediumCell(muO * float(SLAB_THIN_MEDIUM_NODES) - 0.5f, o0, fo);
    float sum = 0.0f;
    [unroll]
    for (uint c = 0u; c < 8u; ++c)
    {
        const uint da = c & 1u;
        const uint dt = (c >> 1u) & 1u;
        const uint di = (c >> 2u) & 1u;
        const float w = (da != 0u ? fa : 1.0f - fa) * (dt != 0u ? ft : 1.0f - ft) * (di != 0u ? fi : 1.0f - fi);
        const uint row = SLAB_THIN_MEDIUM_BRDF_BASE + (((a0 + da) * SLAB_THIN_MEDIUM_NODES + t0 + dt) * SLAB_THIN_MEDIUM_NODES + i0 + di) * SLAB_THIN_MEDIUM_NODES + o0;
        const float2 pair = SLAB_TABLE_DIELECTRIC(row);
        sum += w * lerp(pair.x, pair.y, fo);
    }
    return sum;
#else
    return 2.0f * SlabThinMediumKubelkaMunk(albedo, tau).x;
#endif
}

// One of the directional block's halves at (a, tau, mu), trilinear (4 loads: each holds mu's node and the next): base
// SLAB_THIN_MEDIUM_DIRECTIONAL_R_BASE or _T_BASE.
float SlabThinMediumDirectionalHalf(uint base, float albedo, float tau, float mu)
{
    uint a0, t0, i0;
    float fa, ft, fi;
    SlabThinMediumCell(SlabThinMediumAlbedoCoordinate(albedo), a0, fa);
    SlabThinMediumCell(SlabThinMediumTauCoordinate(tau), t0, ft);
    SlabThinMediumCell(mu * float(SLAB_THIN_MEDIUM_NODES) - 0.5f, i0, fi);
    float sum = 0.0f;
#ifdef SLAB_TABLE_DIELECTRIC
    [unroll]
    for (uint c = 0u; c < 4u; ++c)
    {
        const uint da = c & 1u;
        const uint dt = c >> 1u;
        const float w = (da != 0u ? fa : 1.0f - fa) * (dt != 0u ? ft : 1.0f - ft);
        const float2 pair = SLAB_TABLE_DIELECTRIC(base + ((a0 + da) * SLAB_THIN_MEDIUM_NODES + t0 + dt) * SLAB_THIN_MEDIUM_NODES + i0);
        sum += w * lerp(pair.x, pair.y, fi);
    }
#endif
    return sum;
}

// R_dir at (a, tau, mu): the energy back out of the lit face. Without the table, Kubelka-Munk's R.
float SlabThinMediumDirectionalR(float albedo, float tau, float mu)
{
#ifdef SLAB_TABLE_DIELECTRIC
    return SlabThinMediumDirectionalHalf(SLAB_THIN_MEDIUM_DIRECTIONAL_R_BASE, albedo, tau, mu);
#else
    return SlabThinMediumKubelkaMunk(albedo, tau).x;
#endif
}

// T_total at (a, tau, mu): the energy through the other face, the unscattered beam e^{-tau / mu} included. Without the table,
// Kubelka-Munk's T.
float SlabThinMediumDirectionalT(float albedo, float tau, float mu)
{
#ifdef SLAB_TABLE_DIELECTRIC
    return SlabThinMediumDirectionalHalf(SLAB_THIN_MEDIUM_DIRECTIONAL_T_BASE, albedo, tau, mu) + exp(-max(tau, 0.0f) / max(mu, 1.0e-6f));
#else
    return SlabThinMediumKubelkaMunk(albedo, tau).y;
#endif
}

// (R_hem, T_hem): what diffuse light meets from either side, T with the unscattered. Bilinear (4 taps); without the table,
// Kubelka-Munk's.
float2 SlabThinMediumHemispherical(float albedo, float tau)
{
#ifdef SLAB_TABLE_DIELECTRIC
    uint a0, t0;
    float fa, ft;
    SlabThinMediumCell(SlabThinMediumAlbedoCoordinate(albedo), a0, fa);
    SlabThinMediumCell(SlabThinMediumTauCoordinate(tau), t0, ft);
    const uint row = SLAB_THIN_MEDIUM_HEMISPHERICAL_BASE + a0 * SLAB_THIN_MEDIUM_NODES + t0;
    const float2 lo = lerp(SLAB_TABLE_DIELECTRIC(row), SLAB_TABLE_DIELECTRIC(row + 1u), ft);
    const float2 hi = lerp(SLAB_TABLE_DIELECTRIC(row + SLAB_THIN_MEDIUM_NODES), SLAB_TABLE_DIELECTRIC(row + SLAB_THIN_MEDIUM_NODES + 1u), ft);
    return lerp(lo, hi, fa);
#else
    return SlabThinMediumKubelkaMunk(albedo, tau);
#endif
}

// (M_a, M_b) at (a, tau, mu, roughness): int S_R(mu, o) x(o) mu_o dmu_o for the GGX albedo split's a and b (16 taps). Without the
// table, a Lambertian body's, R_KM times the split's cosine-weighted averages (so the body's albedo is R_KM).
float2 SlabThinMediumFresnelMoments(float albedo, float tau, float mu, float roughness)
{
#ifdef SLAB_TABLE_DIELECTRIC
    uint a0, t0, i0;
    float fa, ft, fi;
    SlabThinMediumCell(SlabThinMediumAlbedoCoordinate(albedo), a0, fa);
    SlabThinMediumCell(SlabThinMediumTauCoordinate(tau), t0, ft);
    SlabThinMediumCell(mu * float(SLAB_THIN_MEDIUM_NODES) - 0.5f, i0, fi);
    const float x = (clamp(roughness, SLAB_MIN_ROUGHNESS, 1.0f) - SLAB_MIN_ROUGHNESS) / (1.0f - SLAB_MIN_ROUGHNESS) * float(SLAB_THIN_MEDIUM_ROUGHNESS_NODES - 1u);
    const uint r0 = min(uint(x), SLAB_THIN_MEDIUM_ROUGHNESS_NODES - 2u);
    const float fr = x - float(r0);
    float2 sum = 0.0f.xx;
    [unroll]
    for (uint c = 0u; c < 8u; ++c)
    {
        const uint da = c & 1u;
        const uint dt = (c >> 1u) & 1u;
        const uint di = (c >> 2u) & 1u;
        const float w = (da != 0u ? fa : 1.0f - fa) * (dt != 0u ? ft : 1.0f - ft) * (di != 0u ? fi : 1.0f - fi);
        const uint row = SLAB_THIN_MEDIUM_FRESNEL_BASE
            + (((a0 + da) * SLAB_THIN_MEDIUM_NODES + t0 + dt) * SLAB_THIN_MEDIUM_NODES + i0 + di) * SLAB_THIN_MEDIUM_ROUGHNESS_NODES + r0;
        sum += w * lerp(SLAB_TABLE_DIELECTRIC(row), SLAB_TABLE_DIELECTRIC(row + 1u), fr);
    }
    return sum;
#else
    const SlabGgxAlbedo average = SlabLookupGgxAverage(roughness);
    return SlabThinMediumKubelkaMunk(albedo, tau).x * float2(average.a, average.b);
#endif
}

// 2 int (M_a, M_b) mu dmu at one albedo and thickness (SlabCore ThinMediumHemisphericalFresnelMoments); the Kubelka-Munk
// reflectance times the GGX average's split without the table.
float2 SlabThinMediumHemisphericalFresnelMoments(float albedo, float tau, float roughness)
{
#ifdef SLAB_TABLE_DIELECTRIC
    uint a0, t0;
    float fa, ft;
    SlabThinMediumCell(SlabThinMediumAlbedoCoordinate(albedo), a0, fa);
    SlabThinMediumCell(SlabThinMediumTauCoordinate(tau), t0, ft);
    const float x = (clamp(roughness, SLAB_MIN_ROUGHNESS, 1.0f) - SLAB_MIN_ROUGHNESS) / (1.0f - SLAB_MIN_ROUGHNESS) * float(SLAB_THIN_MEDIUM_ROUGHNESS_NODES - 1u);
    const uint r0 = min(uint(x), SLAB_THIN_MEDIUM_ROUGHNESS_NODES - 2u);
    const float fr = x - float(r0);
    float2 sum = 0.0f.xx;
    [unroll]
    for (uint c = 0u; c < 4u; ++c)
    {
        const uint da = c & 1u;
        const uint dt = (c >> 1u) & 1u;
        const float w = (da != 0u ? fa : 1.0f - fa) * (dt != 0u ? ft : 1.0f - ft);
        const uint row = SLAB_THIN_MEDIUM_HEMISPHERICAL_FRESNEL_BASE + ((a0 + da) * SLAB_THIN_MEDIUM_NODES + t0 + dt) * SLAB_THIN_MEDIUM_ROUGHNESS_NODES + r0;
        sum += w * lerp(SLAB_TABLE_DIELECTRIC(row), SLAB_TABLE_DIELECTRIC(row + 1u), fr);
    }
    return sum;
#else
    const SlabGgxAlbedo average = SlabLookupGgxAverage(roughness);
    return SlabThinMediumKubelkaMunk(albedo, tau).x * float2(average.a, average.b);
#endif
}

// The interface alone: a Slab closure with no diffuse.
SlabSurfaceClosure SlabThinMediumInterface(SlabSurfaceClosure c)
{
    return SlabMakeSlabClosure(0.0f.xxx, c.p0.w, saturate(c.p1.rgb), 0.0f, saturate(c.p1.w).xxx, c.normal, c.weight, c.cover);
}

SlabClosure SlabThinMediumInterfaceParameters(float4 p0, float4 p1)
{
    SlabClosure top;
    top.diffuseAlbedo = 0.0f.xxx;
    top.f0 = saturate(p1.rgb);
    top.f90 = saturate(p1.w).xxx;
    top.alpha = SlabRoughnessToAlpha(p0.w);
    top.diffuseRoughness = 0.0f;
    return top;
}

// E_spec(mu) of the interface, per channel.
float3 SlabThinMediumSpecular(float4 p0, float4 p1, float mu)
{
    return SlabSpecularAlbedo(SlabThinMediumInterfaceParameters(p0, p1), SlabLookupGgx(p0.w, mu), SlabLookupGgxAverage(p0.w));
}

// The body's albedo without the view's complement: int S_R(v, o) (1 - E_spec(o)) mu_o dmu_o / (1 - E_avg), with
// 1 - E_spec = (1 - F_ms) - (F0 - F_ms) a - (F90 - F_ms) b (SlabCore SlabThinMedium.cpp BodyAlbedo).
float3 SlabThinMediumBodyAlbedo(float4 p0, float4 p1, float4 p2, float muV)
{
    const SlabGgxAlbedo average = SlabLookupGgxAverage(p0.w);
    const float3 f0 = saturate(p1.rgb);
    const float3 f90 = saturate(p1.w).xxx;
    const float3 fms = SlabMultipleScatteringFresnel(f0, f90, average);
    const float3 complement = 1.0f - SlabSpecularAverageOf(f0, f90, average);
    const float2 m0 = SlabThinMediumFresnelMoments(p0.x, p2.x, muV, p0.w);
    const float2 m1 = SlabThinMediumFresnelMoments(p0.y, p2.y, muV, p0.w);
    const float2 m2 = SlabThinMediumFresnelMoments(p0.z, p2.z, muV, p0.w);
    const float3 r = float3(SlabThinMediumDirectionalR(p0.x, p2.x, muV), SlabThinMediumDirectionalR(p0.y, p2.y, muV),
        SlabThinMediumDirectionalR(p0.z, p2.z, muV));
    const float3 body = (1.0f - fms) * r - (f0 - fms) * float3(m0.x, m1.x, m2.x) - (f90 - fms) * float3(m0.y, m1.y, m2.y);
    return max(body, 0.0f) / max(complement, 1.0e-6f);
}

// tau(mu) = (1 - E_spec(mu)) (e^{-tau / mu} + T_dir(mu)): the cover's Transmission, as a free function (a method that calls
// another method of its interface struct crashes DXC, W253).
float3 SlabThinMediumTransmission(float4 p0, float4 p1, float4 p2, float mu)
{
    const float m = clamp(mu, 1.0e-6f, 1.0f);
    const float3 through = float3(SlabThinMediumDirectionalT(p0.x, p2.x, m), SlabThinMediumDirectionalT(p0.y, p2.y, m),
        SlabThinMediumDirectionalT(p0.z, p2.z, m));
    return saturate((1.0f - SlabThinMediumSpecular(p0, p1, m)) * through);
}

struct SlabClosureThinMedium : ISlabClosureKind
{
    SlabSurfaceResponse EvaluateLocal(SlabSurfaceClosure c, float3 l, float3 v)
    {
        SlabSurfaceResponse r;
        r.diffuse = 0.0f.xxx;
        r.specular = 0.0f.xxx;
        r.transmission = 0.0f.xxx;
        if (l.z <= 0.0f || v.z <= 0.0f)
        {
            return r;
        }
        SlabClosureSlab k;
        r.specular = k.EvaluateLocal(SlabThinMediumInterface(c), l, v).specular;
        const float3 couple = (1.0f - SlabThinMediumSpecular(c.p0, c.p1, l.z)) * (1.0f - SlabThinMediumSpecular(c.p0, c.p1, v.z))
            / max(1.0f - SlabSpecularAverage(saturate(c.p1.rgb), saturate(c.p1.w).xxx, c.p0.w), 1.0e-6f);
        const float3 s = float3(SlabThinMediumBrdf(c.p0.x, c.p2.x, v.z, l.z), SlabThinMediumBrdf(c.p0.y, c.p2.y, v.z, l.z),
            SlabThinMediumBrdf(c.p0.z, c.p2.z, v.z, l.z));
        r.diffuse = s * (0.5f * SLAB_INV_PI) * couple;
        return r;
    }

    SlabSurfaceResponse Albedo(SlabSurfaceClosure c, float muV)
    {
        SlabSurfaceResponse r;
        r.diffuse = 0.0f.xxx;
        r.specular = 0.0f.xxx;
        r.transmission = 0.0f.xxx;
        if (muV <= 0.0f)
        {
            return r;
        }
        const float3 spec = SlabThinMediumSpecular(c.p0, c.p1, muV);
        r.specular = spec;
        r.diffuse = (1.0f - spec) * SlabThinMediumBodyAlbedo(c.p0, c.p1, c.p2, muV);
        return r;
    }

    // The body's 2 int (1 - E_spec(mu)) BodyAlbedo(mu) mu dmu as (1 - E_avg) times the body's cosine-weighted mean, from the
    // hemispherical blocks (SlabCore ThinMediumClosureModel::AverageAlbedo, W259).
    SlabSurfaceResponse AverageAlbedo(SlabSurfaceClosure c)
    {
        SlabSurfaceResponse a;
        a.specular = saturate(SlabSpecularAverage(saturate(c.p1.rgb), saturate(c.p1.w).xxx, c.p0.w));
        const float3 f0 = saturate(c.p1.rgb);
        const float3 f90 = saturate(c.p1.w).xxx;
        const float3 fms = SlabMultipleScatteringFresnel(f0, f90, SlabLookupGgxAverage(c.p0.w));
        const float2 m0 = SlabThinMediumHemisphericalFresnelMoments(c.p0.x, c.p2.x, c.p0.w);
        const float2 m1 = SlabThinMediumHemisphericalFresnelMoments(c.p0.y, c.p2.y, c.p0.w);
        const float2 m2 = SlabThinMediumHemisphericalFresnelMoments(c.p0.z, c.p2.z, c.p0.w);
        const float3 r = float3(SlabThinMediumHemispherical(c.p0.x, c.p2.x).x, SlabThinMediumHemispherical(c.p0.y, c.p2.y).x,
            SlabThinMediumHemispherical(c.p0.z, c.p2.z).x);
        const float3 body = (1.0f - fms) * r - (f0 - fms) * float3(m0.x, m1.x, m2.x) - (f90 - fms) * float3(m0.y, m1.y, m2.y);
        const float3 complement = 1.0f - a.specular;
        a.diffuse = max(body, 0.0f) / max(complement, 1.0e-6f) * complement;
        a.transmission = 0.0f.xxx;
        return a;
    }

    bool LobeEligible(SlabSurfaceClosure c, uint lobe)
    {
        return lobe == SLAB_LOBE_SPECULAR
            || (lobe == SLAB_LOBE_DIFFUSE && max(c.p0.x, max(c.p0.y, c.p0.z)) > 0.0f && max(c.p2.x, max(c.p2.y, c.p2.z)) > 0.0f);
    }

    float3 SampleLocal(SlabSurfaceClosure c, float3 v, float2 u, uint lobe)
    {
        if (lobe == SLAB_LOBE_SPECULAR)
        {
            SlabClosureSlab k;
            return k.SampleLocal(SlabThinMediumInterface(c), v, u, SLAB_LOBE_SPECULAR);
        }
        return SlabSampleCosine(u);
    }

    float PdfLocal(SlabSurfaceClosure c, float3 l, float3 v, uint lobe)
    {
        if (lobe == SLAB_LOBE_SPECULAR)
        {
            SlabClosureSlab k;
            return k.PdfLocal(SlabThinMediumInterface(c), l, v, SLAB_LOBE_SPECULAR);
        }
        return lobe == SLAB_LOBE_DIFFUSE ? max(l.z, 0.0f) * SLAB_INV_PI : 0.0f;
    }

    // p0 and p1 are where the Slab kind keeps its diffuse colour (here the medium's albedo), roughness and F0.
    SlabClosureShape Shape(SlabSurfaceClosure c)
    {
        SlabClosureSlab k;
        return k.Shape(c);
    }

    float GuideInverseEss(SlabSurfaceClosure c, float muV)
    {
        SlabClosureSlab k;
        return k.GuideInverseEss(c, muV);
    }

    // Words 0-2 the albedo in [0, 1] (0.8 when absent), 3 the thickness (>= 0, 1 when absent), 4-6 the mean free path (>= 1e-6,
    // 1 when absent).
    void EncodeRecord(float4 parameters0, float4 parameters1, uint count, out uint4 record0, out uint4 record1)
    {
        const float a0 = count > 0u ? parameters0.x : 0.8f;
        const float a1 = count > 1u ? parameters0.y : 0.8f;
        const float a2 = count > 2u ? parameters0.z : 0.8f;
        const float thickness = count > 3u ? parameters0.w : 1.0f;
        const float m0 = count > 4u ? parameters1.x : 1.0f;
        const float m1 = count > 5u ? parameters1.y : 1.0f;
        const float m2 = count > 6u ? parameters1.z : 1.0f;
        record0 = uint4(asuint(clamp(a0, 0.0f, 1.0f)), asuint(clamp(a1, 0.0f, 1.0f)), asuint(clamp(a2, 0.0f, 1.0f)), asuint(max(thickness, 0.0f)));
        record1 = uint4(asuint(max(m0, 1.0e-6f)), asuint(max(m1, 1.0e-6f)), asuint(max(m2, 1.0e-6f)), 0u);
    }

    SlabSurfaceClosure FromBase(SlabSurfaceClosure base, uint4 record0, uint4 record1)
    {
        SlabSurfaceClosure c = base;
        c.kind = SLAB_CLOSURE_KIND_THIN_MEDIUM;
        const float thickness = asfloat(record0.w);
        const float3 meanFreePath = max(asfloat(record1.xyz), 1.0e-6f);
        c.p0 = float4(asfloat(record0.xyz), base.p0.w);
        c.p1 = float4(base.p1.rgb, (base.p2.r + base.p2.g + base.p2.b) / 3.0f);
        c.p2 = float4(clamp(thickness / meanFreePath, 0.0f, SLAB_THIN_MEDIUM_MAX_TAU), 0.0f);
        return c;
    }

    SlabSurfaceCover MakeCover(SlabSurfaceClosure closure, float3 transmittance, float coverage, float weight, int parent)
    {
        SlabSurfaceCover c = (SlabSurfaceCover)0;
        c.kind = SLAB_COVER_KIND_THIN_MEDIUM;
        c.p0 = closure.p0;
        c.p1 = closure.p1;
        c.p2 = closure.p2;
        c.normal = closure.normal;
        c.coverage = coverage;
        c.weight = weight;
        c.parent = parent;
        c.diffuseScale = 1.0f.xxx;
        c.specularScale = 1.0f.xxx;
        c.emissionScale = 1.0f.xxx;
        return c;
    }
};

struct SlabCoverThinMedium : ISlabCoverKind
{
    // tau(mu) = (1 - E_spec(mu)) (e^{-tau / mu} + T_dir(mu)).
    float3 Transmission(SlabSurfaceCover c, float mu)
    {
        return SlabThinMediumTransmission(c.p0, c.p1, c.p2, mu);
    }

    // R_hem + T_hem^2 E_avg goes back down a pass, T_hem (1 - E_avg) escapes (SlabCore ThinMediumCoverModel::Interreflection).
    SlabCoverScale Interreflection(SlabSurfaceCover c, float3 belowDiffuse, float3 belowSpecular)
    {
        const float3 e = saturate(SlabSpecularAverage(saturate(c.p1.rgb), saturate(c.p1.w).xxx, c.p0.w));
        const float2 h0 = SlabThinMediumHemispherical(c.p0.x, c.p2.x);
        const float2 h1 = SlabThinMediumHemispherical(c.p0.y, c.p2.y);
        const float2 h2 = SlabThinMediumHemispherical(c.p0.z, c.p2.z);
        const float3 rh = float3(h0.x, h1.x, h2.x);
        const float3 th = float3(h0.y, h1.y, h2.y);
        const float3 down = rh + th * th * e;
        const float3 escape = th * (1.0f - e);
        const float3 ad = saturate(belowDiffuse);
        const float3 aspec = saturate(belowSpecular);
        const float3 below = ad + aspec;
        const float3 r = min(below * down, SLAB_COVER_MAX_RETURN);
        const float3 later = r * below * escape / (1.0f - r);
        const float3 toDiffuse = ad / (ad + SLAB_COVER_DIFFUSE_ROUTE);
        SlabCoverScale g;
        g.diffuse = 1.0f + toDiffuse * later / max(ad * escape, 1.0e-12f);
        g.specular = 1.0f + (1.0f - toDiffuse) * later / max(aspec * escape, 1.0e-12f);
        g.emission = 1.0f / (1.0f - r);
        return g;
    }

    float Roughness(SlabSurfaceCover c)
    {
        return c.p0.w;
    }

    // One crossing each way: ((1 - E_avg) T_hem)^2, at most the exact (2 int tau(mu) mu dmu)^2 (SlabCore
    // ThinMediumCoverModel::MeanRoundTrip, W259).
    float3 MeanRoundTrip(SlabSurfaceCover c)
    {
        const float3 e = saturate(SlabSpecularAverage(saturate(c.p1.rgb), saturate(c.p1.w).xxx, c.p0.w));
        const float3 th = float3(SlabThinMediumHemispherical(c.p0.x, c.p2.x).y, SlabThinMediumHemispherical(c.p0.y, c.p2.y).y,
            SlabThinMediumHemispherical(c.p0.z, c.p2.z).y);
        const float3 crossing = saturate((1.0f - e) * th);
        return crossing * crossing;
    }

    // One crossing: (1 - E_avg) T_hem, MeanRoundTrip's factor, at most the exact 2 int tau(mu) mu dmu (SlabCore
    // ThinMediumCoverModel::MeanTransmission, D176: the default's four Transmission calls read 96 table texels).
    float3 MeanTransmission(SlabSurfaceCover c)
    {
        const float3 e = saturate(SlabSpecularAverage(saturate(c.p1.rgb), saturate(c.p1.w).xxx, c.p0.w));
        const float3 th = float3(SlabThinMediumHemispherical(c.p0.x, c.p2.x).y, SlabThinMediumHemispherical(c.p0.y, c.p2.y).y,
            SlabThinMediumHemispherical(c.p0.z, c.p2.z).y);
        return saturate((1.0f - e) * th);
    }
};

#endif // SLAB_CLOSURE_THIN_MEDIUM_HLSLI
