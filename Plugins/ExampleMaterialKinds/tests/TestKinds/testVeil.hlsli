#ifndef TEST_KINDS_TEST_VEIL_HLSLI
#define TEST_KINDS_TEST_VEIL_HLSLI

// TEST_VEIL (SLAB_CLOSURE_KIND_TEST_VEIL and SLAB_COVER_KIND_TEST_VEIL, id 31): a test-only closure kind with an 8-word record
// whose word 4 is its veil's T (a float), kept in the payload's p2.w; its BSDF is the Slab kind's on its base payload (which
// leaves p2.w unused). In a Layer's top it makes a TEST_VEIL cover: tau(mu) = T one way, no interreflection. CPU twins:
// ../TestKinds.h TestVeilClosure, TestVeilCover.

SlabSurfaceClosure SlabTestVeilAsSlab(SlabSurfaceClosure c)
{
    SlabSurfaceClosure s = c;
    s.kind = SLAB_CLOSURE_KIND_SLAB;
    return s;
}

struct SlabClosureTestVeil : ISlabClosureKind
{
    SlabSurfaceResponse EvaluateLocal(SlabSurfaceClosure c, float3 l, float3 v)
    {
        SlabClosureSlab k;
        return k.EvaluateLocal(SlabTestVeilAsSlab(c), l, v);
    }

    SlabSurfaceResponse Albedo(SlabSurfaceClosure c, float muV)
    {
        SlabClosureSlab k;
        return k.Albedo(SlabTestVeilAsSlab(c), muV);
    }

    SlabSurfaceResponse AverageAlbedo(SlabSurfaceClosure c)
    {
        SlabClosureSlab k;
        return k.AverageAlbedo(SlabTestVeilAsSlab(c));
    }

    bool LobeEligible(SlabSurfaceClosure c, uint lobe)
    {
        SlabClosureSlab k;
        return k.LobeEligible(SlabTestVeilAsSlab(c), lobe);
    }

    float3 SampleLocal(SlabSurfaceClosure c, float3 v, float2 u, uint lobe)
    {
        SlabClosureSlab k;
        return k.SampleLocal(SlabTestVeilAsSlab(c), v, u, lobe);
    }

    float PdfLocal(SlabSurfaceClosure c, float3 l, float3 v, uint lobe)
    {
        SlabClosureSlab k;
        return k.PdfLocal(SlabTestVeilAsSlab(c), l, v, lobe);
    }

    SlabClosureShape Shape(SlabSurfaceClosure c)
    {
        SlabClosureSlab k;
        return k.Shape(SlabTestVeilAsSlab(c));
    }

    float GuideInverseEss(SlabSurfaceClosure c, float muV)
    {
        SlabClosureSlab k;
        return k.GuideInverseEss(SlabTestVeilAsSlab(c), muV);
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
        c.p2.w = asfloat(record1.x);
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
