#ifndef SLAB_EXTENSION_THIN_FILM_HLSLI
#define SLAB_EXTENSION_THIN_FILM_HLSLI

// THIN_FILM (SLAB_EXTENSION_KIND_THIN_FILM, id 26): the materials module's Fresnel extension for KHR_materials_iridescence
// (OP9.5b), registered by a host that wants it (materials::RegisterGltfExtensionKinds) and included by the registered kinds'
// dispatch. A thin film over the closure's interface (Belcour and Barla 2017, as the glTF sample renderer evaluates it):
// F = mix(Schlick(f0, f90), I(f0, cos), factor), applied as F over the closure's Schlick F. CPU twin: SlabCore
// SlabExtensionsGltf.cpp.
//
// Stored words: 1 asuint(factor), 2 asuint(thickness, nm), 3 asuint(the film's IOR); word 0 zero. Payload p0 = (factor,
// thickness, ior, 0).

#define SLAB_THIN_FILM_MAX_THICKNESS 2000.0f
#define SLAB_THIN_FILM_MIN_IOR 1.0f
#define SLAB_THIN_FILM_MAX_IOR 3.0f

float SlabThinFilmSchlick(float f0, float cosTheta)
{
    const float m = 1.0f - saturate(cosTheta);
    const float m2 = m * m;
    return f0 + (1.0f - f0) * (m2 * m2 * m);
}

float3 SlabThinFilmSchlick3(float3 f0, float cosTheta)
{
    const float m = 1.0f - saturate(cosTheta);
    const float m2 = m * m;
    return f0 + (1.0f - f0) * (m2 * m2 * m);
}

// The sample renderer's evalSensitivity at optical path difference opd (nm) and phase shift, its constants folded:
// amplitude val sqrt(2 pi var) / 1.0685e-7, frequency pos 2 pi 1e-9 and decay var (2 pi 1e-9)^2.
float3 SlabThinFilmSensitivity(float opd, float3 shift)
{
    const float3 amplitude = float3(0.846590002f, 1.00022189f, 1.00112249f);
    const float3 frequency = float3(0.0105620345f, 0.0112802026f, 0.0138757864f);
    const float3 decay = float3(1.70854696e-07f, 3.67330884e-07f, 2.61035245e-07f);
    float3 xyz = amplitude * cos(frequency * opd + shift) * exp(-opd * opd * decay);
    xyz.x += 0.153868307f * cos(0.0140737068f * opd + shift.x) * exp(-opd * opd * 1.78766171e-07f);
    return float3(3.2404542f * xyz.x - 1.5371385f * xyz.y - 0.4985314f * xyz.z, -0.9692660f * xyz.x + 1.8760108f * xyz.y + 0.0415560f * xyz.z,
        0.0556434f * xyz.x - 0.2040259f * xyz.y + 1.0572252f * xyz.z);
}

// I(cosTheta): the film of `ior` and `thickness` (nm) in air over a base of normal-incidence Fresnel baseF0 (SlabCore
// ThinFilmFresnel).
float3 SlabThinFilmFresnel(float ior, float thickness, float3 baseF0, float cosTheta1)
{
    const float t = saturate(thickness / 0.03f);
    const float filmIor = 1.0f + (ior - 1.0f) * (t * t * (3.0f - 2.0f * t));
    const float c1 = saturate(cosTheta1);
    const float sinTheta2Sq = (1.0f / filmIor) * (1.0f / filmIor) * (1.0f - c1 * c1);
    const float cosTheta2Sq = 1.0f - sinTheta2Sq;
    if (cosTheta2Sq < 0.0f)
    {
        return 1.0f.xxx;
    }
    const float cosTheta2 = sqrt(cosTheta2Sq);
    const float r0 = (filmIor - 1.0f) / (filmIor + 1.0f);
    const float r12 = SlabThinFilmSchlick(r0 * r0, c1);
    const float t121 = 1.0f - r12;
    const float phi21 = filmIor < 1.0f ? 0.0f : SLAB_PI;
    const float3 sqrtF0 = sqrt(clamp(baseF0, 0.0f, 0.9999f));
    const float3 baseIor = (1.0f + sqrtF0) / (1.0f - sqrtF0);
    const float3 r1 = (baseIor - filmIor) / (baseIor + filmIor);
    const float3 r23 = SlabThinFilmSchlick3(r1 * r1, cosTheta2);
    const float3 phi23 = float3(baseIor.x < filmIor ? SLAB_PI : 0.0f, baseIor.y < filmIor ? SLAB_PI : 0.0f, baseIor.z < filmIor ? SLAB_PI : 0.0f);
    const float opd = 2.0f * filmIor * thickness * cosTheta2;
    const float3 phi = phi21 + phi23;
    const float3 r123 = clamp(r12 * r23, 1.0e-5f, 0.9999f);
    const float3 r123Sqrt = sqrt(r123);
    const float3 rs = t121 * t121 * r23 / (1.0f - r123);
    float3 i = r12 + rs;
    float3 cm = rs - t121;
    [unroll]
    for (uint m = 1u; m <= 2u; ++m)
    {
        cm *= r123Sqrt;
        i += cm * (2.0f * SlabThinFilmSensitivity(float(m) * opd, float(m) * phi));
    }
    return max(i, 0.0f.xxx);
}

