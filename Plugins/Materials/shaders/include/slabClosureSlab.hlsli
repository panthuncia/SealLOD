#ifndef SLAB_CLOSURE_SLAB_HLSLI
#define SLAB_CLOSURE_SLAB_HLSLI

// The Slab closure kind (SLAB_CLOSURE_KIND_SLAB): the slab BSDF, GGX specular with Kulla and Conty's reciprocal compensation
// over EON diffuse scaled by the specular's energy complement (slabClosureEval.hlsli). CPU twin: SlabCore SlabKinds.cpp
// SlabClosureKindModel. Included by slabKinds.hlsli; needs slabSurface.hlsli's types and helpers.
//
// Payload: p0 = (diffuse albedo, perceptual roughness), p1 = (F0, EON sigma), p2 = (F90, unused).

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

struct SlabClosureSlab : ISlabClosureKind
{
    SlabSurfaceResponse EvaluateLocal(SlabSurfaceClosure c, float3 l, float3 v)
    {
        SlabSurfaceResponse r;
        r.diffuse = 0.0f.xxx;
        r.specular = 0.0f.xxx;
        r.transmission = 0.0f.xxx;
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
        return a;
    }

    bool LobeEligible(SlabSurfaceClosure c, uint lobe)
    {
        return lobe == SLAB_LOBE_SPECULAR || (lobe == SLAB_LOBE_DIFFUSE && max(c.p0.x, max(c.p0.y, c.p0.z)) > 0.0f);
    }

    // The specular: a visible-normal GGX reflection (Heitz 2018; the surfaces' samplers draw a Slab closure's specular by bounded
    // spherical caps instead, OP10.1), whose density covers the compensation lobe too (SlabCore
    // SlabClosureKindModel::SampleLocal); the diffuse: cosine.
    float3 SampleLocal(SlabSurfaceClosure c, float3 v, float2 u, uint lobe)
    {
        if (lobe == SLAB_LOBE_SPECULAR)
        {
            const float3 h = SlabSampleGgxVisibleNormal(v, SlabRoughnessToAlpha(SlabClosureSlabRoughness(c)), u);
            return h * (2.0f * dot(v, h)) - v;
        }
        return SlabSampleCosine(u);
    }

    float PdfLocal(SlabSurfaceClosure c, float3 l, float3 v, uint lobe)
    {
        if (lobe == SLAB_LOBE_SPECULAR)
        {
            return SlabGgxReflectionPdf(SlabRoughnessToAlpha(SlabClosureSlabRoughness(c)), l, v);
        }
        return max(l.z, 0.0f) * SLAB_INV_PI;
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
