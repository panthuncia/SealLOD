// SlabSurfaceGpuTests: every slabSurface.hlsli entry point for one surface, light, view and sample point. Layout mirrors
// SurfaceCase in SlabSurfaceGpuTests.cpp.

StructuredBuffer<float2> ggxTable : register(t1);
StructuredBuffer<float> fonTable : register(t2);
StructuredBuffer<float4> averageTable : register(t3);
StructuredBuffer<float4> fuzzTable : register(t4);
#define SLAB_TABLE_GGX(i) ggxTable[i]
#define SLAB_TABLE_FUZZ(i) fuzzTable[i]
#define SLAB_TABLE_FON(i) fonTable[i]
#define SLAB_TABLE_AVERAGE(i) averageTable[i]

#include "MaterialsShaders/include/slabSurface.hlsli"

struct SurfaceCase
{
    float4 l;
    float4 v;
    float4 u;
    int4 header; // closureCount, coverCount, emissionCover
    float4 closureData[SLAB_SURFACE_MAX_CLOSURES * 5]; // p0 p1 p2 (normal, weight) (kind, cover)
    float4 coverData[SLAB_SURFACE_MAX_COVERS * 5];     // p0 p1 p2 (normal, coverage) (kind, weight, parent)
    float4 extensionData[4];                           // p0 p1 p2 (kind, closure, count, strength)
    float4 emission;
};

#include "slab_gpu_test_count.hlsli"
StructuredBuffer<SurfaceCase> cases : register(t0);
// Per case: evaluate diffuse, evaluate specular, albedo diffuse, albedo specular, (sample l, pdf),
// (sample value, lobe + 16 valid), (emission, pdf(L, V)), (guide importance(L, V), guide importance(sample l, V), the
// extension's modulation at (L, V)).
RWStructuredBuffer<float4> results : register(u0);

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const uint count = SLAB_GPU_TEST_CASE_COUNT(SurfaceCase);
    if (id.x >= count)
    {
        return;
    }
    const SurfaceCase c = cases[id.x];
    SlabSurface s;
    s.closureCount = uint(c.header.x);
    s.coverCount = uint(c.header.y);
    s.emissionCover = c.header.z;
    s.emission = c.emission.rgb;
    [unroll]
    for (uint i = 0; i < SLAB_SURFACE_MAX_CLOSURES; ++i)
    {
        s.closures[i].p0 = c.closureData[i * 5 + 0];
        s.closures[i].p1 = c.closureData[i * 5 + 1];
        s.closures[i].p2 = c.closureData[i * 5 + 2];
        s.closures[i].normal = c.closureData[i * 5 + 3].xyz;
        s.closures[i].weight = c.closureData[i * 5 + 3].w;
        s.closures[i].kind = uint(c.closureData[i * 5 + 4].x);
        s.closures[i].cover = int(c.closureData[i * 5 + 4].y);
    }
    [unroll]
    for (uint k = 0; k < SLAB_SURFACE_MAX_COVERS; ++k)
    {
        s.covers[k].p0 = c.coverData[k * 5 + 0];
        s.covers[k].p1 = c.coverData[k * 5 + 1];
        s.covers[k].p2 = c.coverData[k * 5 + 2];
        s.covers[k].normal = c.coverData[k * 5 + 3].xyz;
        s.covers[k].coverage = c.coverData[k * 5 + 3].w;
        s.covers[k].kind = uint(c.coverData[k * 5 + 4].x);
        s.covers[k].weight = c.coverData[k * 5 + 4].y;
        s.covers[k].parent = int(c.coverData[k * 5 + 4].z);
    }
    s.extensions[0].p0 = c.extensionData[0];
    s.extensions[0].p1 = c.extensionData[1];
    s.extensions[0].p2 = c.extensionData[2];
    s.extensions[0].kind = uint(c.extensionData[3].x);
    s.extensions[0].closure = uint(c.extensionData[3].y);
    s.extensions[0].strength = c.extensionData[3].w;
    s.extensionCount = uint(c.extensionData[3].z);
    SlabSurfaceResolveCovers(s);
    const float3 l = c.l.xyz;
    const float3 v = c.v.xyz;
    const SlabSurfaceResponse f = SlabSurfaceEvaluate(s, l, v);
    const SlabSurfaceResponse a = SlabSurfaceDirectionalAlbedo(s, v);
    const SlabSurfaceSampleResult sampled = SlabSurfaceSample(s, v, c.u.xyz);
    const SlabSurfaceGuide guide = SlabSurfaceMakeGuide(s, v);
    const uint base = id.x * 8u;
    results[base + 0] = float4(f.diffuse, 0.0f);
    results[base + 1] = float4(f.specular, 0.0f);
    results[base + 2] = float4(a.diffuse, 0.0f);
    results[base + 3] = float4(a.specular, 0.0f);
    results[base + 4] = float4(sampled.l, sampled.pdf);
    results[base + 5] = float4(sampled.value, float(sampled.lobe + (sampled.valid ? 16u : 0u)));
    results[base + 6] = float4(SlabSurfaceEmission(s, v), SlabSurfacePdf(s, l, v));
    // The extension's factor at (L, V) on its closure, alone.
    float modulation = 0.0f;

    if (s.extensionCount != 0u)
    {
        const SlabSurfaceClosure closure = s.closures[s.extensions[0].closure];
        const SlabFrame frame = SlabMakeFrame(closure.normal);
        const float roughness = SlabClosureKindShape(closure).roughness;
        const float3 h = normalize(SlabToLocal(frame, l) + SlabToLocal(frame, v));
        modulation = SlabExtensionKindModulation(s.extensions[0], roughness * roughness, h, frame);

    }
    results[base + 7] = float4(SlabSurfaceGuideImportance(guide, l, v), sampled.valid ? SlabSurfaceGuideImportance(guide, sampled.l, v) : 0.0f, modulation, 0.0f);
}
