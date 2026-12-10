// SlabComposeGpuTests: composes each case's surface with slabCompose.hlsli and evaluates it for the case's light and view.
// Layout mirrors ComposeCase in SlabComposeGpuTests.cpp. Tables are SlabCore's quadratures (slabTables.hlsli). Compiled
// once without SLAB_TEMPLATE (the general composer) and once per template (slabTemplates.hlsli); the case layout is the
// same for all, sized for the largest.

StructuredBuffer<float2> ggxTable : register(t1);
StructuredBuffer<float> fonTable : register(t2);
StructuredBuffer<float4> averageTable : register(t3);
StructuredBuffer<float4> fuzzTable : register(t4);
#define SLAB_TABLE_GGX(i) ggxTable[i]
#define SLAB_TABLE_FON(i) fonTable[i]
#define SLAB_TABLE_AVERAGE(i) averageTable[i]
#define SLAB_TABLE_FUZZ(i) fuzzTable[i]

#include "MaterialsShaders/include/slabTemplates.hlsli"

#define CASE_NODES 10
#define CASE_SLABS 4

struct ComposeCase
{
    float4 l;                 // xyz
    float4 v;                 // xyz
    uint4 header;             // x: root
    uint4 nodeIndices[CASE_NODES]; // kind, a, b, slab
    float4 nodeValues[CASE_NODES]; // weight, thickness
    float4 slabData[CASE_SLABS * 5];
};

#include "slab_gpu_test_count.hlsli"
StructuredBuffer<ComposeCase> cases : register(t0);
RWStructuredBuffer<float4> results : register(u0); // per case: BSDF, then (emission, coverage)

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const uint count = SLAB_GPU_TEST_CASE_COUNT(ComposeCase);
    if (id.x >= count)
    {
        return;
    }
    const ComposeCase c = cases[id.x];
    SlabNode nodes[SLAB_MAX_NODES];
    [unroll]
    for (uint n = 0; n < SLAB_MAX_NODES; ++n)
    {
        nodes[n].kind = c.nodeIndices[n].x;
        nodes[n].a = c.nodeIndices[n].y;
        nodes[n].b = c.nodeIndices[n].z;
        nodes[n].slab = c.nodeIndices[n].w;
        nodes[n].weight = c.nodeValues[n].x;
        nodes[n].thickness = c.nodeValues[n].y;
    }
    SlabInputs slabs[SLAB_MAX_SLABS];
    [unroll]
    for (uint s = 0; s < SLAB_MAX_SLABS; ++s)
    {
        const float4 d0 = c.slabData[s * 5 + 0];
        const float4 d1 = c.slabData[s * 5 + 1];
        const float4 d2 = c.slabData[s * 5 + 2];
        const float4 d3 = c.slabData[s * 5 + 3];
        const float4 d4 = c.slabData[s * 5 + 4];
        slabs[s].diffuseAlbedo = d0.rgb;
        slabs[s].roughness = d0.a;
        slabs[s].f0 = d1.rgb;
        slabs[s].diffuseRoughness = d1.a;
        slabs[s].f90 = d2.rgb;
        slabs[s].hasMedium = d2.a > 0.5f ? 1u : 0u;
        slabs[s].emission = d3.rgb;
        slabs[s].mediumDistance = d3.a;
        slabs[s].mediumTransmittance = d4.rgb;
    }
    const SlabComposed composed = SlabCompose(nodes, c.header.x, slabs);
    results[id.x * 2 + 0] = float4(SlabComposedEvaluate(composed, slabs, c.l.xyz, c.v.xyz), 0.0f);
    results[id.x * 2 + 1] = float4(SlabComposedEmission(composed, slabs, c.v.z), composed.coverage);
}
