#ifndef SLAB_GLINT_HLSLI
#define SLAB_GLINT_HLSLI

// Glints (docs/material/Slab_Implementation_Plan.md P5b.2): Kemppinen et al. 2025's glinty NDF, D(h) S(x, T(h)) with S of mean
// 1. The CPU twin is SlabCore/include/SlabCore/SlabGlint.h, which documents the conventions; this file follows it formula for
// formula in float, with no dependencies, so material evaluation (SlabGlintPrepare, SlabEncodeGlint), deferred decode and
// lighting (SlabGlintModulation, through slabExtensionGlint.hlsli) share it.

#define SLAB_GLINT_LEVEL_SCALE 8.0f
#define SLAB_GLINT_ROULETTE_SOFTNESS 0.1f
#define SLAB_GLINT_PERIOD_BITS 15u
#define SLAB_GLINT_PERIOD_CELLS (1u << SLAB_GLINT_PERIOD_BITS)
#define SLAB_GLINT_FRACTION_BITS 11u
#define SLAB_GLINT_MAX_EXPLICIT_LEVEL 16u
#define SLAB_GLINT_MIN_MICRO_ROUGHNESS 1.0e-3f
#define SLAB_GLINT_MAX_MICRO_ROUGHNESS 1.0f
#define SLAB_GLINT_MIN_FOOTPRINT_SIGMA (1.0f / 64.0f)
#define SLAB_GLINT_PI 3.14159265358979f
#define SLAB_GLINT_INV_SQRT2 0.70710678118654752f

struct SlabGlintContext
{
    uint2 cell;       // the point's l0-cell, mod SLAB_GLINT_PERIOD_CELLS
    float2 fraction;  // its position within the cell
    uint level;       // l0
    float blend;      // the upper level's weight
    float3 sigma;     // footprint covariance in l0-cells: xx, xy, yy
    float microRoughness;
};

// A material's glint description after lowering (MaterialDescription glint, SlabGlint.h GlintParameters).
struct SlabGlintParameters
{
    float density;        // candidate facets per unit UV area
    float microRoughness; // alpha*
    float filterWidth;    // f, in pixels
};

// MaterialGlint as material data carries it: float4(density, microRoughness, filterWidth, 0) (PackMaterialGlint).
SlabGlintParameters SlabUnpackGlintParameters(float4 packed)
{
    SlabGlintParameters p;
    p.density = packed.x;
    p.microRoughness = packed.y;
    p.filterWidth = packed.z;
    return p;
}

SlabGlintContext SlabGlintPrepare(SlabGlintParameters p, float2 uv, float2 dUVdx, float2 dUVdy)
{
    SlabGlintContext c;
    c.microRoughness = clamp(p.microRoughness, SLAB_GLINT_MIN_MICRO_ROUGHNESS, SLAB_GLINT_MAX_MICRO_ROUGHNESS);
    const float r0 = sqrt(max(p.density, 1.0e-12f));
    // Gradients scaled to level-0 cells first, so the products stay in range at high densities.
    const float2 dx = dUVdx * (p.filterWidth * r0);
    const float2 dy = dUVdy * (p.filterWidth * r0);
    const float sxx = dx.x * dx.x + dy.x * dy.x;
    const float sxy = dx.x * dx.y + dy.x * dy.y;
    const float syy = dx.y * dx.y + dy.y * dy.y;
    const float major = 0.5f * (sxx + syy) + sqrt(max(0.25f * (sxx - syy) * (sxx - syy) + sxy * sxy, 0.0f));
    const float lambda = max(0.0f, log2(SLAB_GLINT_LEVEL_SCALE * sqrt(max(major, 1.0e-30f))));
    c.level = min((uint)floor(lambda), 63u);
    c.blend = c.level == 63u ? 0.0f : lambda - (float)c.level;
    const float cellScale = exp2(-(float)c.level);
    const float floor2 = SLAB_GLINT_MIN_FOOTPRINT_SIGMA * SLAB_GLINT_MIN_FOOTPRINT_SIGMA;
    const float s2 = cellScale * cellScale;
    c.sigma = float3(sxx * s2 + floor2, sxy * s2, syy * s2 + floor2);
    // The position in l0-cells: the fraction from the unwrapped value, then only the whole cell wrapped to the lattice's
    // period (exact for integers below 2^24). Wrapping first left a negative coordinate near 2^15, where float resolves only
    // 2^-9 of a cell.
    const float period = (float)SLAB_GLINT_PERIOD_CELLS;
    const float2 x = uv * (r0 * cellScale);
    const float2 whole = floor(x);
    c.fraction = saturate(x - whole);
    c.cell = ((uint2)(whole - floor(whole / period) * period)) % SLAB_GLINT_PERIOD_CELLS;
    return c;
}

float2 SlabGlintToDisk(float3 h, float alpha)
{
    return normalize(float3(h.xy / alpha, h.z)).xy;
}

