#ifndef SLAB_TABLES_HLSLI
#define SLAB_TABLES_HLSLI

// The slab BSDF's directional-albedo tables (SlabCore's quadratures, SlabReference.h), read with bilinear interpolation. The
// includer says where they live by defining three loaders, so the same code serves the renderer's bindings and the tests'
// buffers:
//   SLAB_TABLE_GGX(index)     float2: GGX single-scattering albedo split (a, b) at [roughness][mu]
//   SLAB_TABLE_GGX_F82(index) float:  the F82 term c at [roughness][mu] (OP10.2; SlabCore GgxAlbedoTerms::c), optional: an
//                             includer without it reads zero (no F82 correction in image-based light)
//   SLAB_TABLE_FON(index)     float:  E_FON(sigma, mu) at [sigma][mu]
//   SLAB_TABLE_AVERAGE(index) float2: per roughness, 2 x the mu-weighted moments of a and b (their sum is Ess_avg)
//   SLAB_TABLE_FUZZ(index)    float4: the fuzz LTC lobe's (aInv, bInv), its albedo R and the reciprocal lobe's albedo A at
//                             [fuzz roughness][mu]; then one row, x the cosine-weighted average of A per fuzz roughness
//                             (SlabCore SlabTables::fuzz)
// Axes: perceptual roughness clamped to [SLAB_MIN_ROUGHNESS, 1] in SLAB_TABLE_ROUGHNESS steps, sigma in [0, 1] in
// SLAB_TABLE_SIGMA steps, mu in [0, 1] in SLAB_TABLE_MU steps; the fuzz table's fuzz roughness and mu both in [0, 1] in
// SLAB_TABLE_FUZZ_SIZE steps; all endpoints included.

#include "MaterialsShaders/include/slabClosureEval.hlsli"

#ifndef SLAB_TABLE_ROUGHNESS
#define SLAB_TABLE_ROUGHNESS 64
#endif
#ifndef SLAB_TABLE_SIGMA
#define SLAB_TABLE_SIGMA 16
#endif
#ifndef SLAB_TABLE_MU
#define SLAB_TABLE_MU 128
#endif
#ifndef SLAB_TABLE_FUZZ_SIZE
#define SLAB_TABLE_FUZZ_SIZE 32
#endif
#define SLAB_MIN_ROUGHNESS 0.06f

// The cell and fraction of x in [lo, hi] on an n-node axis.
void SlabTableCell(float x, float lo, float hi, uint n, out uint i0, out float t)
{
    const float u = saturate((x - lo) / (hi - lo)) * float(n - 1u);
    i0 = min(uint(u), n - 2u);
    t = u - float(i0);
}

float SlabClampRoughness(float roughness)
{
    return clamp(roughness, SLAB_MIN_ROUGHNESS, 1.0f);
}

float SlabRoughnessToAlpha(float roughness)
{
    const float r = SlabClampRoughness(roughness);
    return r * r;
}

// 1 - (a + b) of one node, exact in float for the stored a and b: (1 - a) - b subtracts without rounding where a lies in
// [0.5, 1] and b is near 1 - a (Sterbenz), which is where 1 - Ess is small.
float SlabGgxComplement(float2 node)
{
    return (1.0f - node.x) - node.y;
}

#ifndef SLAB_TABLE_GGX_F82
#define SLAB_TABLE_GGX_F82(i) 0.0f
#endif

// The F82 term c (bilinear, as SlabLookupGgx): the GGX albedo with F = (v . h)(1 - v . h)^6.
float SlabLookupGgxF82(float roughness, float mu)
{
    uint r0;
    float tr;
    uint m0;
    float tm;
    SlabTableCell(SlabClampRoughness(roughness), SLAB_MIN_ROUGHNESS, 1.0f, SLAB_TABLE_ROUGHNESS, r0, tr);
    SlabTableCell(mu, 0.0f, 1.0f, SLAB_TABLE_MU, m0, tm);
    const uint base = r0 * SLAB_TABLE_MU + m0;
    const float v00 = SLAB_TABLE_GGX_F82(base);
    const float v01 = SLAB_TABLE_GGX_F82(base + 1u);
    const float v10 = SLAB_TABLE_GGX_F82(base + SLAB_TABLE_MU);
    const float v11 = SLAB_TABLE_GGX_F82(base + SLAB_TABLE_MU + 1u);
    return lerp(lerp(v00, v01, tm), lerp(v10, v11, tm), tr);
}

