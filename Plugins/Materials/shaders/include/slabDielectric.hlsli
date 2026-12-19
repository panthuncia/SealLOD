#ifndef SLAB_DIELECTRIC_HLSLI
#define SLAB_DIELECTRIC_HLSLI

// The rough dielectric interface (OP10.9; CPU twin SlabCore SlabDielectric.h): Walter et al. 2007's microfacet BTDF with the
// generalised half vector, GGX, height-correlated Smith masking and the exact dielectric Fresnel, sampled through the visible
// normals. Local frame, v above (v.z > 0), eta = n_below / n_above. Transmission is in flux form (no 1 / eta^2; W227).
//
// The albedo tables (E_R, E_T) per side come through the SLAB_TABLE_DIELECTRIC(i) hook (slabTableLoads.hlsli: the texture
// Materials::Slab::DielectricAlbedo). Without the hook the lookups return (0, 1): no compensation, so a test harness that does
// not bind the table evaluates the uncompensated lobes.

#define SLAB_DIELECTRIC_IOR 16u
#define SLAB_DIELECTRIC_ROUGHNESS 16u
#define SLAB_DIELECTRIC_MU 32u
#define SLAB_DIELECTRIC_IOR_MAX 3.0f
#define SLAB_DIELECTRIC_MU_MIN 0.02f

// The exact dielectric Fresnel reflectance at cos of incidence cosI and eta = n_t / n_i; 1 under total internal reflection.
float SlabDielectricFresnel(float cosI, float eta)
{
    cosI = saturate(cosI);
    const float sin2T = (1.0f - cosI * cosI) / (eta * eta);
    if (sin2T >= 1.0f)
    {
        return 1.0f;
    }
    const float cosT = sqrt(1.0f - sin2T);
    const float rs = (cosI - eta * cosT) / (cosI + eta * cosT);
    const float rp = (eta * cosI - cosT) / (eta * cosI + cosT);
    return 0.5f * (rs * rs + rp * rp);
}

// The IOR whose normal-incidence reflectance is f0, clamped to [1, 3] (SlabCore DielectricIorFromF0; W229).
float SlabDielectricIorFromF0(float f0)
{
    const float s = sqrt(clamp(f0, 0.0f, 0.999f));
    return clamp((1.0f + s) / (1.0f - s), 1.0f, SLAB_DIELECTRIC_IOR_MAX);
}

// The IOR at a wavelength (nm) for IOR ior at the d line and dispersion 20 / V_d (Cauchy through the Abbe number; SlabCore
// DispersionIor).
float SlabDispersionIor(float ior, float dispersion, float wavelengthNm)
{
    if (dispersion <= 0.0f || wavelengthNm <= 0.0f)
    {
        return ior;
    }
    const float invF2 = 1.0f / (486.13f * 486.13f);
    const float invC2 = 1.0f / (656.27f * 656.27f);
    const float invD2 = 1.0f / (587.56f * 587.56f);
    const float abbe = 20.0f / dispersion;
    const float b = (ior - 1.0f) / (abbe * (invF2 - invC2));
    return ior - b * invD2 + b / (wavelengthNm * wavelengthNm);
}

// The generalised half vector of a refraction (l below), facing +z.
float3 SlabDielectricHalfVector(float3 l, float3 v, float eta)
{
    const float3 h = normalize(v + l * eta);
    return h.z < 0.0f ? -h : h;
}

// f_T (flux form, not times the cosine) for l below, v above; 0 where the half vector does not separate them.
float SlabDielectricTransmission(float alpha, float eta, float3 l, float3 v)
{
    if (v.z <= 0.0f || l.z >= 0.0f || abs(eta - 1.0f) < 1.0e-4f)
    {
        return 0.0f;
    }
    const float3 h = SlabDielectricHalfVector(l, v, eta);
    const float vh = dot(v, h);
    const float lh = dot(l, h);
    if (vh <= 0.0f || lh >= 0.0f)
    {
        return 0.0f;
    }
    const float denom = vh + eta * lh;
    const float f = SlabDielectricFresnel(vh, eta);
    return (1.0f - f) * SlabGgxD(alpha, h) * SlabSmithG2(alpha, -l.z, v.z) * vh * (-lh) * eta * eta / max(v.z * (-l.z) * denom * denom, 1.0e-20f);
}

