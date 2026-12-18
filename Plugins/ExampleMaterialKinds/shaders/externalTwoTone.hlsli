#ifndef EXAMPLE_KINDS_EXTERNAL_TWO_TONE_HLSLI
#define EXAMPLE_KINDS_EXTERNAL_TWO_TONE_HLSLI

// EXTERNAL_TWO_TONE (SLAB_CLOSURE_KIND_EXTERNAL_TWO_TONE, id 17): a reciprocal two-colour diffuse registered from outside the
// materials module (OP8.1), f = (1 / pi) lerp(A, B, (1 - mu_l)(1 - mu_v)). CPU twin and formulas:
// include/ExampleMaterialKinds/ExampleKinds.h. Included by the registered kinds' dispatch (MaterialsKinds/slabRegisteredKinds.hlsli)
// after slabSurface.hlsli's types and helpers.
//
// Payload: p0 = (A, 0), p1 = (B, 0), p2 unused. Record (8 words, FromBase): record0.xyz = asuint(A), record1.xyz = asuint(B).

SlabSurfaceClosure SlabMakeExternalTwoToneClosure(float3 a, float3 b, float3 normal, float weight, int cover)
{
    SlabSurfaceClosure c;
    c.kind = SLAB_CLOSURE_KIND_EXTERNAL_TWO_TONE;
    c.p0 = float4(a, 0.0f);
    c.p1 = float4(b, 0.0f);
    c.p2 = 0.0f.xxxx;
    c.normal = normal;
    c.weight = weight;
    c.cover = cover;
    return c;
}

struct SlabClosureExternalTwoTone : ISlabClosureKind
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
        const float t = (1.0f - l.z) * (1.0f - v.z);
        r.diffuse = lerp(saturate(c.p0.rgb), saturate(c.p1.rgb), t) * SLAB_INV_PI;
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
        r.diffuse = lerp(saturate(c.p0.rgb), saturate(c.p1.rgb), (1.0f - muV) / 3.0f);
        return r;
    }

    SlabSurfaceResponse AverageAlbedo(SlabSurfaceClosure c)
    {
        SlabSurfaceResponse a;
        a.diffuse = lerp(saturate(c.p0.rgb), saturate(c.p1.rgb), 1.0f / 9.0f);
        a.specular = 0.0f.xxx;
        a.transmission = 0.0f.xxx;
        return a;
    }

    bool LobeEligible(SlabSurfaceClosure c, uint lobe)
    {
        const float3 m = max(c.p0.rgb, c.p1.rgb);
        return lobe == SLAB_LOBE_DIFFUSE && max(m.x, max(m.y, m.z)) > 0.0f;
    }

    float3 SampleLocal(SlabSurfaceClosure c, float3 v, float2 u, uint lobe)
    {
        return SlabSampleCosine(u);
    }

    float PdfLocal(SlabSurfaceClosure c, float3 l, float3 v, uint lobe)
    {
        return l.z > 0.0f ? l.z * SLAB_INV_PI : 0.0f;
    }

    SlabClosureShape Shape(SlabSurfaceClosure c)
    {
        SlabClosureShape shape;
        shape.roughness = 1.0f;
        shape.diffuseColor = lerp(saturate(c.p0.rgb), saturate(c.p1.rgb), 1.0f / 9.0f);
        shape.specularColor = 0.0f.xxx;
        return shape;
    }

    float GuideInverseEss(SlabSurfaceClosure c, float muV)
    {
        return 1.0f;
    }

    // The record of the material's parameters (ExternalTwoToneKindModel::EncodeRecord): A's r, g, b then B's, the defaults
    // (0.8, 0.3, 0.2) and (0.2, 0.4, 0.9) where absent, each clamped to [0, 1].
    void EncodeRecord(float4 parameters, float4 parameters1, uint count, out uint4 record0, out uint4 record1)
    {
        const float3 a = float3(count > 0u ? parameters.x : 0.8f, count > 1u ? parameters.y : 0.3f, count > 2u ? parameters.z : 0.2f);
        const float3 b = float3(count > 3u ? parameters.w : 0.2f, count > 4u ? parameters1.x : 0.4f, count > 5u ? parameters1.y : 0.9f);
        record0 = uint4(asuint(clamp(a, 0.0f, 1.0f)), 0u);
        record1 = uint4(asuint(clamp(b, 0.0f, 1.0f)), 0u);
    }

    // A Slab closure turned into this kind: the record's colours, the base's normal, weight and cover.
    SlabSurfaceClosure FromBase(SlabSurfaceClosure base, uint4 record0, uint4 record1)
    {
        return SlabMakeExternalTwoToneClosure(asfloat(record0.xyz), asfloat(record1.xyz), base.normal, base.weight, base.cover);
    }
};

#endif // EXAMPLE_KINDS_EXTERNAL_TWO_TONE_HLSLI
