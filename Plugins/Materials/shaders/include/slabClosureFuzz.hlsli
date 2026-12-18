#ifndef SLAB_CLOSURE_FUZZ_HLSLI
#define SLAB_CLOSURE_FUZZ_HLSLI

// The Fuzz closure kind (SLAB_CLOSURE_KIND_FUZZ): the fuzz layer's own reflection, a sheen lobe (Zeltner, Burley and Chiang
// 2022, "Practical Multiple-Scattering Sheen Using Linearly Transformed Cosines", as OpenPBR 1.1's fuzz uses it). Lobe 0 is
// the sheen made reciprocal, color (f(l, v) + f(v, l)) / 2 of the LTC lobe f(l, v) = R(mu_v) D_v(l) / mu_l, D_v the LTC in a
// frame turned about the normal so v has no y component; lobe 1 is empty. Its albedo is
// color A(mu_v), A = (R + X) / 2 from the table. It samples the LTC of v (exact for the first half, an unbiased proposal for
// the whole). Where the table holds no lobe (its zero entries, where R is 0 too) that LTC samples the cosine. CPU twin: SlabCore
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

// The LTC lobe R(mu_from) D_from(to) / mu_to (both above the horizon): one half of the reciprocal lobe.
float SlabFuzzLobe(float roughness, float3 to, float3 from)
{
    const float4 ltc = SlabLookupFuzz(roughness, from.z);
    if (ltc.x <= SLAB_FUZZ_MIN_AINV)
    {
        return 0.0f;
    }
    const float2 cs = SlabFuzzViewAzimuth(from);
    const float3 aligned = float3(to.x * cs.x + to.y * cs.y, -to.x * cs.y + to.y * cs.x, to.z);
    return ltc.z * SlabFuzzLtcDensity(ltc, aligned) / to.z;
}

struct SlabClosureFuzz : ISlabClosureKind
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
        const float roughness = saturate(c.p0.w);
        r.specular = saturate(c.p0.rgb) * (0.5f * (SlabFuzzLobe(roughness, l, v) + SlabFuzzLobe(roughness, v, l)));
        return r;
    }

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
        r.specular = saturate(c.p0.rgb) * SlabLookupFuzz(saturate(c.p0.w), muV).w;
        return r;
    }

    SlabSurfaceResponse AverageAlbedo(SlabSurfaceClosure c)
    {
        SlabSurfaceResponse a;
        a.diffuse = 0.0f.xxx;
        a.specular = saturate(c.p0.rgb) * SlabFuzzAverage(saturate(c.p0.w));
        a.transmission = 0.0f.xxx;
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