// F = mix(S, I, factor weight) over S, S the closure's Schlick F.
float3 SlabThinFilmFactor(SlabSurfaceExtension e, float3 f0, float3 f90, float cosTheta, float weight)
{
    const float factor = saturate(e.p0.x) * weight;
    if (factor <= 0.0f)
    {
        return 1.0f.xxx;
    }
    const float3 s = SlabSchlickFresnel(saturate(f0), saturate(f90), cosTheta);
    const float3 i = SlabThinFilmFresnel(e.p0.z, e.p0.y, f0, cosTheta);
    return 1.0f + factor * (i / max(s, 1.0e-6f) - 1.0f);
}

struct SlabExtensionThinFilm : ISlabFresnelExtension
{
    float3 FresnelFactor(SlabSurfaceExtension e, float3 f0, float3 f90, float cosTheta)
    {
        return SlabThinFilmFactor(e, f0, f90, cosTheta, 1.0f);
    }

    // The factor filtered over the reflected lobe's spread of l . h (OP10.1; SlabCore ExtensionKindModel::ImageFactor's default):
    // at the mirror direction (l . h = muV) and at half vectors tilted by atan(alpha) in and across the plane of incidence, weights
    // 1/3, 1/6, 1/6 and 1/3.
    float3 ImageFactor(SlabSurfaceExtension e, float3 f0, float3 f90, float muV, float roughness)
    {
        const float thetaV = acos(saturate(muV));
        const float thetaS = atan(SlabRoughnessToAlpha(roughness));
        float3 f = SlabThinFilmFactor(e, f0, f90, saturate(muV), 1.0f) * (1.0f / 3.0f);
        f += SlabThinFilmFactor(e, f0, f90, saturate(cos(thetaV - thetaS)), 1.0f) * (1.0f / 6.0f);
        f += SlabThinFilmFactor(e, f0, f90, saturate(cos(thetaV + thetaS)), 1.0f) * (1.0f / 6.0f);
        f += SlabThinFilmFactor(e, f0, f90, saturate(muV * cos(thetaS)), 1.0f) * (1.0f / 3.0f);
        return f;
    }

    // The film at `strength` baked into F0: the cosine-weighted average of mix(S, I, strength factor) (eight Gauss-Legendre
    // points), matched by Schlick's average F0 + (F90 - F0) / 21.
    SlabSurfaceClosure Bake(SlabSurfaceExtension e, float strength, SlabSurfaceClosure c)
    {
        const float nodes[8] = { -0.9602898564975363f, -0.7966664774136267f, -0.5255324099163290f, -0.1834346424956498f, 0.1834346424956498f,
            0.5255324099163290f, 0.7966664774136267f, 0.9602898564975363f };
        const float weights[8] = { 0.1012285362903763f, 0.2223810344533745f, 0.3137066458778873f, 0.3626837833783620f, 0.3626837833783620f,
            0.3137066458778873f, 0.2223810344533745f, 0.1012285362903763f };
        const float3 f0 = saturate(c.p1.rgb);
        const float3 f90 = saturate(c.p2.rgb);
        float3 average = 0.0f.xxx;
        [unroll]
        for (uint k = 0u; k < 8u; ++k)
        {
            const float mu = 0.5f * (nodes[k] + 1.0f);
            average += SlabSchlickFresnel(f0, f90, mu) * SlabThinFilmFactor(e, f0, f90, mu, saturate(strength)) * (weights[k] * mu);
        }
        c.p1.rgb = saturate((average * 21.0f - f90) * (1.0f / 20.0f));
        return c;
    }

    SlabSurfaceExtension PayloadOf(uint4 words0, uint4 words1)
    {
        SlabSurfaceExtension e = (SlabSurfaceExtension)0;
        e.p0 = float4(asfloat(words0.y), asfloat(words0.z), asfloat(words0.w), 0.0f);
        return e;
    }

    // Encode: the factor (1 when absent) clamped to [0, 1], the thickness (400 nm) to [0, 2000], the film's IOR (1.3) to [1, 3].
    void Encode(float4 parameters0, float4 parameters1, uint count, out uint4 words0, out uint4 words1)
    {
        const float factor = min(max(count > 0u ? parameters0.x : 1.0f, 0.0f), 1.0f);
        const float thickness = min(max(count > 1u ? parameters0.y : 400.0f, 0.0f), SLAB_THIN_FILM_MAX_THICKNESS);
        const float ior = min(max(count > 2u ? parameters0.z : 1.3f, SLAB_THIN_FILM_MIN_IOR), SLAB_THIN_FILM_MAX_IOR);
        words0 = uint4(0u, asuint(factor), asuint(thickness), asuint(ior));
        words1 = uint4(0u, 0u, 0u, 0u);
    }
};

#endif // SLAB_EXTENSION_THIN_FILM_HLSLI