// f_R (not times the cosine) for l above, with the exact Fresnel.
float SlabDielectricReflection(float alpha, float eta, float3 l, float3 v)
{
    if (v.z <= 0.0f || l.z <= 0.0f)
    {
        return 0.0f;
    }
    const float3 h = normalize(l + v);
    return SlabDielectricFresnel(dot(v, h), eta) * SlabGgxD(alpha, h) * SlabSmithG2(alpha, l.z, v.z) / (4.0f * l.z * v.z);
}

// A refracted visible normal, or a NaN direction under total internal reflection (a failed sample: the lobe's density is
// defective there, which keeps the mixture unbiased).
float3 SlabDielectricSampleTransmission(float alpha, float eta, float3 v, float2 u)
{
    const float3 h = SlabSampleGgxVisibleNormal(v, alpha, u);
    const float c = dot(v, h);
    const float k = 1.0f - (1.0f - c * c) / (eta * eta);
    if (k <= 0.0f)
    {
        return asfloat(0x7fc00000u).xxx;
    }
    const float3 l = normalize(h * (c / eta - sqrt(k)) - v / eta);
    return l.z < 0.0f ? l : asfloat(0x7fc00000u).xxx;
}

// That sampler's density at l (below): D_v(h) eta^2 |l.h| / (v.h + eta l.h)^2.
float SlabDielectricTransmissionPdf(float alpha, float eta, float3 l, float3 v)
{
    if (v.z <= 0.0f || l.z >= 0.0f || abs(eta - 1.0f) < 1.0e-4f)
    {
        return 0.0f;
    }
    const float3 h = SlabDielectricHalfVector(l, v, eta);
    const float vh = dot(v, h);
    const float lh = dot(l, h);
    if (vh <= 0.0f || lh >= 0.0f)
    {
        return 0.0f;
    }
    const float denom = vh + eta * lh;
    const float g1 = 1.0f / (1.0f + SlabSmithLambda(alpha, v.z));
    const float dv = g1 * vh * SlabGgxD(alpha, h) / v.z;
    return dv * eta * eta * (-lh) / max(denom * denom, 1.0e-20f);
}

// (E_R, E_T) at (roughness, eta, mu), trilinear, clamped to the axes: the entering table for eta >= 1, the leaving one below.
float2 SlabLookupDielectric(float roughness, float eta, float mu)
{
#ifdef SLAB_TABLE_DIELECTRIC
    const bool entering = eta >= 1.0f;
    const float ior = entering ? eta : 1.0f / eta;
    uint ki, ri, mi;
    float kw, rw, mw;
    SlabTableCell(ior, 1.0f, SLAB_DIELECTRIC_IOR_MAX, SLAB_DIELECTRIC_IOR, ki, kw);
    SlabTableCell(roughness, SLAB_MIN_ROUGHNESS, 1.0f, SLAB_DIELECTRIC_ROUGHNESS, ri, rw);
    SlabTableCell(mu, SLAB_DIELECTRIC_MU_MIN, 1.0f, SLAB_DIELECTRIC_MU, mi, mw);
    const uint side = entering ? 0u : SLAB_DIELECTRIC_IOR * SLAB_DIELECTRIC_ROUGHNESS;
    float2 sum = 0.0f.xx;
    [unroll]
    for (uint c = 0u; c < 4u; ++c)
    {
        const uint dk = c & 1u;
        const uint dr = c >> 1u;
        const float w = (dk != 0u ? kw : 1.0f - kw) * (dr != 0u ? rw : 1.0f - rw);
        const uint row = side + (ki + dk) * SLAB_DIELECTRIC_ROUGHNESS + ri + dr;
        sum += w * lerp(SLAB_TABLE_DIELECTRIC(row * SLAB_DIELECTRIC_MU + mi), SLAB_TABLE_DIELECTRIC(row * SLAB_DIELECTRIC_MU + mi + 1u), mw);
    }
    return sum;
#else
    return float2(0.0f, 1.0f);
#endif
}

#endif // SLAB_DIELECTRIC_HLSLI
