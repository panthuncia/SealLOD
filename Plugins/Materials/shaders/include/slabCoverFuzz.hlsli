#ifndef SLAB_COVER_FUZZ_HLSLI
#define SLAB_COVER_FUZZ_HLSLI

// The Fuzz cover kind (SLAB_COVER_KIND_FUZZ): what the fuzz layer does to everything beneath it. The fibres reflect R(mu)
// of what crosses them (coloured: the fuzz closure) and pass the rest untinted, tau(mu) = 1 - R(mu). From below, light that
// meets the layer again returns color E_avg of it downward and escapes 1 - E_avg; the interreflection sums those passes so a
// white Lambertian under a white fuzz returns all that entered. CPU twin: SlabCore SlabKinds.cpp FuzzCoverKindModel, which
// derives it. Included by slabKinds.hlsli; needs slabSurface.hlsli's types and helpers.
//
// Payload: p0 = (color, fuzz roughness), p1 and p2 unused; coverage is the fuzz weight.

SlabSurfaceCover SlabMakeFuzzCover(float3 color, float roughness, float3 normal, float coverage, float weight, int parent)
{
    SlabSurfaceCover c;
    c.kind = SLAB_COVER_KIND_FUZZ;
    c.p0 = float4(color, roughness);
    c.p1 = 0.0f.xxxx;
    c.p2 = 0.0f.xxxx;
    c.normal = normal;
    c.coverage = coverage;
    c.weight = weight;
    c.parent = parent;
    c.diffuseScale = 1.0f.xxx;
    c.specularScale = 1.0f.xxx;
    c.emissionScale = 1.0f.xxx;
    return c;
}

struct SlabCoverFuzz : ISlabCoverKind
{
    float3 Transmission(SlabSurfaceCover c, float mu)
    {
        const float4 ltc = SlabLookupFuzz(saturate(c.p0.w), saturate(mu));
        return (ltc.x > SLAB_FUZZ_MIN_AINV ? 1.0f - ltc.z : 1.0f).xxx;
    }

    // R = (a_d + a_s) color E_avg returns down a pass, (a_d + a_s) (1 - E_avg) escapes; the later passes are routed to the
    // lobes as the dielectric cover routes them; emission from below escapes 1 - E_avg a pass, so g_emission = 1 / (1 - R).
    SlabCoverScale Interreflection(SlabSurfaceCover c, float3 belowDiffuse, float3 belowSpecular)
    {
        const float e = saturate(SlabFuzzAverage(saturate(c.p0.w)));
        const float3 ad = saturate(belowDiffuse);
        const float3 aspec = saturate(belowSpecular);
        const float3 below = ad + aspec;
        const float3 r = min(below * saturate(c.p0.rgb) * e, SLAB_COVER_MAX_RETURN);
        const float3 later = r * below * (1.0f - e) / (1.0f - r);
        const float3 toDiffuse = ad / (ad + SLAB_COVER_DIFFUSE_ROUTE);
        SlabCoverScale g;
        g.diffuse = 1.0f + toDiffuse * later / max(ad * (1.0f - e), 1.0e-12f);
        g.specular = 1.0f + (1.0f - toDiffuse) * later / max(aspec * (1.0f - e), 1.0e-12f);
        g.emission = 1.0f / (1.0f - r);
        return g;
    }

    float Roughness(SlabSurfaceCover c)
    {
        return 1.0f;
    }

    float3 MeanRoundTrip(SlabSurfaceCover c)
    {
        const float e = saturate(SlabFuzzAverage(saturate(c.p0.w)));
        return ((1.0f - e) * (1.0f - e)).xxx;
    }
};

#endif // SLAB_COVER_FUZZ_HLSLI
