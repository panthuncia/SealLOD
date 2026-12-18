#ifndef EXAMPLE_KINDS_EXTERNAL_DIFFUSE_HLSLI
#define EXAMPLE_KINDS_EXTERNAL_DIFFUSE_HLSLI

// EXTERNAL_DIFFUSE (SLAB_CLOSURE_KIND_EXTERNAL_DIFFUSE): the Fujii Oren-Nayar diffuse lobe, a closure kind registered from
// outside the materials module (P5b.5). CPU twin and formulas: include/ExampleMaterialKinds/ExternalDiffuse.h. Included by the
// registered kinds' dispatch (MaterialsKinds/slabRegisteredKinds.hlsli) after slabSurface.hlsli's types and helpers.
//
// Payload: p0 = (rho, sigma), p1 and p2 unused. Record (FromBase): x = asuint(sigma), yzw = asuint(tint).

#define EXTERNAL_DIFFUSE_C1 (0.5f - 2.0f / (3.0f * SLAB_PI))
#define EXTERNAL_DIFFUSE_C2 (2.0f / 3.0f - 28.0f / (15.0f * SLAB_PI))

float ExternalDiffuseEnergyScale(float sigma)
{
    return 1.0f / (1.0f + EXTERNAL_DIFFUSE_C1 * sigma);
}

// G(mu) of E_FON, (Si / mu)(1 - Si^3) written without cancellation at grazing mu (as the CPU twin).
float ExternalDiffuseAlbedoG(float mu)
{
    mu = clamp(mu, 1.0e-6f, 1.0f);
    const float si = sqrt(max(0.0f, 1.0f - mu * mu));
    return si * (acos(mu) - si * mu) + (2.0f / 3.0f) * (si * mu * (1.0f + si + si * si) / (1.0f + si) - si);
}

SlabSurfaceClosure SlabMakeExternalDiffuseClosure(float3 albedo, float sigma, float3 normal, float weight, int cover)
{
    SlabSurfaceClosure c;
    c.kind = SLAB_CLOSURE_KIND_EXTERNAL_DIFFUSE;
    c.p0 = float4(albedo, sigma);
    c.p1 = 0.0f.xxxx;
    c.p2 = 0.0f.xxxx;
    c.normal = normal;
    c.weight = weight;
    c.cover = cover;
    return c;
}

struct SlabClosureExternalDiffuse : ISlabClosureKind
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
        const float sigma = saturate(c.p0.w);
        const float s = dot(l, v) - l.z * v.z;
        const float sOverT = s > 0.0f ? s / max(l.z, v.z) : s;
        r.diffuse = saturate(c.p0.rgb) * (SLAB_INV_PI * ExternalDiffuseEnergyScale(sigma) * (1.0f + sigma * sOverT));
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
        const float sigma = saturate(c.p0.w);
        const float a = ExternalDiffuseEnergyScale(sigma);
        r.diffuse = saturate(c.p0.rgb) * (a + sigma * a * ExternalDiffuseAlbedoG(muV) * SLAB_INV_PI);
        return r;
    }

    SlabSurfaceResponse AverageAlbedo(SlabSurfaceClosure c)
    {
        const float sigma = saturate(c.p0.w);
        SlabSurfaceResponse a;
        a.diffuse = saturate(c.p0.rgb) * (ExternalDiffuseEnergyScale(sigma) * (1.0f + EXTERNAL_DIFFUSE_C2 * sigma));
        a.specular = 0.0f.xxx;
        a.transmission = 0.0f.xxx;
        return a;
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

    // The record of the material's parameters (ExternalDiffuseKindModel::EncodeRecord): sigma (0.5 when absent), then the
    // tint's r, g, b (1 when absent; one value is grey), each clamped to [0, 1]. A 4-word record: record1 is zero.
    void EncodeRecord(float4 parameters, float4 parameters1, uint count, out uint4 record0, out uint4 record1)
    {
        const float sigma = count > 0u ? saturate(parameters.x) : 0.5f;
        float3 tint = 1.0f.xxx;
        if (count == 2u)
        {
            tint = saturate(parameters.y).xxx;
        }
        else
        {
            tint.x = count > 1u ? saturate(parameters.y) : 1.0f;
            tint.y = count > 2u ? saturate(parameters.z) : 1.0f;
            tint.z = count > 3u ? saturate(parameters.w) : 1.0f;
        }
        record0 = uint4(asuint(sigma), asuint(tint));
        record1 = uint4(0u, 0u, 0u, 0u);
    }

    // A Slab closure turned into this kind (the base's diffuse albedo, p0.rgb, times the record's tint).
    SlabSurfaceClosure FromBase(SlabSurfaceClosure base, uint4 record0, uint4 record1)
    {
        return SlabMakeExternalDiffuseClosure(base.p0.rgb * asfloat(record0.yzw), asfloat(record0.x), base.normal, base.weight, base.cover);
    }
};

#endif // EXAMPLE_KINDS_EXTERNAL_DIFFUSE_HLSLI
