#ifndef SLAB_CLOSURE_EVAL_HLSLI
#define SLAB_CLOSURE_EVAL_HLSLI

// One opaque slab's BSDF in float32: the GPU twin of SlabCore's SlabReferenceModel (SlabCore/SlabReference.h), which tests it
// (SlabGpuTests). Local frame, shading normal +z, directions unit length.
//
//   f = f_spec + f_diff
//   f_spec = D G2 F / (4 mu_l mu_v)                                            GGX, height-correlated Smith, Schlick F0/F90
//          + F_ms (1 - Ess(mu_l)) (1 - Ess(mu_v)) / (pi (1 - Ess_avg))         Kulla and Conty's reciprocal multiple-scattering
//                                                                              compensation, F_ms = F_avg^2 Ess_avg /
//                                                                              (1 - F_avg (1 - Ess_avg)), F_avg = F0 + (F90 - F0) / 21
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

// The GGX single-scattering lobe's directional albedo at one mu, split by Schlick's weights: E = F0 a + F90 b, Ess = a + b; and
// 1 - Ess, which the compensation reads, kept apart: in float, 1 - (a + b) loses its digits where a smooth lobe loses little
// energy (slabTables.hlsli interpolates it from each node's exact (1 - a) - b). The same split's cosine-weighted averages
// (A, B) are one too, with Ess_avg = A + B.
struct SlabGgxAlbedo
{
    float a;
    float b;
    float complement; // 1 - Ess
};

struct SlabClosureTerms
{
    SlabGgxAlbedo ggxV;
    SlabGgxAlbedo ggxL;
    SlabGgxAlbedo ggxAverage; // the split's cosine-weighted averages at the closure's roughness
    float3 specularAverage;   // cosine-weighted hemispherical average of the compensated specular albedo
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

// Kulla and Conty's F_ms = F_avg^2 Ess_avg / (1 - F_avg (1 - Ess_avg)): the energy that leaves after the second and later
// bounces, each reflecting Schlick's cosine-weighted average F_avg = F0 + (F90 - F0) / 21 (SlabCore SlabKindMath.h).
float3 SlabMultipleScatteringFresnel(float3 f0, float3 f90, SlabGgxAlbedo average)
{
    const float complement = saturate(average.complement);
    const float3 fAvg = f0 + (f90 - f0) * (1.0f / 21.0f);
    return fAvg * fAvg * (1.0f - complement) / (1.0f - fAvg * complement);
}

// The compensated specular lobe's directional albedo at the direction whose terms are given: F0 a + F90 b + F_ms (1 - Ess).
float3 SlabSpecularAlbedo(SlabClosure closure, SlabGgxAlbedo albedo, SlabGgxAlbedo average)
{
    return closure.f0 * albedo.a + closure.f90 * albedo.b + SlabMultipleScatteringFresnel(closure.f0, closure.f90, average) * max(albedo.complement, 0.0f);
}

// Its cosine-weighted average, 2 int E(mu) mu dmu = F0 A + F90 B + F_ms (1 - Ess_avg), from the split's averages.
float3 SlabSpecularAverageOf(float3 f0, float3 f90, SlabGgxAlbedo average)
{
    return f0 * average.a + f90 * average.b + SlabMultipleScatteringFresnel(f0, f90, average) * max(average.complement, 0.0f);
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
    const float shape = max(terms.ggxL.complement, 0.0f) * max(terms.ggxV.complement, 0.0f) * SLAB_INV_PI / max(terms.ggxAverage.complement, 1.0e-6f);
    return f * (d * g2 / (4.0f * l.z * v.z)) + SlabMultipleScatteringFresnel(closure.f0, closure.f90, terms.ggxAverage) * shape;
}

// SlabEvaluateSpecular's two lobes apart (Materials_Cutover.md W126): the single-scattering GGX lobe D G2 F / (4 mu_l mu_v), and
// the compensation lobe F_ms f_ms(l, v). Their sum is SlabEvaluateSpecular.
float3 SlabEvaluateSpecularSingle(SlabClosure closure, float3 l, float3 v)
{
    if (l.z <= 0.0f || v.z <= 0.0f)
    {
        return 0.0f.xxx;
    }
    const float3 h = normalize(l + v);
    const float d = SlabGgxD(closure.alpha, h);
    const float g2 = SlabSmithG2(closure.alpha, l.z, v.z);
    return SlabSchlickFresnel(closure.f0, closure.f90, dot(l, h)) * (d * g2 / (4.0f * l.z * v.z));
}

float3 SlabEvaluateSpecularMultiple(SlabClosure closure, SlabClosureTerms terms)
{
    const float shape = max(terms.ggxL.complement, 0.0f) * max(terms.ggxV.complement, 0.0f) * SLAB_INV_PI / max(terms.ggxAverage.complement, 1.0e-6f);
    return SlabMultipleScatteringFresnel(closure.f0, closure.f90, terms.ggxAverage) * shape;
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
    const float3 complementL = 1.0f - SlabSpecularAlbedo(closure, terms.ggxL, terms.ggxAverage);
    const float3 complementV = 1.0f - SlabSpecularAlbedo(closure, terms.ggxV, terms.ggxAverage);
    const float3 averageComplement = max(1.0f - terms.specularAverage, 1.0e-6f);
    return SlabEonDiffuse(closure, terms, l, v) * complementL * complementV / averageComplement;
}

// The BSDF value, not multiplied by the cosine; zero when either direction is below the horizon.
float3 SlabEvaluate(SlabClosure closure, SlabClosureTerms terms, float3 l, float3 v)
{
    return SlabEvaluateSpecular(closure, terms, l, v) + SlabEvaluateDiffuse(closure, terms, l, v);
}

#endif // SLAB_CLOSURE_EVAL_HLSLI
