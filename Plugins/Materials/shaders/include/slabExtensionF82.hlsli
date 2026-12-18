#ifndef SLAB_EXTENSION_F82_HLSLI
#define SLAB_EXTENSION_F82_HLSLI

// F82 (SLAB_EXTENSION_KIND_F82, id 28): the materials module's built-in Fresnel extension for a metal's edge tint (OP10.2),
// registered for every host (materials::RegisterBuiltInExtensionKinds) and included by the registered kinds' dispatch. OpenPBR
// 1.1's F82-tint model (Kutz et al. 2021) with Hoffman 2023's F90 and exponent, as MaterialX's mx_fresnel_hoffman_schlick:
// F = mix(f0, f90, (1 - mu)^p) - a mu (1 - mu)^6, a = mix(f0, f90, (6/7)^p) (1 - tint) / ((1/7) (6/7)^6), applied as F over the
// closure's Schlick F. CPU twin: SlabCore SlabExtensionsGltf.cpp (F82ExtensionModel).
//
// Stored words: 1 the tint (three 10-bit unorms, red low), 2 asuint(exponent); words 0 and 3 zero. Payload p0 = (tint, exponent).

#define SLAB_F82_MIN_EXPONENT 1.0f
#define SLAB_F82_MAX_EXPONENT 20.0f
// 1 / (mu (1 - mu)^6) at mu = 1/7.
#define SLAB_F82_COSINE_FACTOR (1.0f / ((1.0f / 7.0f) * 0.3965694566039659f))

uint SlabF82EncodeTint(float3 tint)
{
    const uint3 u = uint3(floor(saturate(tint) * 1023.0f + 0.5f));
    return u.x | (u.y << 10) | (u.z << 20);
}

float3 SlabF82DecodeTint(uint word)
{
    return float3(float(word & 1023u), float((word >> 10) & 1023u), float((word >> 20) & 1023u)) * (1.0f / 1023.0f);
}

// The F82 term's weight a.
float3 SlabF82Weight(float3 f0, float3 f90, float3 tint, float exponent)
{
    return lerp(f0, f90, pow(6.0f / 7.0f, exponent)) * (1.0f - tint) * SLAB_F82_COSINE_FACTOR;
}

float3 SlabF82Fresnel(float3 f0, float3 f90, float3 tint, float exponent, float mu)
{
    const float x = saturate(mu);
    const float m = 1.0f - x;
    const float m3 = m * m * m;
    return lerp(f0, f90, pow(m, exponent)) - SlabF82Weight(f0, f90, tint, exponent) * (x * m3 * m3);
}

// F over the closure's Schlick F at cosTheta.
float3 SlabF82Factor(SlabSurfaceExtension e, float3 f0, float3 f90, float cosTheta)
{
    const float3 a = saturate(f0);
    const float3 b = saturate(f90);
    return max(SlabF82Fresnel(a, b, e.p0.rgb, e.p0.w, cosTheta), 0.0f.xxx) / max(SlabSchlickFresnel(a, b, cosTheta), 1.0e-6f);
}

struct SlabExtensionF82 : ISlabFresnelExtension
{
    float3 FresnelFactor(SlabSurfaceExtension e, float3 f0, float3 f90, float cosTheta)
    {
        return SlabF82Factor(e, f0, f90, cosTheta);
    }

    // The split sum's F82 albedo over Schlick's (OpenPBR eq. 67's directional form): F0 A + F90 B - a c from the GGX table's
    // (a, b, c) at (roughness, muV), the exponent's change to the Schlick part taken at the mirror direction.
    float3 ImageFactor(SlabSurfaceExtension e, float3 f0, float3 f90, float muV, float roughness)
    {
        const float3 a0 = saturate(f0);
        const float3 b0 = saturate(f90);
        const SlabGgxAlbedo g = SlabLookupGgx(roughness, muV);
        const float c = SlabLookupGgxF82(roughness, muV);
        const float m = 1.0f - saturate(muV);
        const float m2 = m * m;
        const float3 schlick = a0 * g.a + b0 * g.b;
        const float3 atMirror = lerp(a0, b0, m2 * m2 * m);
        const float3 general = lerp(a0, b0, pow(m, e.p0.w));
        const float3 scaled = schlick * (general / max(atMirror, 1.0e-6f));
        return max(scaled - SlabF82Weight(a0, b0, e.p0.rgb, e.p0.w) * c, 0.0f.xxx) / max(schlick, 1.0e-6f);
    }

    // The cosine-weighted average of F at `strength` (eight Gauss-Legendre points), matched by Schlick's average
    // F0 + (F90 - F0) / 21.
    SlabSurfaceClosure Bake(SlabSurfaceExtension e, float strength, SlabSurfaceClosure c)
    {
        const float nodes[8] = { -0.9602898564975363f, -0.7966664774136267f, -0.5255324099163290f, -0.1834346424956498f, 0.1834346424956498f,
            0.5255324099163290f, 0.7966664774136267f, 0.9602898564975363f };
        const float weights[8] = { 0.1012285362903763f, 0.2223810344533745f, 0.3137066458778873f, 0.3626837833783620f, 0.3626837833783620f,
            0.3137066458778873f, 0.2223810344533745f, 0.1012285362903763f };
        const float3 f0 = saturate(c.p1.rgb);
        const float3 f90 = saturate(c.p2.rgb);
        const float s = saturate(strength);
        float3 average = 0.0f.xxx;
        [unroll]
        for (uint k = 0u; k < 8u; ++k)
        {
            const float mu = 0.5f * (nodes[k] + 1.0f);
            average += SlabSchlickFresnel(f0, f90, mu) * (1.0f + s * (SlabF82Factor(e, f0, f90, mu) - 1.0f)) * (weights[k] * mu);
        }
        c.p1.rgb = saturate((average * 21.0f - f90) * (1.0f / 20.0f));
        return c;
    }

    SlabSurfaceExtension PayloadOf(uint4 words0, uint4 words1)
    {
        SlabSurfaceExtension e = (SlabSurfaceExtension)0;
        e.p0 = float4(SlabF82DecodeTint(words0.y), asfloat(words0.z));
        return e;
    }

    // Encode: the tint (white when absent) clamped to [0, 1] in ten bits a channel, the exponent (5) clamped to [1, 20].
    void Encode(float4 parameters0, float4 parameters1, uint count, out uint4 words0, out uint4 words1)
    {
        const float3 tint = float3(count > 0u ? parameters0.x : 1.0f, count > 1u ? parameters0.y : 1.0f, count > 2u ? parameters0.z : 1.0f);
        const float exponent = min(max(count > 3u ? parameters0.w : 5.0f, SLAB_F82_MIN_EXPONENT), SLAB_F82_MAX_EXPONENT);
        words0 = uint4(0u, SlabF82EncodeTint(tint), asuint(exponent), 0u);
        words1 = uint4(0u, 0u, 0u, 0u);
    }
};

#endif // SLAB_EXTENSION_F82_HLSLI
