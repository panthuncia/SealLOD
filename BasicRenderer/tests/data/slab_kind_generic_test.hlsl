// SlabKindGenericGpuTests: every kind's HLSL through the generated dispatch (slabKinds.hlsli, then the registered kinds'
// MaterialsKinds/slabRegisteredKinds.hlsli for ids 16 and up) for one case. Layout mirrors KindCase in SlabKindGenericGpuTests.cpp.

StructuredBuffer<float2> ggxTable : register(t1);
StructuredBuffer<float> fonTable : register(t2);
StructuredBuffer<float4> averageTable : register(t3);
StructuredBuffer<float4> fuzzTable : register(t4);
#define SLAB_TABLE_GGX(i) ggxTable[i]
#define SLAB_TABLE_FUZZ(i) fuzzTable[i]
#define SLAB_TABLE_FON(i) fonTable[i]
#define SLAB_TABLE_AVERAGE(i) averageTable[i]

#include "MaterialsShaders/include/slabSurface.hlsli"

struct KindCase
{
    uint4 header;        // category (0 closure, 1 cover, 2 variant, 3 extension closure from a Slab base), kind, lobe; 3: parameter count
    float4 p0;
    float4 p1;
    float4 p2;
    float4 l;            // closure: the light; variant: the half vector h; w: the variant's alpha
    float4 v;            // closure: the view; w: a cover's mu
    float4 u;            // the sample point (xy); category 3: the record's parameters
    float4 belowDiffuse; // a cover's interreflection inputs
    float4 belowSpecular;
    uint4 record;        // category 3: the extension kind's record (CPU EncodeRecord; the GPU encodes its own from u)
    float4 normalWeight; // category 3: the base's normal and weight
    int4 cover;          // category 3: the base's cover
};

#include "slab_gpu_test_count.hlsli"
StructuredBuffer<KindCase> cases : register(t0);
RWStructuredBuffer<float4> results : register(u0);

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const uint count = SLAB_GPU_TEST_CASE_COUNT(KindCase);
    if (id.x >= count)
    {
        return;
    }
    const KindCase k = cases[id.x];
    const uint base = id.x * 10u;
    [unroll]
    for (uint i = 0; i < 10u; ++i)
    {
        results[base + i] = 0.0f.xxxx;
    }
    if (k.header.x == 0u)
    {
        SlabSurfaceClosure c;
        c.kind = k.header.y;
        c.p0 = k.p0;
        c.p1 = k.p1;
        c.p2 = k.p2;
        c.normal = float3(0.0f, 0.0f, 1.0f);
        c.weight = 1.0f;
        c.cover = SLAB_SURFACE_NO_COVER;
        const uint lobe = k.header.z;
        const float3 l = k.l.xyz;
        const float3 v = k.v.xyz;
        const SlabSurfaceResponse f = SlabClosureKindEvaluateLocal(c, l, v);
        const SlabSurfaceResponse a = SlabClosureKindAlbedo(c, v.z);
        const SlabSurfaceResponse avg = SlabClosureKindAverageAlbedo(c);
        const SlabClosureShape shape = SlabClosureKindShape(c);
        const float3 sampled = SlabClosureKindSampleLocal(c, v, k.u.xy, lobe);
        results[base + 0] = float4(f.diffuse, SlabClosureKindLobeEligible(c, 0u) ? 1.0f : 0.0f);
        results[base + 1] = float4(f.specular, SlabClosureKindLobeEligible(c, 1u) ? 1.0f : 0.0f);
        results[base + 2] = float4(a.diffuse, SlabClosureKindGuideInverseEss(c, v.z));
        results[base + 3] = float4(a.specular, shape.roughness);
        results[base + 4] = float4(avg.diffuse, SlabClosureKindPdfLocal(c, l, v, lobe));
        results[base + 5] = float4(avg.specular, 0.0f);
        results[base + 6] = float4(sampled, SlabClosureKindPdfLocal(c, sampled, v, lobe));
        results[base + 7] = float4(shape.diffuseColor, 0.0f);
        results[base + 8] = float4(shape.specularColor, 0.0f);
    }
    else if (k.header.x == 1u)
    {
        SlabSurfaceCover c = (SlabSurfaceCover)0;
        c.kind = k.header.y;
        c.p0 = k.p0;
        c.p1 = k.p1;
        c.p2 = k.p2;
        c.normal = float3(0.0f, 0.0f, 1.0f);
        c.coverage = 1.0f;
        c.weight = 1.0f;
        c.parent = SLAB_SURFACE_NO_COVER;
        const SlabCoverScale g = SlabCoverKindInterreflection(c, k.belowDiffuse.xyz, k.belowSpecular.xyz);
        results[base + 0] = float4(SlabCoverKindTransmission(c, k.v.w), 0.0f);
        results[base + 1] = float4(g.diffuse, 0.0f);
        results[base + 2] = float4(g.specular, 0.0f);
        results[base + 3] = float4(g.emission, 0.0f);
        results[base + 4] = float4(SlabCoverKindMeanRoundTrip(c), SlabCoverKindRoughness(c));
    }
    else if (k.header.x == 2u)
    {
        SlabSurfaceVariant d;
        d.kind = k.header.y;
        d.p0 = k.p0;
        d.p1 = k.p1;
        d.p2 = k.p2;
        d.closure = 0u;
        results[base + 0] = float4(SlabVariantKindModulation(d, k.l.w, k.l.xyz), 0.0f, 0.0f, 0.0f);
    }
    else
    {
        SlabSurfaceClosure b;
        b.kind = SLAB_CLOSURE_KIND_SLAB;
        b.p0 = k.p0;
        b.p1 = k.p1;
        b.p2 = k.p2;
        b.normal = k.normalWeight.xyz;
        b.weight = k.normalWeight.w;
        b.cover = k.cover.x;
        // The record round trip: the kind's GPU EncodeRecord of the parameters, then FromBase with that record.
        const uint4 record = SlabExtensionEncodeRecord(k.header.y, k.u, k.header.z);
        const SlabSurfaceClosure c = SlabExtensionClosureFromBase(k.header.y, b, record);
        results[base + 0] = c.p0;
        results[base + 1] = c.p1;
        results[base + 2] = c.p2;
        results[base + 3] = float4(c.normal, c.weight);
        results[base + 4] = float4(float(c.kind), float(c.cover), 0.0f, 0.0f);
        results[base + 5] = asfloat(record);
    }
}
