#ifndef SLAB_CLOSURE_SLAB_HLSLI
#define SLAB_CLOSURE_SLAB_HLSLI

// The Slab closure kind (SLAB_CLOSURE_KIND_SLAB): the slab BSDF, GGX specular with Kulla and Conty's reciprocal compensation
// over EON diffuse scaled by the specular's energy complement (slabClosureEval.hlsli). CPU twin: SlabCore SlabKinds.cpp
// SlabClosureKindModel. Included by slabKinds.hlsli; needs slabSurface.hlsli's types and helpers.
//
// Payload: p0 = (diffuse albedo, perceptual roughness), p1 = (F0, EON sigma), p2 = (F90, diffuse transmission). p2.w is 0 except in
// lighting, where the surface folds a closure's Interior extensions' diffuse transmission into it (OP10.5, SlabPackTransmission;
// slabSurface.hlsli SlabFoldDiffuseTransmission).
//
// Diffuse transmission (OP10.5): a Lambertian lobe across the surface of albedo rho_t, scaled as the diffuse is by the specular's
// energy complement at both directions (l's at |mu_l|): f_t = rho_t / pi (1 - E(mu_v)) (1 - E(|mu_l|)) / (1 - E_avg). Its albedo is
// rho_t (1 - E(mu_v)) and it is reciprocal between the sides. Compiled with SLAB_SURFACE_TRANSMISSION.
//
// Specular transmission (OP10.9; p2.w negative, slabSurface.hlsli SlabUnpackSpecularTransmission): the share t c of the diffuse
// that crosses through the specular interface instead. Outside, (1 - E_spec(mu_v)) t c crosses with the shape of the dielectric's
// transmission normalised by its albedo, f_T(l, v; ior) / E_T(mu_v) (thick; slabDielectric.hlsli), or of the GGX reflection
// mirrored under the surface over Ess(mu_v) (thin-walled: the two refractions cancel, the roughness stays). Inside a thick
// closure's object (g_SlabTransmissionInside, the path tracer's back-face hits) the closure is the bare interface at 1 / ior:
// reflection and refraction each over E_R + E_T there, so together they carry all the energy (the albedo tables' compensation,
// Kulla and Conty's scheme). The IOR comes from the mean F0 (W229), per wavelength with dispersion (g_SlabTransmissionWavelength).
#include "MaterialsShaders/include/slabDielectric.hlsli"

SlabSurfaceClosure SlabMakeSlabClosure(float3 diffuseAlbedo, float roughness, float3 f0, float diffuseRoughness, float3 f90, float3 normal,
    float weight, int cover)
{
    SlabSurfaceClosure c;
    c.kind = SLAB_CLOSURE_KIND_SLAB;
    c.p0 = float4(diffuseAlbedo, roughness);
    c.p1 = float4(f0, diffuseRoughness);
    c.p2 = float4(f90, 0.0f);
    c.normal = normal;
    c.weight = weight;
    c.cover = cover;
    return c;
}

float SlabClosureSlabRoughness(SlabSurfaceClosure c)
{
    return c.p0.w;
}

// slabClosureEval.hlsli's closure for the payload.
SlabClosure SlabClosureSlabParameters(SlabSurfaceClosure c)
{
    SlabClosure closure;
    closure.diffuseAlbedo = c.p0.rgb;
    closure.f0 = saturate(c.p1.rgb);
    closure.f90 = saturate(c.p2.rgb);
    closure.alpha = SlabRoughnessToAlpha(c.p0.w);
    closure.diffuseRoughness = saturate(c.p1.w);
    return closure;
}

// A Slab closure under Fresnel or Frame extensions (CS2), not multiplied by the cosine. `factor`, the
// product of the extensions' factors (surfaceLighting.hlsli MaterialsLightingExtension), scales the single-scattering lobe of `c`
// alone. The compensation lobe and the diffuse are those of `baked`, `c` with its Fresnel and Frame extensions baked into F0,
// F90 and roughness by each kind's Bake (the film's average F, the anisotropic lobe's RMS roughness), so the multiple scattering
// and the diffuse's energy complement follow the modified lobe's albedo, as the image-based light's split sum does
// (MaterialsLightingImageClosure). At strength 0 the bake is the closure and this is EvaluateLocal. CPU twin: SlabCore
// SlabSurfaceModel::Evaluate.
SlabSurfaceResponse SlabClosureSlabEvaluateExtended(SlabSurfaceClosure c, SlabSurfaceClosure baked, float3 l, float3 v, float3 factor)
{
    SlabSurfaceResponse r;
    r.diffuse = 0.0f.xxx;
    r.specular = 0.0f.xxx;
    r.transmission = 0.0f.xxx;
    if (l.z <= 0.0f || v.z <= 0.0f)
    {
        return r;
    }
    const SlabClosure lobe = SlabClosureSlabParameters(c);
    const SlabClosure closure = SlabClosureSlabParameters(baked);
    const SlabClosureTerms terms = SlabLookupTerms(closure, SlabClosureSlabRoughness(baked), l.z, v.z);
    r.specular = SlabEvaluateSpecularSingle(lobe, l, v) * factor + SlabEvaluateSpecularMultiple(closure, terms);
    r.diffuse = SlabEvaluateDiffuse(closure, terms, l, v);
    return r;
}