// 1 - |T(h)|^2, as v.z^2 for v = normalize(h.xy / alpha, h.z): 1 - dot(q, q) cancels at grazing half vectors.
float SlabGlintDiskComplement(float3 h, float alpha)
{
    const float z = normalize(float3(h.xy / alpha, h.z)).z;
    return z * z;
}

float3 SlabGlintFromDisk(float2 q, float alpha)
{
    return normalize(float3(alpha * q, sqrt(max(0.0f, 1.0f - dot(q, q)))));
}

float SlabGlintAngularSigma(float oneMinusQ2, float alpha, float microRoughness)
{
    return max(microRoughness * oneMinusQ2 * SLAB_GLINT_INV_SQRT2 / alpha, 1.0e-6f);
}

// pcg4d (Jarzynski and Olano 2020).
uint4 SlabGlintHash(uint4 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.w;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v.w += v.y * v.z;
    v ^= v >> 16u;
    v.x += v.y * v.w;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v.w += v.y * v.z;
    return v;
}

float4 SlabGlintUnit(uint4 u)
{
    return float4(u >> 8u) * (1.0f / 16777216.0f);
}

float SlabGlintRoulette(float r, float w)
{
    const float a = max(0.0f, r - SLAB_GLINT_ROULETTE_SOFTNESS);
    const float b = min(1.0f, r + SLAB_GLINT_ROULETTE_SOFTNESS);
    const float t = saturate((w - a) / max(b - a, 1.0e-6f));
    return t * t * (3.0f - 2.0f * t);
}

// erf, Abramowitz and Stegun 7.1.26 (absolute error below 1.5e-7).
float SlabGlintErf(float x)
{
    const float s = x < 0.0f ? -1.0f : 1.0f;
    const float a = abs(x);
    const float t = 1.0f / (1.0f + 0.3275911f * a);
    const float y = 1.0f - (((((1.061405429f * t - 1.453152027f) * t) + 1.421413741f) * t - 0.284496736f) * t + 0.254829592f) * t * exp(-a * a);
    return s * y;
}

float SlabGlintInterval(float center, float sigma, float lo, float hi)
{
    if (hi <= lo)
    {
        return 0.0f;
    }
    const float scale = SLAB_GLINT_INV_SQRT2 / sigma;
    return 0.5f * (SlabGlintErf((hi - center) * scale) - SlabGlintErf((lo - center) * scale));
}

float SlabGlintRectangle(float2 q, float sigma, float2 lo, float2 hi)
{
    return SlabGlintInterval(q.x, sigma, lo.x, hi.x) * SlabGlintInterval(q.y, sigma, lo.y, hi.y);
}

// One level's explicit sum (roulette weight w) plus w times its compensation, before the division by the square's mass.
float SlabGlintLevel(SlabGlintContext c, uint level, float w, float2 q, float sigmaA, float whole)
{
    if (level > SLAB_GLINT_MAX_EXPLICIT_LEVEL)
    {
        return w * whole;
    }
    const uint shift = level - c.level;
    const uint period = SLAB_GLINT_PERIOD_CELLS >> shift;
    const uint2 cellL = c.cell >> shift;
    const float spatialScale = (float)(1u << shift);
    const float2 fractionL = ((float2)(c.cell & ((1u << shift) - 1u)) + c.fraction) / spatialScale;
    const float det = max(c.sigma.x * c.sigma.z - c.sigma.y * c.sigma.y, 1.0e-30f);
    const float3 inverse = float3(c.sigma.z, -c.sigma.y, c.sigma.x) / det;
    const float spatialNorm = 1.0f / (2.0f * SLAB_GLINT_PI * sqrt(det));
    const float cellsPerAxis = (float)(1u << level);
    const float cellWidth = 2.0f / cellsPerAxis;
    const int2 baseS = int2(fractionL.x < 0.5f ? -1 : 0, fractionL.y < 0.5f ? -1 : 0);
    const int2 baseA = int2(floor((q + 1.0f) * 0.5f * cellsPerAxis - 0.5f));
    const float inverseTwoSigma2 = 0.5f / (sigmaA * sigmaA);
    const float angularNorm = 1.0f / (2.0f * SLAB_GLINT_PI * sigmaA * sigmaA);
    float sum = 0.0f;
    [unroll]
    for (uint s = 0; s < 4u; ++s)
    {
        const int2 r = baseS + int2(s & 1u, s >> 1u);
        const uint2 cellS = (uint2)((int2)cellL + r + (int)period) % period;
        [unroll]
        for (uint a = 0; a < 4u; ++a)
        {
            const int2 cellA = baseA + int2(a & 1u, a >> 1u);
            if (any(cellA < 0) || any(cellA >= (int)cellsPerAxis))
            {
                continue;
            }
            const uint4 h = SlabGlintHash(uint4(cellS, (uint)cellA.x | ((uint)cellA.y << 16u), level));
            const float4 j = SlabGlintUnit(h);
            const float2 mu = ((float2)cellA + j.zw) * cellWidth - 1.0f;
            if (dot(mu, mu) > 1.0f)
            {
                continue;
            }
            const float roulette = SlabGlintUnit(SlabGlintHash(h)).x;
            const float2 d = (fractionL - ((float2)r + j.xy)) * spatialScale;
            const float gs = spatialNorm * exp(-0.5f * (inverse.x * d.x * d.x + 2.0f * inverse.y * d.x * d.y + inverse.z * d.y * d.y));
            const float2 dq = q - mu;
            const float ga = angularNorm * exp(-dot(dq, dq) * inverseTwoSigma2);
            sum += SlabGlintRoulette(roulette, w) * gs * ga;
        }
    }
    const float explicitSum = sum * 4.0f * exp2(-2.0f * (float)c.level);
    const float2 lo = max(-1.0f.xx, (float2)baseA * cellWidth - 1.0f);
    const float2 hi = min(1.0f.xx, (float2)(baseA + 2) * cellWidth - 1.0f);
    const float compensation = max(0.0f, whole - SlabGlintRectangle(q, sigmaA, lo, hi));
    return explicitSum + w * compensation;
}

