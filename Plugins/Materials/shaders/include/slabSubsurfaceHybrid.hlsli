#ifndef SLAB_SUBSURFACE_HYBRID_HLSLI
#define SLAB_SUBSURFACE_HYBRID_HLSLI

#include "MaterialsShaders/include/slabExtensionSubsurface.hlsli"

// The hybrid subsurface estimator's shared library (OP10.7; Materials_Overhaul_Plan.md §11.7, after Zhang and d'Eon 2025, "Real-Time
// Subsurface Scattering via Hybrid ReSTIR-Path-Tracing and Diffusion"): orders 0 and 1 of the medium are traced, orders 2 and up
// come from a multiple-scattering-only diffusion profile sampled by radius and projected onto the geometry by a probe ray. Every
// technique that runs the estimator (the path tracer; the deferred and stochastic subsurface pass when it lands) includes this file,
// so they agree on the profile, its energy and its sampling.
//
// The profile is Burley's normalized diffusion, R(r) = E (e^{-r/d} + e^{-r/(3d)}) / (8 pi d r), with its own shape factor and energy,
// both fitted to the walk's exits of order >= 2 under diffuse incidence (SlabCore SlabSubsurface.cpp BurleyShapeMultiple and
// SubsurfaceMultipleScatteringShare, SlabSubsurfaceTests MultipleProfile): d = mfp / s_ms(A), E = A share(A). Burley's full profile
// added to traced single scattering would count single scattering twice (the talk, slide 71). A is the medium's multiple-scattering
// albedo (SlabSubsurfaceMultipleScatteringAlbedo of its single-scattering albedo), mfp = 1 / (sigma_t - g sigma_s), the reduced
// extinction (the fit is at g 0).

// s_ms(A, g): d = mfp_r / s_ms, mfp_r the reduced mean free path (SlabCore BurleyShapeMultiple).
float3 SlabSubsurfaceMultipleShape(float3 A, float g)
{
    const float3 a = saturate(A);
    return (((-0.6168f * a + 1.4518f) * a - 2.3512f) * a + 2.0159f) * (1.0f + 0.4f * clamp(g, -1.0f, 1.0f) * a);
}

// The share of the diffuse reflectance A that scattered twice or more (SlabCore SubsurfaceMultipleScatteringShare): at g 0 a fit in
// sqrt(A); forward scattering returns less after one event, the single-scattering share falling as (1 - g)^k(A).
float3 SlabSubsurfaceMultipleShare(float3 A, float g)
{
    const float3 a = saturate(A);
    const float3 x = sqrt(a);
    const float3 share0 = saturate((((1.1714f * x - 3.2239f) * x + 2.5354f) * x + 0.3622f) * x - 0.0484f);
    const float3 k = 1.0762f - 0.8342f * exp(-a / 0.1906f);
    return saturate(1.0f - (1.0f - share0) * pow(1.0f - clamp(g, -0.999f, 0.999f), k));
}

// The multiple-scattering profile's parameters per channel: d (its length) and E (its energy, the integral of R over the plane).
struct SlabSubsurfaceProfile
{
    float3 d;
    float3 energy;
};

SlabSubsurfaceProfile SlabSubsurfaceMultipleProfile(float3 sigmaS, float3 sigmaT, float g)
{
    const float3 A = SlabSubsurfaceMultipleScatteringAlbedo(sigmaS / max(sigmaT, 1.0e-20f), g);
    // The fit is isotropic (g 0); by the similarity relation an anisotropic medium diffuses as one of reduced extinction
    // sigma_t - g sigma_s.
    const float3 reduced = max(sigmaT - g * sigmaS, 1.0e-20f);
    SlabSubsurfaceProfile p;
    p.d = 1.0f / max(reduced * SlabSubsurfaceMultipleShape(A, g), 1.0e-20f);
    p.energy = A * SlabSubsurfaceMultipleShare(A, g);
    return p;
}

// Burley's normalized diffusion per unit area at radius r (integrates to 1 over the plane): the density of one channel's sample.
float3 SlabSubsurfaceBurleyArea(float r, float3 d)
{
    const float rr = max(r, 1.0e-7f);
    return (exp(-rr / d) + exp(-rr / (3.0f * d))) / (8.0f * 3.14159265359f * d * rr);
}

// A radius from one channel's normalized diffusion: its radial density (e^{-r/d} + e^{-r/(3d)}) / (4d) is the mixture of an
// exponential of mean d (weight 1/4) and one of mean 3d (weight 3/4). u in [0, 1)^2.
float SlabSubsurfaceSampleRadius(float d, float2 u)
{
    const float mean = u.x < 0.25f ? d : 3.0f * d;
    return -log(max(1.0f - u.y, 1.0e-30f)) * mean;
}