#if SLAB_SURFACE_TRANSMISSION
// f_t (not times the cosine) for l below the horizon and v above it; 0 without a transmission albedo.
float3 SlabClosureSlabEvaluateTransmission(SlabSurfaceClosure c, float3 l, float3 v)
{
    const float3 rho = SlabUnpackTransmission(c.p2.w);
    const SlabClosure closure = SlabClosureSlabParameters(c);
    const float roughness = SlabClosureSlabRoughness(c);
    const SlabGgxAlbedo average = SlabLookupGgxAverage(roughness);
    const float3 complementL = 1.0f - SlabSpecularAlbedo(closure, SlabLookupGgx(roughness, -l.z), average);
    const float3 complementV = 1.0f - SlabSpecularAlbedo(closure, SlabLookupGgx(roughness, v.z), average);
    const float3 averageComplement = max(1.0f - SlabSpecularAverageOf(closure.f0, closure.f90, average), 1.0e-6f);
    return rho * SLAB_INV_PI * complementL * complementV / averageComplement;
}
#endif

#if SLAB_SURFACE_TRANSMISSION
// The specular interface's IOR (from the mean F0, per wavelength with dispersion) and clamped roughness.
float SlabClosureSlabIor(SlabSurfaceClosure c, SlabSpecularTransmission st)
{
    const float3 f0 = saturate(c.p1.rgb);
    const float ior = SlabDielectricIorFromF0((f0.r + f0.g + f0.b) * (1.0f / 3.0f));
    return SlabDispersionIor(ior, st.dispersion, g_SlabTransmissionWavelength);
}

// The specular transmission's response (OP10.9); `handled` false when the closure has none (the caller goes on as before).
SlabSurfaceResponse SlabClosureSlabSpecularTransmission(SlabSurfaceClosure c, SlabSpecularTransmission st, float3 l, float3 v, out bool handled)
{
    SlabSurfaceResponse r;
    r.diffuse = 0.0f.xxx;
    r.specular = 0.0f.xxx;
    r.transmission = 0.0f.xxx;
    handled = false;
    const float roughness = SlabClampRoughness(SlabClosureSlabRoughness(c));
    const float alpha = SlabRoughnessToAlpha(roughness);
    const float ior = SlabClosureSlabIor(c, st);
    if (!st.thin && g_SlabTransmissionInside)
    {
        handled = true;
        if (v.z <= 0.0f)
        {
            return r;
        }
        const float eta = 1.0f / ior;
        const float2 e = SlabLookupDielectric(roughness, eta, v.z);
        const float inverse = 1.0f / max(e.x + e.y, 1.0e-6f);
        r.specular = (SlabDielectricReflection(alpha, eta, l, v) * inverse).xxx;
        r.transmission = (SlabDielectricTransmission(alpha, eta, l, v) * inverse).xxx;
        return r;
    }
    if (l.z >= 0.0f || v.z <= 0.0f)
    {
        return r;
    }
    handled = true;
    const SlabClosure closure = SlabClosureSlabParameters(c);
    const float3 complement = 1.0f - SlabSpecularAlbedo(closure, SlabLookupGgx(roughness, v.z), SlabLookupGgxAverage(roughness));
    float shape;
    if (st.thin)
    {
        const float3 lm = float3(l.xy, -l.z);
        const SlabGgxAlbedo ess = SlabLookupGgx(roughness, v.z);
        shape = SlabGgxD(alpha, normalize(lm + v)) * SlabSmithG2(alpha, lm.z, v.z) / (4.0f * lm.z * v.z) / max(ess.a + ess.b, 1.0e-6f);
    }
    else
    {
        shape = SlabDielectricTransmission(alpha, ior, l, v) / max(SlabLookupDielectric(roughness, ior, v.z).y, 1.0e-6f);
    }
    r.transmission = st.albedo * complement * shape;
    return r;
}