SlabGgxAlbedo SlabLookupGgx(float roughness, float mu)
{
    uint r0;
    float tr;
    uint m0;
    float tm;
    SlabTableCell(SlabClampRoughness(roughness), SLAB_MIN_ROUGHNESS, 1.0f, SLAB_TABLE_ROUGHNESS, r0, tr);
    SlabTableCell(mu, 0.0f, 1.0f, SLAB_TABLE_MU, m0, tm);
    const uint base = r0 * SLAB_TABLE_MU + m0;
    const float2 v00 = SLAB_TABLE_GGX(base);
    const float2 v01 = SLAB_TABLE_GGX(base + 1u);
    const float2 v10 = SLAB_TABLE_GGX(base + SLAB_TABLE_MU);
    const float2 v11 = SLAB_TABLE_GGX(base + SLAB_TABLE_MU + 1u);
    const float2 v = lerp(lerp(v00, v01, tm), lerp(v10, v11, tm), tr);
    SlabGgxAlbedo albedo;
    albedo.a = v.x;
    albedo.b = v.y;
    albedo.complement = lerp(lerp(SlabGgxComplement(v00), SlabGgxComplement(v01), tm), lerp(SlabGgxComplement(v10), SlabGgxComplement(v11), tm), tr);
    return albedo;
}

float SlabLookupFon(float sigma, float mu)
{
    uint s0;
    float ts;
    uint m0;
    float tm;
    SlabTableCell(sigma, 0.0f, 1.0f, SLAB_TABLE_SIGMA, s0, ts);
    SlabTableCell(mu, 0.0f, 1.0f, SLAB_TABLE_MU, m0, tm);
    const uint base = s0 * SLAB_TABLE_MU + m0;
    return lerp(lerp(SLAB_TABLE_FON(base), SLAB_TABLE_FON(base + 1u), tm),
        lerp(SLAB_TABLE_FON(base + SLAB_TABLE_MU), SLAB_TABLE_FON(base + SLAB_TABLE_MU + 1u), tm), ts);
}

// The fuzz table at (fuzz roughness, mu), bilinear: (aInv, bInv, R, A).
float4 SlabLookupFuzz(float roughness, float mu)
{
    uint r0;
    float tr;
    uint m0;
    float tm;
    SlabTableCell(roughness, 0.0f, 1.0f, SLAB_TABLE_FUZZ_SIZE, r0, tr);
    SlabTableCell(mu, 0.0f, 1.0f, SLAB_TABLE_FUZZ_SIZE, m0, tm);
    const uint base = r0 * SLAB_TABLE_FUZZ_SIZE + m0;
    return lerp(lerp(SLAB_TABLE_FUZZ(base), SLAB_TABLE_FUZZ(base + 1u), tm),
        lerp(SLAB_TABLE_FUZZ(base + SLAB_TABLE_FUZZ_SIZE), SLAB_TABLE_FUZZ(base + SLAB_TABLE_FUZZ_SIZE + 1u), tm), tr);
}

// The reciprocal fuzz lobe's albedo A averaged over cosine-weighted views (the averages row), linear in roughness.
float SlabFuzzAverage(float roughness)
{
    uint r0;
    float tr;
    SlabTableCell(roughness, 0.0f, 1.0f, SLAB_TABLE_FUZZ_SIZE, r0, tr);
    const uint row = SLAB_TABLE_FUZZ_SIZE * SLAB_TABLE_FUZZ_SIZE;
    return lerp(SLAB_TABLE_FUZZ(row + r0).x, SLAB_TABLE_FUZZ(row + r0 + 1u).x, tr);
}

