#ifndef SLAB_CLOSURE_FUZZ_HLSLI
#define SLAB_CLOSURE_FUZZ_HLSLI

// The Fuzz closure kind (SLAB_CLOSURE_KIND_FUZZ): the fuzz layer's own reflection, a sheen lobe (Zeltner, Burley and Chiang
// 2022, "Practical Multiple-Scattering Sheen Using Linearly Transformed Cosines", as OpenPBR 1.1's fuzz uses it). Lobe 0 is
// the sheen, color R(mu_v) D_LTC(l) / mu_l in a frame turned about the normal so v has no y component; lobe 1 is empty. The
// LTC maps the upper hemisphere onto itself, so the lobe integrates to color R(mu_v) and samples exactly. Where the table
// holds no lobe (its zero entries, where R is 0 too) the lobe reflects nothing and samples the cosine. CPU twin: SlabCore
// SlabKinds.cpp FuzzClosureKindModel. Included by slabKinds.hlsli; needs slabSurface.hlsli's types and helpers.
//
// Payload: p0 = (color, fuzz roughness), p1 and p2 unused.

#define SLAB_FUZZ_MIN_AINV 1.0e-4f

SlabSurfaceClosure SlabMakeFuzzClosure(float3 color, float roughness, float3 normal, float weight, int cover)
{
    SlabSurfaceClosure c;
    c.kind = SLAB_CLOSURE_KIND_FUZZ;
    c.p0 = float4(color, roughness);
    c.p1 = 0.0f.xxxx;
    c.p2 = 0.0f.xxxx;
    c.normal = normal;
    c.weight = weight;
    c.cover = cover;
    return c;
}

// (cos, sin) of v's azimuth in the local frame.
float2 SlabFuzzViewAzimuth(float3 v)
{
    const float len = sqrt(v.x * v.x + v.y * v.y);
    return len > 1.0e-12f ? v.xy / len : float2(1.0f, 0.0f);
}

// D_LTC(l) for the view-aligned direction l: the clamped cosine of M^-1 l over pi, times det(M^-1) / |M^-1 l|^3.
float SlabFuzzLtcDensity(float4 ltc, float3 l)
{
    const float3 o = float3(ltc.x * l.x + ltc.y * l.z, ltc.x * l.y, l.z);
    const float len = length(o);
    if (len <= 0.0f)
    {
        return 0.0f;
    }
    const float jacobian = ltc.x * ltc.x / max(len * len * len, 1.0e-6f);
    return max(o.z / len, 0.0f) * SLAB_INV_PI * jacobian;
}

struct SlabClosureFuzz : ISlabClosureKind
{
    SlabSurfaceResponse EvaluateLocal(SlabSurfaceClosure c, float3 l, float3 v)
    {
        SlabSurfaceResponse r;
        r.diffuse = 0.0f.xxx;
        r.specular = 0.0f.xxx;
        if (l.z <= 0.0f || v.z <= 0.0f)
        {
            return r;
        }
        const float4 ltc = SlabLookupFuzz(saturate(c.p0.w), v.z);
        if (ltc.x <= SLAB_FUZZ_MIN_AINV)
        {
            return r;
        }
        const float2 cs = SlabFuzzViewAzimuth(v);
        const float3 lv = float3(l.x * cs.x + l.y * cs.y, -l.x * cs.y + l.y * cs.x, l.z);
        r.specular = saturate(c.p0.rgb) * (ltc.z * SlabFuzzLtcDensity(ltc, lv) / l.z);
        return r;
    }

    SlabSurfaceResponse Albedo(SlabSurfaceClosure c, float muV)
    {
        SlabSurfaceResponse r;
        r.diffuse = 0.0f.xxx;
        r.specular = 0.0f.xxx;
        if (muV <= 0.0f)
        {
            return r;
        }
        const float4 ltc = SlabLookupFuzz(saturate(c.p0.w), muV);
        r.specular = ltc.x > SLAB_FUZZ_MIN_AINV ? saturate(c.p0.rgb) * ltc.z : 0.0f.xxx;
        return r;
    }

    SlabSurfaceResponse AverageAlbedo(SlabSurfaceClosure c)
    {
        SlabSurfaceResponse a;
        a.diffuse = 0.0f.xxx;
        a.specular = saturate(c.p0.rgb) * SlabFuzzAverage(saturate(c.p0.w));
        return a;
    }

    bool LobeEligible(SlabSurfaceClosure c, uint lobe)
    {
        return lobe == SLAB_LOBE_SPECULAR && max(c.p0.x, max(c.p0.y, c.p0.z)) > 0.0f;
    }

    // A cosine direction mapped by M (the inverse of SlabFuzzLtcDensity's map, which leaves z alone), turned back to v's azimuth.
    float3 SampleLocal(SlabSurfaceClosure c, float3 v, float2 u, uint lobe)
    {
        const float3 o = SlabSampleCosine(u);
        const float4 ltc = SlabLookupFuzz(saturate(c.p0.w), max(v.z, 0.0f));
        if (ltc.x <= SLAB_FUZZ_MIN_AINV)
        {
            return o;
        }
        const float3 lv = normalize(float3((o.x - ltc.y * o.z) / ltc.x, o.y / ltc.x, o.z));
        const float2 cs = SlabFuzzViewAzimuth(v);
        return float3(lv.x * cs.x - lv.y * cs.y, lv.x * cs.y + lv.y * cs.x, lv.z);
    }

    float PdfLocal(SlabSurfaceClosure c, float3 l, float3 v, uint lobe)
    {
        if (l.z <= 0.0f)
        {
            return 0.0f;
        }
        const float4 ltc = SlabLookupFuzz(saturate(c.p0.w), max(v.z, 0.0f));
        if (ltc.x <= SLAB_FUZZ_MIN_AINV)
        {
            return l.z * SLAB_INV_PI;
        }
        const float2 cs = SlabFuzzViewAzimuth(v);
        return SlabFuzzLtcDensity(ltc, float3(l.x * cs.x + l.y * cs.y, -l.x * cs.y + l.y * cs.x, l.z));
    }

    // The sheen has no GGX shape: the guide and the prefiltered environment take the broadest one.
    SlabClosureShape Shape(SlabSurfaceClosure c)
    {
        SlabClosureShape shape;
        shape.roughness = 1.0f;
        shape.diffuseColor = 0.0f.xxx;
        shape.specularColor = saturate(c.p0.rgb);
        return shape;
    }

    float GuideInverseEss(SlabSurfaceClosure c, float muV)
    {
        const SlabGgxAlbedo ess = SlabLookupGgx(1.0f, muV);
        return 1.0f / max(ess.a + ess.b, 1.0e-6f);
    }
};

#endif // SLAB_CLOSURE_FUZZ_HLSLI