// What the specular transmission passes straight through from outside at view cosine muV (OP10.9's raster forward bucket): its
// albedo times what the specular reflection leaves, the lobe's whole integral (its shape is normalised to 1 above).
float3 SlabClosureSlabStraightThrough(SlabSurfaceClosure c, float3 albedo, float muV)
{
    const float roughness = SlabClampRoughness(SlabClosureSlabRoughness(c));
    const SlabClosure closure = SlabClosureSlabParameters(c);
    const float mu = clamp(muV, 1.0e-3f, 1.0f);
    return albedo * (1.0f - SlabSpecularAlbedo(closure, SlabLookupGgx(roughness, mu), SlabLookupGgxAverage(roughness)));
}
#endif

struct SlabClosureSlab : ISlabClosureKind
{
    SlabSurfaceResponse EvaluateLocal(SlabSurfaceClosure c, float3 l, float3 v)
    {
        SlabSurfaceResponse r;
        r.diffuse = 0.0f.xxx;
        r.specular = 0.0f.xxx;
        r.transmission = 0.0f.xxx;
#if SLAB_SURFACE_TRANSMISSION
        [branch]
        if (c.p2.w < 0.0f)
        {
            bool handled;
            const SlabSurfaceResponse t = SlabClosureSlabSpecularTransmission(c, SlabUnpackSpecularTransmission(c.p2.w), l, v, handled);
            if (handled)
            {
                return t;
            }
        }
        if (l.z < 0.0f && v.z > 0.0f)
        {
            if (c.p2.w > 0.0f)
            {
                r.transmission = SlabClosureSlabEvaluateTransmission(c, l, v);
            }
            return r;
        }
#endif
        if (l.z <= 0.0f || v.z <= 0.0f)
        {
            return r;
        }
        const SlabClosure closure = SlabClosureSlabParameters(c);
        const SlabClosureTerms terms = SlabLookupTerms(closure, SlabClosureSlabRoughness(c), l.z, v.z);
        r.specular = SlabEvaluateSpecular(closure, terms, l, v);
        r.diffuse = SlabEvaluateDiffuse(closure, terms, l, v);
        return r;
    }

    // The specular from the table, EON's own albedo exact, the specular complement at L replaced by its average (SlabCore
    // SlabClosureKindModel::Albedo).
    SlabSurfaceResponse Albedo(SlabSurfaceClosure c, float muV)
    {
        SlabSurfaceResponse r;
        r.diffuse = 0.0f.xxx;
        r.specular = 0.0f.xxx;
        r.transmission = 0.0f.xxx;
        if (muV <= 0.0f)
        {
            return r;
        }
        const SlabClosure closure = SlabClosureSlabParameters(c);
        const float3 specular = SlabSpecularAlbedo(closure, SlabLookupGgx(SlabClosureSlabRoughness(c), muV), SlabLookupGgxAverage(SlabClosureSlabRoughness(c)));
        r.specular = specular;
        const float sigma = closure.diffuseRoughness;
        const float3 rho = closure.diffuseAlbedo;
        const float fonAverage = SlabFonAverage(sigma);
        const float averageComplement = 1.0f - fonAverage;
        const float fonV = SlabLookupFon(sigma, muV);
        float3 eon = rho * fonV;
        if (averageComplement > 1.0e-6f)
        {
            eon += rho * rho * fonAverage / (1.0f - rho * averageComplement) * (1.0f - fonV);
        }
        r.diffuse = eon * (1.0f - specular);
#if SLAB_SURFACE_TRANSMISSION
        r.transmission = SlabUnpackTransmission(c.p2.w) * (1.0f - specular);
        [branch]
        if (c.p2.w < 0.0f)
        {
            const SlabSpecularTransmission st = SlabUnpackSpecularTransmission(c.p2.w);
            r.transmission = st.albedo * (1.0f - specular);
            if (!st.thin && g_SlabTransmissionInside)
            {
                // Inside: the bare interface's albedos over their sum (SlabCore SlabClosureKindModel::Albedo).
                const float2 e = SlabLookupDielectric(SlabClampRoughness(SlabClosureSlabRoughness(c)), 1.0f / SlabClosureSlabIor(c, st), muV);
                const float inverse = 1.0f / max(e.x + e.y, 1.0e-6f);
                r.diffuse = 0.0f.xxx;
                r.specular = (e.x * inverse).xxx;
                r.transmission = (e.y * inverse).xxx;
            }
        }
#endif
        return r;
    }

    // The specular's table average, EON's average albedo times its complement (SlabCore AverageLobeAlbedo).
    SlabSurfaceResponse AverageAlbedo(SlabSurfaceClosure c)
    {
        const SlabClosure closure = SlabClosureSlabParameters(c);
        const float fonAverage = SlabFonAverage(closure.diffuseRoughness);
        const float3 rho = saturate(closure.diffuseAlbedo);
        const float3 multiple = rho * rho * fonAverage / (1.0f - rho * (1.0f - fonAverage));
        SlabSurfaceResponse a;
        a.specular = saturate(SlabSpecularAverage(closure.f0, closure.f90, SlabClosureSlabRoughness(c)));
        a.diffuse = (rho * fonAverage + multiple * (1.0f - fonAverage)) * (1.0f - a.specular);
        a.transmission = 0.0f.xxx;
#if SLAB_SURFACE_TRANSMISSION
        a.transmission = (c.p2.w < 0.0f ? SlabUnpackSpecularTransmission(c.p2.w).albedo : SlabUnpackTransmission(c.p2.w)) * (1.0f - a.specular);
#endif
        return a;
    }

