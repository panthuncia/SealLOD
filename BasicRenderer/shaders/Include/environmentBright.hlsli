#ifndef __ENVIRONMENT_BRIGHT_HLSLI__
#define __ENVIRONMENT_BRIGHT_HLSLI__

#include "include/structs.hlsli"
#include "include/constants.hlsli"

// The environment's bright part (texels above ENVIRONMENT_BRIGHT_LUMINANCE, a sun disc and its halo) as a light the path tracer
// samples in proportion to its radiance. A sky's sun concentrates most of that energy within a fraction of a degree while its
// halo stays above the threshold several degrees out (sky.hdr: 87% of the excess within 0.3 degrees, the region reaching 5.9),
// so drawing directions uniformly over the bounding cone (EnvironmentSH::brightCone) hits the core on about one light sample
// in a hundred, each weighted a hundredfold: unbiased, but white single-pixel fireflies (BF-36).
//
// The cone is divided into a polar grid in its disc parameterisation: a direction at angle theta from the axis has disc radius
// r = sqrt((1 - cos theta) / w), w = 1 - cos of the cone's half-angle, and azimuth phi about the axis. Ring k covers
// r in [k, k + 1) / N and wedge j covers phi in [j, j + 1) * 2 pi / N, N = ENVIRONMENT_BRIGHT_GRID. Uniform r^2 is uniform
// solid angle, so cell (k, j) subtends (2k + 1) / N^3 of the cone, and the inner rings are small around the axis, which is the
// excess-weighted mean direction (the sun's centre). EnvironmentSHPass weights each cell by the largest excess luminance among
// sample points inside it times its solid angle (EnvironmentSH::brightCdf, cumulative and normalised).
//
// Directions are drawn from a defensive mixture: ENVIRONMENT_BRIGHT_TABLE_SHARE from the table (a cell by its weight, then
// uniformly in solid angle within it), the rest uniformly over the cone. The mixture's density is positive wherever the cone
// is, so a bright texel the table's sample points missed still has a finite weight, and both estimators (the light sample and
// a BSDF ray's MIS weight) use the mixture's density.

#define ENVIRONMENT_BRIGHT_TABLE_SHARE 0.9f

// A tangent frame about axis (Duff et al. 2017, "Building an Orthonormal Basis, Revisited").
void EnvironmentBrightFrame(float3 axis, out float3 tangent, out float3 bitangent)
{
    const float s = axis.z >= 0.0f ? 1.0f : -1.0f;
    const float a = -1.0f / (s + axis.z);
    const float b = axis.x * axis.y * a;
    tangent = float3(1.0f + s * axis.x * axis.x * a, s * b, -s * axis.x);
    bitangent = float3(b, s + axis.y * axis.y * a, -axis.y);
}

// The fraction of the cone's solid angle cell `cell` (ring cell / N, wedge cell % N) subtends.
float EnvironmentBrightCellFraction(uint cell)
{
    const float n = float(ENVIRONMENT_BRIGHT_GRID);
    const float k = float(cell / ENVIRONMENT_BRIGHT_GRID);
    return (2.0f * k + 1.0f) / (n * n * n);
}

// The direction at (ring fraction, wedge fraction) uv in [0, 1)^2 of cell `cell`, uniform in solid angle within the cell.
float3 EnvironmentBrightCellDirection(float4 cone, uint cell, float2 uv)
{
    const float n = float(ENVIRONMENT_BRIGHT_GRID);
    const float k = float(cell / ENVIRONMENT_BRIGHT_GRID);
    const float j = float(cell % ENVIRONMENT_BRIGHT_GRID);
    const float r0 = k / n;
    const float r1 = (k + 1.0f) / n;
    const float r2 = lerp(r0 * r0, r1 * r1, uv.x);
    const float oneMinusCos = r2 * cone.w;
    const float cosTheta = 1.0f - oneMinusCos;
    // sin from 1 - cos keeps precision for the narrow cones a sun makes: sin^2 = (1 - cos)(1 + cos).
    const float sinTheta = sqrt(max(oneMinusCos * (2.0f - oneMinusCos), 0.0f));
    const float phi = (j + uv.y) * (2.0f * PI / n);
    float3 tangent, bitangent;
    EnvironmentBrightFrame(cone.xyz, tangent, bitangent);
    return normalize(cone.xyz * cosTheta + (tangent * cos(phi) + bitangent * sin(phi)) * sinTheta);
}

