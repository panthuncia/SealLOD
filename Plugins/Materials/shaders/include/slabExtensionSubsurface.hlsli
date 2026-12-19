#ifndef SLAB_EXTENSION_SUBSURFACE_HLSLI
#define SLAB_EXTENSION_SUBSURFACE_HLSLI

// SUBSURFACE (SLAB_EXTENSION_KIND_SUBSURFACE, id 31): the materials module's built-in volumetric subsurface (OP10.6), an Interior
// extension registered for every host with INTERIOR. Weight w of its Slab closure's diffuse is subsurface scattering in a homogeneous
// medium: OpenPBR's subsurface_color (the multiple-scattering albedo A), mean free path (subsurface_radius x _radius_scale, metres)
// and scatter anisotropy g, converted once, here at encode (and in the CPU twin), to sigma_a, sigma_s and g: van de Hulst's
// semi-infinite albedo inverted, then the similarity relation (OpenPBR §3.1.2; SlabCore SlabSubsurface.h). Every technique reads
// the converted values.
//
// The local fallback (diffuse with albedo A) is not here: the lowering mixes the closure's diffuse albedo, mix(base, A, w), so every
// consumer that lights the closure shades it with no code of its own. Lighting skips the extension (an Interior); the path tracer's
// random walk (pathTrace.lib.hlsl) takes w A back out of the diffuse and sends w into the medium. CPU twin: SlabCore
// SlabExtensionsGltf.cpp (SubsurfaceExtensionModel).
//
// Stored words: INTERIOR's (slabExtensionInterior.hlsli: word 0 bits 1-16 g, words 1-3 sigma_a and sigma_s, thin-walled clear),
// with w as a unorm9 in word 0's bits 17-25 (bits 26-31 hold the slot's strength in storage). Payload p0 = (sigma_a, g), p1 = (sigma_s, w).

#include "MaterialsShaders/include/slabExtensionInterior.hlsli"

#define SLAB_SUBSURFACE_MIN_MEAN_FREE_PATH 1.0e-5f
#define SLAB_SUBSURFACE_MAX_ANISOTROPY 0.999f

// OpenPBR's single-scattering albedo of multiple-scattering albedo A (one channel; SlabCore SubsurfaceSingleScatteringAlbedo): s,
// the stable root of van de Hulst's 0.139 s^2 - (1.139 + 1.17 A) s + (1 - A) = 0, the reduced albedo 1 - s^2, and the similarity
// relation alpha = alpha* / (1 - g (1 - alpha*)).
float3 SlabSubsurfaceSingleScatteringAlbedo(float3 A, float g)
{
    const float3 a = clamp(A, 1.0e-3f, 1.0f);
    const float3 b = 1.139f + 1.17f * a;
    const float3 c = 1.0f - a;
    const float3 s = 2.0f * c / (b + sqrt(max(b * b - 0.556f * c, 0.0f)));
    const float3 s2 = s * s;
    return saturate((1.0f - s2) / (1.0f - g * s2));
}

// Its inverse (SlabCore SubsurfaceMultipleScatteringAlbedo): A of single-scattering albedo alpha, van de Hulst's formula over the
// reduced albedo.
float3 SlabSubsurfaceMultipleScatteringAlbedo(float3 alpha, float g)
{
    const float3 reduced = alpha * (1.0f - g) / max(1.0f - alpha * g, 1.0e-6f);
    const float3 s = sqrt(saturate(1.0f - reduced));
    return (1.0f - s) * (1.0f - 0.139f * s) / (1.0f + 1.17f * s);
}

struct SlabExtensionSubsurface : ISlabInteriorExtension
{
    SlabSurfaceInterior Interior(SlabSurfaceExtension e)
    {
        SlabSurfaceInterior m = SlabSurfaceInteriorNone();
        m.sigmaA = e.p0.rgb;
        m.g = e.p0.w;
        m.sigmaS = e.p1.rgb;
        m.subsurface = saturate(e.p1.w);
        return m;
    }

    SlabSurfaceExtension PayloadOf(uint4 words0, uint4 words1)
    {
        SlabExtensionInterior interior;
        SlabSurfaceExtension e = interior.PayloadOf(words0, words1);
        e.p1.w = float((words0.x >> 17) & 0x1ffu) * (1.0f / 511.0f);
        return e;
    }

    // Encode: weight (0), colour A (0.8), mean free path (1, 0.5, 0.25; floored), g (0, clamped); OpenPBR's conversion.
    void Encode(float4 parameters0, float4 parameters1, uint count, out uint4 words0, out uint4 words1)
    {
        const float w = saturate(count > 0u ? parameters0.x : 0.0f);
        const float3 A = float3(count > 1u ? parameters0.y : 0.8f, count > 2u ? parameters0.z : 0.8f, count > 3u ? parameters0.w : 0.8f);
        const float3 mfp = float3(count > 4u ? parameters1.x : 1.0f, count > 5u ? parameters1.y : 0.5f, count > 6u ? parameters1.z : 0.25f);
        const float g = clamp(count > 7u ? parameters1.w : 0.0f, -SLAB_SUBSURFACE_MAX_ANISOTROPY, SLAB_SUBSURFACE_MAX_ANISOTROPY);
        const float3 albedo = SlabSubsurfaceSingleScatteringAlbedo(A, g);
        const float3 sigmaT = 1.0f / max(mfp, SLAB_SUBSURFACE_MIN_MEAN_FREE_PATH);
        const float3 sigmaS = albedo * sigmaT;
        const float3 sigmaA = sigmaT - sigmaS;
        const uint gCode = uint(int(floor(g * 32767.0f + 0.5f)) + 32767) & 0xffffu;
        const uint wCode = uint(floor(w * 511.0f + 0.5f)) & 0x1ffu;
        words0 = uint4((gCode << 1) | (wCode << 17), SlabInteriorEncodeCoefficient(sigmaA.x) | (SlabInteriorEncodeCoefficient(sigmaA.y) << 16),
            SlabInteriorEncodeCoefficient(sigmaA.z) | (SlabInteriorEncodeCoefficient(sigmaS.x) << 16),
            SlabInteriorEncodeCoefficient(sigmaS.y) | (SlabInteriorEncodeCoefficient(sigmaS.z) << 16));
        words1 = uint4(0u, 0u, 0u, 0u);
    }
};

#endif // SLAB_EXTENSION_SUBSURFACE_HLSLI