    bool LobeEligible(SlabSurfaceClosure c, uint lobe)
    {
#if SLAB_SURFACE_TRANSMISSION
        if (lobe == SLAB_LOBE_TRANSMISSION)
        {
            return c.p2.w != 0.0f;
        }
#endif
        return lobe == SLAB_LOBE_SPECULAR || (lobe == SLAB_LOBE_DIFFUSE && max(c.p0.x, max(c.p0.y, c.p0.z)) > 0.0f);
    }

    // The specular: a visible-normal GGX reflection (Heitz 2018; the surfaces' samplers draw a Slab closure's specular by bounded
    // spherical caps instead, OP10.1), whose density covers the compensation lobe too (SlabCore
    // SlabClosureKindModel::SampleLocal); the diffuse: cosine.
    float3 SampleLocal(SlabSurfaceClosure c, float3 v, float2 u, uint lobe)
    {
#if SLAB_SURFACE_TRANSMISSION
        [branch]
        if (lobe == SLAB_LOBE_TRANSMISSION && c.p2.w < 0.0f)
        {
            // Specular transmission (OP10.9): a visible normal refracted (thick; NaN under total internal reflection, a failed
            // sample), or the mirrored reflection (thin-walled).
            const SlabSpecularTransmission st = SlabUnpackSpecularTransmission(c.p2.w);
            const float alpha = SlabRoughnessToAlpha(SlabClosureSlabRoughness(c));
            if (st.thin)
            {
                const float3 h = SlabSampleGgxVisibleNormal(v, alpha, u);
                const float3 l = h * (2.0f * dot(v, h)) - v;
                return float3(l.xy, -l.z);
            }
            const float ior = SlabClosureSlabIor(c, st);
            return SlabDielectricSampleTransmission(alpha, g_SlabTransmissionInside ? 1.0f / ior : ior, v, u);
        }
#endif
        if (lobe == SLAB_LOBE_SPECULAR)
        {
            const float3 h = SlabSampleGgxVisibleNormal(v, SlabRoughnessToAlpha(SlabClosureSlabRoughness(c)), u);
            return h * (2.0f * dot(v, h)) - v;
        }
        const float3 l = SlabSampleCosine(u);
        return lobe == SLAB_LOBE_TRANSMISSION ? float3(l.xy, -l.z) : l;
    }

    float PdfLocal(SlabSurfaceClosure c, float3 l, float3 v, uint lobe)
    {
#if SLAB_SURFACE_TRANSMISSION
        [branch]
        if (lobe == SLAB_LOBE_TRANSMISSION && c.p2.w < 0.0f)
        {
            const SlabSpecularTransmission st = SlabUnpackSpecularTransmission(c.p2.w);
            const float alpha = SlabRoughnessToAlpha(SlabClosureSlabRoughness(c));
            if (st.thin)
            {
                return l.z < 0.0f ? SlabGgxReflectionPdf(alpha, float3(l.xy, -l.z), v) : 0.0f;
            }
            const float ior = SlabClosureSlabIor(c, st);
            return SlabDielectricTransmissionPdf(alpha, g_SlabTransmissionInside ? 1.0f / ior : ior, l, v);
        }
#endif
        if (lobe == SLAB_LOBE_SPECULAR)
        {
            return SlabGgxReflectionPdf(SlabRoughnessToAlpha(SlabClosureSlabRoughness(c)), l, v);
        }
        return max(lobe == SLAB_LOBE_TRANSMISSION ? -l.z : l.z, 0.0f) * SLAB_INV_PI;
    }

    SlabClosureShape Shape(SlabSurfaceClosure c)
    {
        SlabClosureShape shape;
        shape.roughness = SlabClampRoughness(SlabClosureSlabRoughness(c));
        shape.diffuseColor = c.p0.rgb;
        shape.specularColor = saturate(c.p1.rgb);
        return shape;
    }

    float GuideInverseEss(SlabSurfaceClosure c, float muV)
    {
        const SlabGgxAlbedo ess = SlabLookupGgx(SlabClosureSlabRoughness(c), muV);
        return 1.0f / max(ess.a + ess.b, 1.0e-6f);
    }
};

#endif // SLAB_CLOSURE_SLAB_HLSLI