// S(x, T(h)) for h in the closure's frame, alpha its GGX alpha. Zero below the horizon.
float SlabGlintModulation(SlabGlintContext c, float alpha, float3 h)
{
    if (h.z <= 0.0f)
    {
        return 0.0f;
    }
    const float2 q = SlabGlintToDisk(h, alpha);
    const float sigmaA = SlabGlintAngularSigma(SlabGlintDiskComplement(h, alpha), alpha, c.microRoughness);
    const float whole = SlabGlintRectangle(q, sigmaA, -1.0f.xx, 1.0f.xx);
    if (whole <= 0.0f)
    {
        return 0.0f;
    }
    float s = 0.0f;
    const float w0 = 1.0f - c.blend;
    [branch]
    if (w0 > 0.0f)
    {
        s += SlabGlintLevel(c, c.level, w0, q, sigmaA, whole);
    }
    [branch]
    if (c.blend > 0.0f)
    {
        s += SlabGlintLevel(c, c.level + 1u, c.blend, q, sigmaA, whole);
    }
    return s / whole;
}

// Deferred storage (SlabGlint.h EncodeGlint): Builtin::Surface::SlabGlint, R32G32B32A32_UInt.
uint SlabGlintMicroRoughnessCode(float m)
{
    const float v = log(clamp(m, SLAB_GLINT_MIN_MICRO_ROUGHNESS, SLAB_GLINT_MAX_MICRO_ROUGHNESS) / SLAB_GLINT_MIN_MICRO_ROUGHNESS)
        / log(SLAB_GLINT_MAX_MICRO_ROUGHNESS / SLAB_GLINT_MIN_MICRO_ROUGHNESS);
    return (uint)round(saturate(v) * 255.0f);
}

uint4 SlabEncodeGlint(SlabGlintContext c)
{
    uint4 bits;
    const float scale = (float)(1u << SLAB_GLINT_FRACTION_BITS);
    [unroll]
    for (uint a = 0; a < 2u; ++a)
    {
        uint cell = c.cell[a] % SLAB_GLINT_PERIOD_CELLS;
        uint fraction = (uint)round(saturate(c.fraction[a]) * scale);
        if (fraction >= (1u << SLAB_GLINT_FRACTION_BITS))
        {
            fraction = 0u;
            cell = (cell + 1u) % SLAB_GLINT_PERIOD_CELLS;
        }
        bits[a] = (cell << SLAB_GLINT_FRACTION_BITS) | fraction;
    }
    bits.x |= min(c.level, 63u) << 26u;
    bits.z = f32tof16(c.sigma.x) | (f32tof16(c.sigma.y) << 16u);
    bits.w = f32tof16(c.sigma.z) | ((uint)round(saturate(c.blend) * 255.0f) << 16u) | (SlabGlintMicroRoughnessCode(c.microRoughness) << 24u);
    return bits;
}

SlabGlintContext SlabDecodeGlint(uint4 bits)
{
    SlabGlintContext c;
    const uint fractionMask = (1u << SLAB_GLINT_FRACTION_BITS) - 1u;
    const uint cellMask = SLAB_GLINT_PERIOD_CELLS - 1u;
    c.cell = (bits.xy >> SLAB_GLINT_FRACTION_BITS) & cellMask;
    c.fraction = (float2)(bits.xy & fractionMask) / (float)(1u << SLAB_GLINT_FRACTION_BITS);
    c.level = bits.x >> 26u;
    c.sigma = float3(f16tof32(bits.z & 0xffffu), f16tof32(bits.z >> 16u), f16tof32(bits.w & 0xffffu));
    c.blend = (float)((bits.w >> 16u) & 0xffu) / 255.0f;
    c.microRoughness = SLAB_GLINT_MIN_MICRO_ROUGHNESS
        * pow(SLAB_GLINT_MAX_MICRO_ROUGHNESS / SLAB_GLINT_MIN_MICRO_ROUGHNESS, (float)(bits.w >> 24u) / 255.0f);
    return c;
}

#endif // SLAB_GLINT_HLSLI
