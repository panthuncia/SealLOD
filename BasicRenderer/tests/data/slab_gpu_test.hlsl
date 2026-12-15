// SlabGpuTests: evaluates slabClosureEval.hlsli for each case the test uploads. Layout mirrors SlabGpuCase in SlabGpuTests.cpp.
#include "MaterialsShaders/include/slabClosureEval.hlsli"

struct SlabGpuCase
{
    float4 diffuseAlbedoAlpha;  // rgb, alpha
    float4 f0Sigma;             // rgb, diffuse roughness
    float4 f90;                 // rgb, unused
    float4 l;                   // xyz
    float4 v;                   // xyz
    float4 ggx;                 // a(v), b(v), a(l), b(l)
    float4 specularAverage;     // rgb, 1 - Ess_avg
    float4 fon;                 // fon(v), fon(l), fon average
};

#include "slab_gpu_test_count.hlsli"
StructuredBuffer<SlabGpuCase> cases : register(t0);
RWStructuredBuffer<float4> results : register(u0);

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const uint count = SLAB_GPU_TEST_CASE_COUNT(SlabGpuCase);
    if (id.x >= count)
    {
        return;
    }
    const SlabGpuCase c = cases[id.x];
    SlabClosure closure;
    closure.diffuseAlbedo = c.diffuseAlbedoAlpha.rgb;
    closure.alpha = c.diffuseAlbedoAlpha.a;
    closure.f0 = c.f0Sigma.rgb;
    closure.diffuseRoughness = c.f0Sigma.a;
    closure.f90 = c.f90.rgb;
    SlabClosureTerms terms;
    terms.ggxV.a = c.ggx.x;
    terms.ggxV.b = c.ggx.y;
    terms.ggxL.a = c.ggx.z;
    terms.ggxL.b = c.ggx.w;
    terms.ggxV.complement = (1.0f - c.ggx.x) - c.ggx.y;
    terms.ggxL.complement = (1.0f - c.ggx.z) - c.ggx.w;
    terms.ggxAverage.a = 1.0f - c.specularAverage.w; // the split's sum and complement are all the closure reads
    terms.ggxAverage.b = 0.0f;
    terms.ggxAverage.complement = c.specularAverage.w;
    terms.specularAverage = c.specularAverage.rgb;
    terms.fonV = c.fon.x;
    terms.fonL = c.fon.y;
    terms.fonAverage = c.fon.z;
    results[id.x] = float4(SlabEvaluate(closure, terms, c.l.xyz, c.v.xyz), 0.0f);
}