// The probability of the multiple-scattering branch at an entry with path throughput t: its share of the expected energy, kept
// within [0.1, 0.9] so neither branch starves.
float SlabSubsurfaceMultipleBranchProbability(float3 throughput, SlabSubsurfaceProfile p, float3 A)
{
    const float3 t = max(throughput, 0.0f.xxx);
    const float all = dot(t, A);
    return all > 0.0f ? clamp(dot(t, p.energy) / all, 0.1f, 0.9f) : 0.5f;
}

// The probe's axes (King, Kulla, Conty and Fajardo 2013, "BSSRDF Importance Sampling"): the entry's normal n with this probability,
// its tangents t and b with half the rest each. A sample from the plane across one axis, projected along it onto the geometry, can
// come from any of the three: its density at the exit x sums them.
#define SLAB_SUBSURFACE_PROBE_AXIS_N 1.0f

// The density per unit area at the exit x (offset x - p from the entry p, geometric normal nx) of the probe's sample: per axis a, its
// probability, the projection's |a . nx| and the channels' mixture (probabilities q) at the radius across a.
float SlabSubsurfaceProbeDensity(float3 offset, float3 nx, float3 n, float3 t, float3 b, SlabSubsurfaceProfile p, float3 q)
{
    const float3 axes[3] = { n, t, b };
    const float probability[3] = { SLAB_SUBSURFACE_PROBE_AXIS_N, 0.5f * (1.0f - SLAB_SUBSURFACE_PROBE_AXIS_N), 0.5f * (1.0f - SLAB_SUBSURFACE_PROBE_AXIS_N) };
    const float length2 = dot(offset, offset);
    float density = 0.0f;
    [unroll]
    for (uint i = 0u; i < 3u; ++i) {
        const float along = dot(offset, axes[i]);
        const float r = sqrt(max(length2 - along * along, 0.0f));
        density += probability[i] * abs(dot(axes[i], nx)) * dot(q, SlabSubsurfaceBurleyArea(r, p.d));
    }
    return density;
}

// A probe sample's weight, per channel, before the branch's probability: the profile at |x - p| over the density.
float3 SlabSubsurfaceProbeWeight(float3 offset, float3 nx, float3 n, float3 t, float3 b, SlabSubsurfaceProfile p, float3 q)
{
    return p.energy * SlabSubsurfaceBurleyArea(length(offset), p.d) / max(SlabSubsurfaceProbeDensity(offset, nx, n, t, b, p, q), 1.0e-30f);
}

// ---- The traced orders' sampling (the path tracer's walk keeps its own copies in pathTrace.lib.hlsl) ----------------------------

// An orthonormal basis around n (Duff et al. 2017).
void SlabSubsurfaceBasis(float3 n, out float3 t, out float3 b)
{
    const float sign = n.z >= 0.0f ? 1.0f : -1.0f;
    const float a = -1.0f / (sign + n.z);
    const float c = n.x * n.y * a;
    t = float3(1.0f + sign * n.x * n.x * a, sign * c, -sign * n.x);
    b = float3(c, sign + n.y * n.y * a, -n.y);
}

// A Henyey-Greenstein direction around w (the direction of travel), u in [0, 1)^2.
float3 SlabSubsurfaceSampleHg(float3 w, float g, float2 u)
{
    float cosTheta;
    if (abs(g) < 1.0e-3f) {
        cosTheta = 1.0f - 2.0f * u.x;
    }
    else {
        const float q = (1.0f - g * g) / (1.0f - g + 2.0f * g * u.x);
        cosTheta = clamp((1.0f + g * g - q * q) / (2.0f * g), -1.0f, 1.0f);
    }
    const float sinTheta = sqrt(max(1.0f - cosTheta * cosTheta, 0.0f));
    const float phi = 6.28318530718f * u.y;
    float3 t, b;
    SlabSubsurfaceBasis(w, t, b);
    return normalize(t * (sinTheta * cos(phi)) + b * (sinTheta * sin(phi)) + w * cosTheta);
}

// The channel probabilities of one-sample spectral MIS: proportional to the positive weights, uniform without any.
float3 SlabSubsurfaceChannelProbabilities(float3 weights)
{
    const float3 positive = max(weights, 0.0f.xxx);
    const float sum = positive.x + positive.y + positive.z;
    return sum > 0.0f ? positive / sum : (1.0f / 3.0f).xxx;
}

// A free flight in the channel picked by p (u.x), of extinction sigmaT (u.y).
float SlabSubsurfaceFlight(float3 sigmaT, float3 p, float2 u)
{
    const float sigma = u.x < p.x ? sigmaT.x : (u.x < p.x + p.y ? sigmaT.y : sigmaT.z);
    return -log(max(1.0f - u.y, 1.0e-30f)) / max(sigma, 1.0e-20f);
}

#endif // SLAB_SUBSURFACE_HYBRID_HLSLI
