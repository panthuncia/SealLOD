#ifndef SLAB_COVER_DIELECTRIC_HLSLI
#define SLAB_COVER_DIELECTRIC_HLSLI

// The Dielectric cover kind (SLAB_COVER_KIND_DIELECTRIC): a clear or tinted dielectric interface, P3.5's cover summary. CPU
// twin: SlabCore SlabKinds.cpp DielectricCoverKindModel. Included by slabKinds.hlsli; needs slabSurface.hlsli's types and
// helpers.
//
// Payload: p0 = (transmittance T(1), perceptual roughness), p1 = (F0, darkening), p2 = (F90, unused). Darkening is OpenPBR's
// coat_darkening: the interreflection's scale on what lies beneath is lerp(1, scale, darkening), 1 the physical darkening
// (OpenPBR 1.1 eq. 71: mix(1, Delta, coat_darkening); the coat's weight is the cover's coverage). The IOR is the one whose
// normal-incidence Fresnel is mean(F0).

SlabSurfaceCover SlabMakeDielectricCover(float3 transmittance, float roughness, float3 f0, float3 f90, float3 normal, float coverage, float weight,
    float darkening)
{
    SlabSurfaceCover c;
    c.kind = SLAB_COVER_KIND_DIELECTRIC;
    c.p0 = float4(transmittance, roughness);
    c.p1 = float4(f0, saturate(darkening));
    c.p2 = float4(f90, 0.0f);
    c.normal = normal;
    c.coverage = coverage;
    c.weight = weight;
    c.parent = SLAB_SURFACE_NO_COVER;
    c.diffuseScale = 1.0f.xxx;
    c.specularScale = 1.0f.xxx;
    c.emissionScale = 1.0f.xxx;
    return c;
}

float SlabCoverDielectricIor(SlabSurfaceCover c)
{
    return SlabF0ToIorCapped((c.p1.x + c.p1.y + c.p1.z) / 3.0f);
}

struct SlabCoverDielectric : ISlabCoverKind
{
    // tau(mu) = (1 - E_c(mu)) T(1)^(1 / mu_inside).
    float3 Transmission(SlabSurfaceCover c, float mu)
    {
        const float m = clamp(mu, 1.0e-6f, 1.0f);
        SlabClosure top;
        top.diffuseAlbedo = 0.0f.xxx;
        top.f0 = saturate(c.p1.rgb);
        top.f90 = saturate(c.p2.rgb);
        top.alpha = SlabRoughnessToAlpha(c.p0.w);
        top.diffuseRoughness = 0.0f;
        const float3 reflected = SlabSpecularAlbedo(top, SlabLookupGgx(c.p0.w, m), SlabLookupGgxAverage(c.p0.w));
        const float ior = SlabCoverDielectricIor(c);
        const float inside = max(sqrt(max(0.0f, 1.0f - (1.0f - m * m) / (ior * ior))), 1.0e-6f);
        return saturate(1.0f - reflected) * pow(saturate(c.p0.rgb), 1.0f / inside);
    }

    SlabCoverScale Interreflection(SlabSurfaceCover c, float3 belowDiffuse, float3 belowSpecular)
    {
        SlabCoverScale g;
        SlabCoverInterreflection(saturate(SlabSpecularAverage(saturate(c.p1.rgb), saturate(c.p2.rgb), c.p0.w)), SlabCoverDielectricIor(c), c.p0.rgb,
            belowDiffuse, belowSpecular, g.diffuse, g.specular, g.emission);
        const float darkening = saturate(c.p1.w);
        g.diffuse = lerp(1.0f.xxx, g.diffuse, darkening);
        g.specular = lerp(1.0f.xxx, g.specular, darkening);
        return g;
    }

    float Roughness(SlabSurfaceCover c)
    {
        return c.p0.w;
    }

    // One crossing each way at the mean: (1 - E_avg) T(1)^2, as SlabCompose's deeper covers.
    float3 MeanRoundTrip(SlabSurfaceCover c)
    {
        const float3 t2 = saturate(c.p0.rgb) * saturate(c.p0.rgb);
        const float3 crossing = (1.0f - saturate(SlabSpecularAverage(saturate(c.p1.rgb), saturate(c.p2.rgb), c.p0.w))) * t2;
        return crossing * crossing;
    }
};

#endif // SLAB_COVER_DIELECTRIC_HLSLI