// EON's closed-form hemispherical average of E_FON: A (1 + B sigma).
float SlabFonAverage(float sigma)
{
    const float a = 1.0f / (1.0f + (0.5f - 2.0f / (3.0f * SLAB_PI)) * sigma);
    const float b = 2.0f / 3.0f - 28.0f / (15.0f * SLAB_PI);
    return a * (1.0f + b * sigma);
}

// The albedo split's cosine-weighted averages (A, B) at a roughness, linear in roughness.
SlabGgxAlbedo SlabLookupGgxAverage(float roughness)
{
    uint r0;
    float tr;
    SlabTableCell(SlabClampRoughness(roughness), SLAB_MIN_ROUGHNESS, 1.0f, SLAB_TABLE_ROUGHNESS, r0, tr);
    const float2 m0 = SLAB_TABLE_AVERAGE(r0);
    const float2 m1 = SLAB_TABLE_AVERAGE(r0 + 1u);
    const float2 m = lerp(m0, m1, tr);
    SlabGgxAlbedo average;
    average.a = m.x;
    average.b = m.y;
    average.complement = lerp(SlabGgxComplement(m0), SlabGgxComplement(m1), tr);
    return average;
}

// The compensated specular albedo's cosine-weighted average at a roughness (SlabSpecularAverageOf).
float3 SlabSpecularAverage(float3 f0, float3 f90, float roughness)
{
    return SlabSpecularAverageOf(f0, f90, SlabLookupGgxAverage(roughness));
}

// A cover's interreflection (SlabCore SlabCompose.h CoverInterreflection, which derives it): from the cover's mean specular
// albedo, IOR and T(1), and the cosine-weighted albedos of what lies beneath it, the factors on the diffuse and specular
// lobes below and on emission from below.
#define SLAB_COVER_MAX_RETURN 0.999f
#define SLAB_COVER_DIFFUSE_ROUTE 0.01f
void SlabCoverInterreflection(float3 coverAverageAlbedo, float ior, float3 transmittance, float3 belowDiffuse, float3 belowSpecular,
    out float3 diffuseScale, out float3 specularScale, out float3 emissionScale)
{
    const float inverseEta2 = 1.0f / max(ior * ior, 1.0f);
    const float3 e = saturate(coverAverageAlbedo);
    const float3 ad = saturate(belowDiffuse);
    const float3 aspec = saturate(belowSpecular);
    const float3 t2 = saturate(transmittance) * saturate(transmittance);
    const float3 t4 = t2 * t2;
    const float3 kd = 1.0f - (1.0f - e) * inverseEta2;
    const float3 r = min((ad * kd + aspec * e) * t4, SLAB_COVER_MAX_RETURN);
    const float3 escape = ad * (1.0f - kd) + aspec * (1.0f - e);
    const float3 later = r * escape / (1.0f - r);
    const float3 toDiffuse = ad / (ad + SLAB_COVER_DIFFUSE_ROUTE);
    diffuseScale = inverseEta2 * (1.0f + toDiffuse * later / max(ad * (1.0f - kd), 1.0e-12f));
    specularScale = 1.0f + (1.0f - toDiffuse) * later / max(aspec * (1.0f - e), 1.0e-12f);
    emissionScale = inverseEta2 * (1.0f + kd * t4 * escape / ((1.0f - r) * max(1.0f - kd, 1.0e-12f)));
}

// A closure and its directional terms for one light and view.
SlabClosureTerms SlabLookupTerms(SlabClosure closure, float roughness, float muL, float muV)
{
    SlabClosureTerms terms;
    terms.ggxV = SlabLookupGgx(roughness, muV);
    terms.ggxL = SlabLookupGgx(roughness, muL);
    terms.ggxAverage = SlabLookupGgxAverage(roughness);
    terms.specularAverage = SlabSpecularAverageOf(closure.f0, closure.f90, terms.ggxAverage);
    terms.fonV = SlabLookupFon(closure.diffuseRoughness, muV);
    terms.fonL = SlabLookupFon(closure.diffuseRoughness, muL);
    terms.fonAverage = SlabFonAverage(closure.diffuseRoughness);
    return terms;
}

#endif // SLAB_TABLES_HLSLI
