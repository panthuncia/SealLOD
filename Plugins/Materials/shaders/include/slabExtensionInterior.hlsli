#ifndef SLAB_EXTENSION_INTERIOR_HLSLI
#define SLAB_EXTENSION_INTERIOR_HLSLI

// INTERIOR (SLAB_EXTENSION_KIND_INTERIOR, id 29): the materials module's built-in Interior extension (OP10.4), registered for every
// host (materials::RegisterBuiltInExtensionKinds) and included by the registered kinds' dispatch. The medium beneath its closure,
// which the closure's transmission lobe enters: absorption and scattering per channel (1/m), a Henyey-Greenstein anisotropy g and
// thin-walled. Lighting never reads it (slabSurface.hlsli and surfaceLighting.hlsli skip the interface); the path tracer and the
// interior passes do. CPU twin: SlabCore SlabExtensionsGltf.cpp (InteriorExtensionModel).
//
// Stored words: 0 bit 0 thin-walled, bits 1-16 g (round(32767 g) + 32767); 1 sigma_a red and green, 2 sigma_a blue and sigma_s
// red, 3 sigma_s green and blue, 16 bits each, low first (SlabInteriorEncodeCoefficient). Payload p0 = (sigma_a, g),
// p1 = (sigma_s, thin-walled).

#define SLAB_INTERIOR_MAX_COEFFICIENT 1.0e12f

// A non-negative coefficient in 16 bits: its float's bits 15-30, rounded; exact in integer arithmetic, so the CPU writes the same.
uint SlabInteriorEncodeCoefficient(float x)
{
    const float c = min(max(x, 0.0f), SLAB_INTERIOR_MAX_COEFFICIENT);
    return ((asuint(c) + 0x4000u) >> 15) & 0xffffu;
}

float SlabInteriorDecodeCoefficient(uint code)
{
    return asfloat((code & 0xffffu) << 15);
}

struct SlabExtensionInterior : ISlabInteriorExtension
{
    SlabSurfaceInterior Interior(SlabSurfaceExtension e)
    {
        SlabSurfaceInterior m = SlabSurfaceInteriorNone();
        m.sigmaA = e.p0.rgb;
        m.g = e.p0.w;
        m.sigmaS = e.p1.rgb;
        m.thinWalled = e.p1.w > 0.5f;
        m.hasVolume = !m.thinWalled; // OP10.9: what makes a closure's specular transmission thick
        return m;
    }

    SlabSurfaceExtension PayloadOf(uint4 words0, uint4 words1)
    {
        SlabSurfaceExtension e = (SlabSurfaceExtension)0;
        const float g = (float((words0.x >> 1) & 0xffffu) - 32767.0f) / 32767.0f;
        e.p0 = float4(SlabInteriorDecodeCoefficient(words0.y), SlabInteriorDecodeCoefficient(words0.y >> 16), SlabInteriorDecodeCoefficient(words0.z), g);
        e.p1 = float4(SlabInteriorDecodeCoefficient(words0.z >> 16), SlabInteriorDecodeCoefficient(words0.w), SlabInteriorDecodeCoefficient(words0.w >> 16),
            float(words0.x & 1u));
        return e;
    }

    // Encode: sigma_a (3), sigma_s (3), g (clamped to [-1, 1]), thin-walled (set above 0.5); missing ones are 0.
    void Encode(float4 parameters0, float4 parameters1, uint count, out uint4 words0, out uint4 words1)
    {
        const float sa0 = count > 0u ? parameters0.x : 0.0f;
        const float sa1 = count > 1u ? parameters0.y : 0.0f;
        const float sa2 = count > 2u ? parameters0.z : 0.0f;
        const float ss0 = count > 3u ? parameters0.w : 0.0f;
        const float ss1 = count > 4u ? parameters1.x : 0.0f;
        const float ss2 = count > 5u ? parameters1.y : 0.0f;
        const float g = min(max(count > 6u ? parameters1.z : 0.0f, -1.0f), 1.0f);
        const uint gCode = uint(int(floor(g * 32767.0f + 0.5f)) + 32767) & 0xffffu;
        const uint thin = (count > 7u ? parameters1.w : 0.0f) > 0.5f ? 1u : 0u;
        words0 = uint4(thin | (gCode << 1), SlabInteriorEncodeCoefficient(sa0) | (SlabInteriorEncodeCoefficient(sa1) << 16),
            SlabInteriorEncodeCoefficient(sa2) | (SlabInteriorEncodeCoefficient(ss0) << 16),
            SlabInteriorEncodeCoefficient(ss1) | (SlabInteriorEncodeCoefficient(ss2) << 16));
        words1 = uint4(0u, 0u, 0u, 0u);
    }
};

#endif // SLAB_EXTENSION_INTERIOR_HLSLI