// The cell `direction` falls in, false when it is outside the cone.
bool EnvironmentBrightCellOf(float4 cone, float3 direction, out uint cell)
{
    cell = 0u;
    // 1 - cos(theta) from the chord: a cone a few texels wide is lost in the rounding of 1 - dot.
    const float3 chord = direction - cone.xyz;
    const float oneMinusCos = 0.5f * dot(chord, chord);
    if (!(cone.w > 0.0f) || oneMinusCos > cone.w) return false;
    const float n = float(ENVIRONMENT_BRIGHT_GRID);
    const uint k = min(uint(sqrt(max(oneMinusCos, 0.0f) / cone.w) * n), ENVIRONMENT_BRIGHT_GRID - 1u);
    float3 tangent, bitangent;
    EnvironmentBrightFrame(cone.xyz, tangent, bitangent);
    float phi = atan2(dot(direction, bitangent), dot(direction, tangent));
    if (phi < 0.0f) phi += 2.0f * PI;
    const uint j = min(uint(phi * (n / (2.0f * PI))), ENVIRONMENT_BRIGHT_GRID - 1u);
    cell = k * ENVIRONMENT_BRIGHT_GRID + j;
    return true;
}

// The probability the table gives cell `cell`.
float EnvironmentBrightCellProbability(StructuredBuffer<EnvironmentSH> environments, uint environmentIndex, uint cell)
{
    const float below = cell > 0u ? environments[environmentIndex].brightCdf[cell - 1u] : 0.0f;
    return max(environments[environmentIndex].brightCdf[cell] - below, 0.0f);
}

// The mixture's solid-angle density at `direction`; 0 outside the cone.
float EnvironmentBrightPdf(StructuredBuffer<EnvironmentSH> environments, uint environmentIndex, float3 direction)
{
    const float4 cone = environments[environmentIndex].brightCone;
    uint cell;
    if (!EnvironmentBrightCellOf(cone, direction, cell)) return 0.0f;
    const float solidAngle = 2.0f * PI * cone.w;
    const float table = EnvironmentBrightCellProbability(environments, environmentIndex, cell) / (EnvironmentBrightCellFraction(cell) * solidAngle);
    return ENVIRONMENT_BRIGHT_TABLE_SHARE * table + (1.0f - ENVIRONMENT_BRIGHT_TABLE_SHARE) / solidAngle;
}

// Draws a direction from the mixture with three uniform numbers. The density to weight it with is EnvironmentBrightPdf.
float3 EnvironmentBrightSample(StructuredBuffer<EnvironmentSH> environments, uint environmentIndex, float pick, float2 uv)
{
    const float4 cone = environments[environmentIndex].brightCone;
    if (pick >= ENVIRONMENT_BRIGHT_TABLE_SHARE) {
        // Uniform over the cone: a uniform r^2 and phi over the whole disc.
        const float r2 = uv.x;
        const float oneMinusCos = r2 * cone.w;
        const float sinTheta = sqrt(max(oneMinusCos * (2.0f - oneMinusCos), 0.0f));
        const float phi = uv.y * 2.0f * PI;
        float3 tangent, bitangent;
        EnvironmentBrightFrame(cone.xyz, tangent, bitangent);
        return normalize(cone.xyz * (1.0f - oneMinusCos) + (tangent * cos(phi) + bitangent * sin(phi)) * sinTheta);
    }
    // The first cell whose cumulative probability exceeds u.
    const float u = pick / ENVIRONMENT_BRIGHT_TABLE_SHARE;
    uint lo = 0u;
    uint hi = ENVIRONMENT_BRIGHT_GRID * ENVIRONMENT_BRIGHT_GRID - 1u;
    while (lo < hi) {
        const uint mid = (lo + hi) / 2u;
        if (environments[environmentIndex].brightCdf[mid] > u) hi = mid;
        else lo = mid + 1u;
    }
    return EnvironmentBrightCellDirection(cone, lo, uv);
}

#endif // __ENVIRONMENT_BRIGHT_HLSLI__
