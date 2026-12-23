#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/constants.hlsli"
#include "include/environmentBright.hlsli"
#include "include/environmentIrradiance.hlsli"

// An environment's diffuse light as order-2 spherical harmonics (EnvironmentSH, structs.hlsli). One group of 1024 threads
// walks every texel of the cube's top mip, weights it by the solid angle it subtends, and reduces; the coefficients are
// written convolved with the clamped cosine and multiplied by the basis constants (kEnvironmentSHScale), so irradiance(n) = sum C_i * P_i(n) with
// P = (1, y, z, x, xy, yz, 3z^2 - 1, xz, x^2 - y^2). The coefficients are overwritten, not accumulated: running it again for
// the same environment gives the same result.
//
// The same walk bounds the texels brighter than ENVIRONMENT_BRIGHT_LUMINANCE (a sun disc in the image) by a cone,
// EnvironmentSH::brightCone, which the path tracer samples as a light: the axis is their excess-weighted mean direction,
// the half-angle reaches the farthest of them plus two texels for bilinear filtering. In a narrow cone their excess leaves the
// harmonics and becomes one direction's light, EnvironmentSH::brightIrradiance.

#define SH_THREADS 1024u

groupshared float3 g_partial[SH_THREADS];
groupshared float g_weight[SH_THREADS];

float3 FaceDirection(uint face, float u, float v)
{
    // u, v in [-1, 1], the cube convention of envToCubemap.hlsl (v grows downwards).
    switch (face) {
        case 0: return float3(+1, -v, -u);
        case 1: return float3(-1, -v, +u);
        case 2: return float3(+u, +1, +v);
        case 3: return float3(+u, -1, -v);
        case 4: return float3(+u, -v, +1);
        default: return float3(-u, -v, -1);
    }
}

