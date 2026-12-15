#ifndef TEST_KINDS_TEST_VEIL_HLSLI
#define TEST_KINDS_TEST_VEIL_HLSLI

// TEST_VEIL (SLAB_CLOSURE_KIND_TEST_VEIL and SLAB_COVER_KIND_TEST_VEIL, id 31): a test-only closure kind with an 8-word record
// whose word 4 is its veil's T (a float), kept in the payload's p2.w; its BSDF is Lambertian of p0.rgb (no table). In a Layer's
// top it makes a TEST_VEIL cover: tau(mu) = T one way, no interreflection. CPU twins: ../TestKinds.h TestVeilClosure, TestVeilCover.

struct SlabClosureTestVeil : ISlabClosureKind
{
    SlabSurfaceResponse EvaluateLocal(SlabSurfaceClosure c, float3 l, float3 v)
    {
        SlabSurfaceResponse r;
        r.diffuse = l.z > 0.0f && v.z > 0.0f ? saturate(c.p0.rgb) * SLAB_INV_PI : 0.0f.xxx;
        r.specular = 0.0f.xxx;
        return r;
    }

    SlabSurfaceResponse Albedo(SlabSurfaceClosure c, float muV)
    {
        SlabSurfaceResponse r;
        r.diffuse = muV > 0.0f ? saturate(c.p0.rgb) : 0.0f.xxx;
        r.specular = 0.0f.xxx;
        return r;
    }

    SlabSurfaceResponse AverageAlbedo(SlabSurfaceClosure c)
    {
        SlabSurfaceResponse r;
        r.diffuse = saturate(c.p0.rgb);
        r.specular = 0.0f.xxx;
        return r;
    }

    bool LobeEligible(SlabSurfaceClosure c, uint lobe)
    {
        return lobe == SLAB_LOBE_DIFFUSE && max(c.p0.x, max(c.p0.y, c.p0.z)) > 0.0f;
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
        shape.diffuseColor = saturate(c.p0.rgb);
        shape.specularColor = 0.0f.xxx;
        return shape;
    }

    float GuideInverseEss(SlabSurfaceClosure c, float muV)
    {
        return 1.0f;
    }

    // The record: word 4 is T, clamped to [0, 1] (0.5 when absent); the rest zero.
    void EncodeRecord(float4 parameters0, float4 parameters1, uint count, out uint4 record0, out uint4 record1)
    {
        record0 = uint4(0u, 0u, 0u, 0u);
        record1 = uint4(asuint(clamp(count > 0u ? parameters0.x : 0.5f, 0.0f, 1.0f)), 0u, 0u, 0u);
    }

    SlabSurfaceClosure FromBase(SlabSurfaceClosure base, uint4 record0, uint4 record1)
    {
        SlabSurfaceClosure c = base;
        c.kind = SLAB_CLOSURE_KIND_TEST_VEIL;
        c.p0 = float4(base.p0.rgb, 0.0f);
        c.p1 = 0.0f.xxxx;
        c.p2 = float4(0.0f, 0.0f, 0.0f, asfloat(record1.x));
        return c;
    }

    // Its cover role: a veil of T = the closure's p2.w at the closure's normal.
    SlabSurfaceCover MakeCover(SlabSurfaceClosure closure, SlabSurfaceClosure base, float3 transmittance, float coverage, float weight, int parent)
    {
        SlabSurfaceCover c = (SlabSurfaceCover)0;
        c.kind = SLAB_COVER_KIND_TEST_VEIL;
        c.p0 = float4(closure.p2.w, 0.0f, 0.0f, 0.0f);
        c.normal = closure.normal;
        c.coverage = coverage;
        c.weight = weight;
        c.parent = parent;
        c.diffuseScale = 1.0f.xxx;
        c.specularScale = 1.0f.xxx;
        c.emissionScale = 1.0f.xxx;
        return c;
    }
};

struct SlabCoverTestVeil : ISlabCoverKind
{
    float3 Transmission(SlabSurfaceCover c, float mu)
    {
        return saturate(c.p0.x).xxx;
    }

    SlabCoverScale Interreflection(SlabSurfaceCover c, float3 belowDiffuse, float3 belowSpecular)
    {
        return SlabCoverScaleIdentity();
    }

    float Roughness(SlabSurfaceCover c)
    {
        return 0.3f;
    }

    float3 MeanRoundTrip(SlabSurfaceCover c)
    {
        const float t = saturate(c.p0.x);
        return (t * t).xxx;
    }
};

#endif // TEST_KINDS_TEST_VEIL_HLSLI
