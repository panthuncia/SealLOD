#ifndef SLAB_CLOSURE_EVAL_HLSLI
#define SLAB_CLOSURE_EVAL_HLSLI

// One opaque slab's BSDF in float32: the GPU twin of SlabCore's SlabReferenceModel (SlabCore/SlabReference.h), which tests it
// (SlabGpuTests). Local frame, shading normal +z, directions unit length.
//
//   f = f_spec + f_diff
//   f_spec = D G2 F / (4 mu_l mu_v) * (1 + F0 (1 - Ess(mu_v)) / Ess(mu_v))      GGX, height-correlated Smith, Schlick F0/F90,
//                                                                              Turquin's multiple-scattering compensation
//   f_diff = EON(rho, sigma) * (1 - Es(mu_l)) (1 - Es(mu_v)) / (1 - Es_avg)    energy-preserving Oren-Nayar, albedo-scaled
//
// The directional albedos (the GGX single-scattering split and EON's E_FON) are inputs, SlabClosureTerms: the renderer reads
// them from its tables, the test from SlabCore's quadratures, so this file is only the closed-form part and its float32
// error can be measured apart from table resolution.

#define SLAB_PI 3.14159265358979f
#define SLAB_INV_PI 0.318309886183791f

struct SlabClosure
{
    float3 diffuseAlbedo;
    float3 f0;
    float3 f90;
    float alpha;            // GGX alpha = perceptual roughness squared, already clamped
    float diffuseRoughness; // EON sigma in [0, 1]
};

// The GGX single-scattering lobe's directional albedo at one mu, split by Schlick's weights: E = F0 a + F90 b, Ess = a + b.
struct SlabGgxAlbedo
{
    float a;
    float b;
};

struct SlabClosureTerms
{
    SlabGgxAlbedo ggxV;
    SlabGgxAlbedo ggxL;
    float3 specularAverage; // cosine-weighted hemispherical average of the compensated specular albedo
    float fonV;             // E_FON(sigma, mu_v) for rho = 1
    float fonL;
    float fonAverage;
};

// GGX D for a local-frame half vector h. The usual cos^2 (a^2 - 1) + 1 cancels in float32 near the mirror direction of a
// smooth lobe (1.4% at roughness 0.06); sin^2 + cos^2 a^2, with sin^2 from h's tangent components, does not.
float SlabGgxD(float alpha, float3 h)
{
    if (h.z <= 0.0f)
    {
        return 0.0f;
    }
    const float a2 = alpha * alpha;
    const float d = dot(h.xy, h.xy) + h.z * h.z * a2;
    return a2 / (SLAB_PI * d * d);
}

float SlabSmithLambda(float alpha, float cosTheta)
{
    const float c2 = max(cosTheta * cosTheta, 1.0e-12f);
    const float tan2 = max(1.0f - c2, 0.0f) / c2;
    return 0.5f * (-1.0f + sqrt(1.0f + alpha * alpha * tan2));
}

float SlabSmithG2(float alpha, float cosL, float cosV)
{
    if (cosL <= 0.0f || cosV <= 0.0f)
    {
        return 0.0f;
    }
    return 1.0f / (1.0f + SlabSmithLambda(alpha, cosL) + SlabSmithLambda(alpha, cosV));
}

float3 SlabSchlickFresnel(float3 f0, float3 f90, float cosTheta)
{
    const float m = 1.0f - saturate(cosTheta);
    const float m2 = m * m;
    return f0 + (f90 - f0) * (m2 * m2 * m);
}

// Turquin's compensation factor, 1 + F0 (1 - Ess) / Ess.
float3 SlabSpecularCompensation(SlabClosure closure, SlabGgxAlbedo albedo)
{
    const float ess = max(albedo.a + albedo.b, 1.0e-6f);
    return 1.0f + closure.f0 * ((1.0f - ess) / ess);
}

// The compensated specular lobe's directional albedo at the direction whose terms are given.
float3 SlabSpecularAlbedo(SlabClosure closure, SlabGgxAlbedo albedo)
{
    return SlabSpecularCompensation(closure, albedo) * (closure.f0 * albedo.a + closure.f90 * albedo.b);
}

float3 SlabEvaluateSpecular(SlabClosure closure, SlabClosureTerms terms, float3 l, float3 v)
{
    if (l.z <= 0.0f || v.z <= 0.0f)
    {
        return 0.0f.xxx;
    }
    const float3 h = normalize(l + v);
    const float d = SlabGgxD(closure.alpha, h);
    const float g2 = SlabSmithG2(closure.alpha, l.z, v.z);
    const float3 f = SlabSchlickFresnel(closure.f0, closure.f90, dot(l, h));
    return f * SlabSpecularCompensation(closure, terms.ggxV) * (d * g2 / (4.0f * l.z * v.z));
}

// Energy-preserving Oren-Nayar (OpenPBR's EON): Fujii's single scattering plus a multiple-scattering term.
float3 SlabEonDiffuse(SlabClosure closure, SlabClosureTerms terms, float3 l, float3 v)
{
    const float sigma = closure.diffuseRoughness;
    const float3 rho = closure.diffuseAlbedo;
    const float fonA = 1.0f / (1.0f + (0.5f - 2.0f / (3.0f * SLAB_PI)) * sigma);
    const float s = dot(l, v) - l.z * v.z;
    const float sOverT = s > 0.0f ? s / max(max(l.z, v.z), 1.0e-12f) : s;
    const float3 single = rho * (SLAB_INV_PI * fonA * (1.0f + sigma * sOverT));
    const float averageComplement = 1.0f - terms.fonAverage;
    if (averageComplement <= 1.0e-6f)
    {
        return single; // sigma 0: Lambert
    }
    const float3 multipleAlbedo = rho * rho * terms.fonAverage / (1.0f - rho * averageComplement);
    const float shape = (1.0f - terms.fonL) * (1.0f - terms.fonV) / averageComplement;
    return single + multipleAlbedo * (SLAB_INV_PI * shape);
}

float3 SlabEvaluateDiffuse(SlabClosure closure, SlabClosureTerms terms, float3 l, float3 v)
{
    if (l.z <= 0.0f || v.z <= 0.0f)
    {
        return 0.0f.xxx;
    }
    const float3 complementL = 1.0f - SlabSpecularAlbedo(closure, terms.ggxL);
    const float3 complementV = 1.0f - SlabSpecularAlbedo(closure, terms.ggxV);
    const float3 averageComplement = max(1.0f - terms.specularAverage, 1.0e-6f);
    return SlabEonDiffuse(closure, terms, l, v) * complementL * complementV / averageComplement;
}

// The BSDF value, not multiplied by the cosine; zero when either direction is below the horizon.
float3 SlabEvaluate(SlabClosure closure, SlabClosureTerms terms, float3 l, float3 v)
{
    return SlabEvaluateSpecular(closure, terms, l, v) + SlabEvaluateDiffuse(closure, terms, l, v);
}

#endif // SLAB_CLOSURE_EVAL_HLSLI