[numthreads(SH_THREADS, 1, 1)]
void CSMain(uint thread : SV_GroupIndex)
{
    const uint faceSize = UintRootConstant0;
    const uint samplerIndex = UintRootConstant1;
    const uint environmentIndex = UintRootConstant2;
    // The source cubemap's view, from the pass: the environment's own entry may not be uploaded yet.
    const uint cubemapDescriptorIndex = UintRootConstant3;

    TextureCube<float4> environmentMap = ResourceDescriptorHeap[cubemapDescriptorIndex];
    SamplerState environmentSampler = SamplerDescriptorHeap[samplerIndex];

    float3 sums[9];
    [unroll] for (uint i = 0u; i < 9u; ++i) sums[i] = 0.0f.xxx;
    float weightSum = 0.0f;
    float4 brightSum = 0.0f.xxxx; // Excess luminance times solid angle: xyz weighted by direction, w alone.

    const uint texelsPerFace = faceSize * faceSize;
    const float texelSize = 2.0f / float(faceSize);
    for (uint texel = thread; texel < 6u * texelsPerFace; texel += SH_THREADS) {
        const uint face = texel / texelsPerFace;
        const uint inFace = texel - face * texelsPerFace;
        const uint x = inFace % faceSize;
        const uint y = inFace / faceSize;
        const float u = (float(x) + 0.5f) * texelSize - 1.0f;
        const float v = (float(y) + 0.5f) * texelSize - 1.0f;
        const float lengthSquared = 1.0f + u * u + v * v;
        // Solid angle of the texel: its area on the unit cube face over the cube of its distance.
        const float weight = texelSize * texelSize / (lengthSquared * sqrt(lengthSquared));
        const float3 d = FaceDirection(face, u, v) * rsqrt(lengthSquared);
        const float3 radiance = environmentMap.SampleLevel(environmentSampler, d, 0.0f).rgb * weight;

        [unroll] for (uint basis = 0u; basis < 9u; ++basis) sums[basis] += radiance * EnvironmentSHBasis(basis, d);
        weightSum += weight;
        const float excess = dot(radiance / weight, float3(0.2126f, 0.7152f, 0.0722f)) - ENVIRONMENT_BRIGHT_LUMINANCE;
        if (excess > 0.0f) brightSum += float4(d, 1.0f) * (excess * weight);
    }

    // The texel solid angles sum to 4pi only approximately (they are evaluated at texel centres).
    g_weight[thread] = weightSum;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = SH_THREADS / 2u; stride > 0u; stride >>= 1u) {
        if (thread < stride) g_weight[thread] += g_weight[thread + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    const float normalization = 4.0f * PI / g_weight[0];
    GroupMemoryBarrierWithGroupSync();

    g_partial[thread] = brightSum.xyz;
    g_weight[thread] = brightSum.w;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = SH_THREADS / 2u; stride > 0u; stride >>= 1u) {
        if (thread < stride) {
            g_partial[thread] += g_partial[thread + stride];
            g_weight[thread] += g_weight[thread + stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    const bool hasBright = g_weight[0] > 0.0f;
    // A bright region spread evenly around the sphere has no mean direction: the cone is then the whole sphere.
    const float axisLength = length(g_partial[0]);
    const float3 brightAxis = axisLength > 1e-6f * g_weight[0] ? g_partial[0] / axisLength : float3(0.0f, 1.0f, 0.0f);
    GroupMemoryBarrierWithGroupSync();
    float minimumCos = 1.0f;
    // The bright texels' excess, projected like the whole image and as a surface facing the axis receives it.
    float3 brightSums[9];
    [unroll] for (uint b = 0u; b < 9u; ++b) brightSums[b] = 0.0f.xxx;
    float3 brightIrradiance = 0.0f.xxx;
    if (hasBright) {
        for (uint texel = thread; texel < 6u * texelsPerFace; texel += SH_THREADS) {
            const uint face = texel / texelsPerFace;
            const uint inFace = texel - face * texelsPerFace;
            const float u = (float(inFace % faceSize) + 0.5f) * texelSize - 1.0f;
            const float v = (float(inFace / faceSize) + 0.5f) * texelSize - 1.0f;
            const float lengthSquared = 1.0f + u * u + v * v;
            const float3 d = FaceDirection(face, u, v) * rsqrt(lengthSquared);
            const float3 radiance = environmentMap.SampleLevel(environmentSampler, d, 0.0f).rgb;
            const float luminance = dot(radiance, float3(0.2126f, 0.7152f, 0.0722f));
            if (luminance > ENVIRONMENT_BRIGHT_LUMINANCE) {
                minimumCos = min(minimumCos, dot(d, brightAxis));
                const float weight = texelSize * texelSize / (lengthSquared * sqrt(lengthSquared));
                const float3 excess = radiance * ((1.0f - ENVIRONMENT_BRIGHT_LUMINANCE / luminance) * weight);
                [unroll] for (uint basis = 0u; basis < 9u; ++basis) brightSums[basis] += excess * EnvironmentSHBasis(basis, d);
                brightIrradiance += excess * max(dot(d, brightAxis), 0.0f);
            }
        }
    }
    g_weight[thread] = minimumCos;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = SH_THREADS / 2u; stride > 0u; stride >>= 1u) {
        if (thread < stride) g_weight[thread] = min(g_weight[thread], g_weight[thread + stride]);
        GroupMemoryBarrierWithGroupSync();
    }
    float4 brightCone = 0.0f.xxxx;
    if (hasBright) {
        // A texel subtends at most texelSize radians; two of them cover the bilinear footprint of the edge texels.
        const float halfAngle = min(PI, acos(clamp(g_weight[0], -1.0f, 1.0f)) + 2.0f * texelSize);
        const float sinHalf = sin(0.5f * halfAngle);
        brightCone = float4(brightAxis, max(2.0f * sinHalf * sinHalf, 1e-7f));
    }
    const bool brightApart = hasBright && brightCone.w <= ENVIRONMENT_BRIGHT_APART_MAX_CONE;
    if (brightApart) {
        [unroll] for (uint b = 0u; b < 9u; ++b) sums[b] -= brightSums[b];
    }
    GroupMemoryBarrierWithGroupSync();
    g_partial[thread] = brightApart ? brightIrradiance : 0.0f.xxx;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = SH_THREADS / 2u; stride > 0u; stride >>= 1u) {
        if (thread < stride) g_partial[thread] += g_partial[thread + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    const float3 brightTotal = g_partial[0] * normalization;
    GroupMemoryBarrierWithGroupSync();

    // The bright part's sampling table (environmentBright.hlsli): one cell per thread, weighted by the largest excess luminance
    // among 4 x 4 points spread over the cell (its corners' rings and wedges included) times the cell's solid angle, then an
    // inclusive scan and normalisation. A cell the points miss keeps weight 0; the uniform share of the mixture covers it.
    float cellWeight = 0.0f;
    if (hasBright) {
        float largest = 0.0f;
        [unroll] for (uint s = 0u; s < 16u; ++s) {
            const float2 uv = float2(float(s / 4u), float(s % 4u)) / 3.0f;
            const float3 d = EnvironmentBrightCellDirection(brightCone, thread, min(uv, 0.999f));
            const float3 radiance = environmentMap.SampleLevel(environmentSampler, d, 0.0f).rgb;
            largest = max(largest, dot(radiance, float3(0.2126f, 0.7152f, 0.0722f)) - ENVIRONMENT_BRIGHT_LUMINANCE);
        }
        cellWeight = max(largest, 0.0f) * EnvironmentBrightCellFraction(thread);
    }
    g_weight[thread] = cellWeight;
    GroupMemoryBarrierWithGroupSync();
    for (uint offset = 1u; offset < SH_THREADS; offset <<= 1u) {
        float sum = g_weight[thread];
        if (thread >= offset) sum += g_weight[thread - offset];
        GroupMemoryBarrierWithGroupSync();
        g_weight[thread] = sum;
        GroupMemoryBarrierWithGroupSync();
    }
    const float tableTotal = g_weight[SH_THREADS - 1u];
    // No weight at all (no bright part, or every point missed it): the table is uniform in solid angle, ring k holding
    // (2k + 1) / N^3 per cell, whose running sum to the end of ring k is (k + 1)^2 / N^2 over the wedges before it.
    const uint ring = thread / ENVIRONMENT_BRIGHT_GRID;
    const uint wedge = thread % ENVIRONMENT_BRIGHT_GRID;
    const float n = float(ENVIRONMENT_BRIGHT_GRID);
    const float uniformCdf = (float(ring * ring) + (float(wedge) + 1.0f) * (2.0f * float(ring) + 1.0f) / n) / (n * n);
    const float brightCdf = tableTotal > 0.0f ? (thread + 1u == SH_THREADS ? 1.0f : g_weight[thread] / tableTotal) : uniformCdf;
    GroupMemoryBarrierWithGroupSync();

    RWStructuredBuffer<EnvironmentSH> coefficients = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::IrradianceSHBuffer)];
    coefficients[environmentIndex].brightCdf[thread] = brightCdf;
    [unroll] for (uint c = 0u; c < 9u; ++c) {
        g_partial[thread] = sums[c];
        GroupMemoryBarrierWithGroupSync();
        for (uint stride = SH_THREADS / 2u; stride > 0u; stride >>= 1u) {
            if (thread < stride) g_partial[thread] += g_partial[thread + stride];
            GroupMemoryBarrierWithGroupSync();
        }
        if (thread == 0u) {
            coefficients[environmentIndex].coefficients[c] = float4(g_partial[0] * (normalization * kEnvironmentSHScale[c]), c == 0u ? 1.0f : 0.0f);
            if (c == 0u) {
                coefficients[environmentIndex].brightCone = brightCone;
                coefficients[environmentIndex].brightIrradiance = float4(brightTotal, 0.0f);
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
}
