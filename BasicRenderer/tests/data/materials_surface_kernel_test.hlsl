// MaterialsSurfaceGpuTests' kernel part: one generated program (MATERIAL_PROGRAM_FILE, namespace MATERIAL_PROGRAM) through
// materialKernel.hlsli's fitted kernel. Compiled per
// fixture program for a compile check and the instruction count; the host is MaterialsCodegenGpuTests'.

StructuredBuffer<float4> fuzzTable : register(t8);
StructuredBuffer<float2> ggxTable : register(t9);
StructuredBuffer<float> fonTable : register(t10);
StructuredBuffer<float2> averageTable : register(t11);
#define SLAB_TABLE_GGX(i) ggxTable[i]
#define SLAB_TABLE_FON(i) fonTable[i]
#define SLAB_TABLE_AVERAGE(i) averageTable[i]
#define SLAB_TABLE_FUZZ(i) fuzzTable[i]

// The test's program host (data/MaterialsCodegen/MaterialsHost/materials_program_host.hlsli).
#define MATERIALS_PROGRAM_HOST_FILE "MaterialsHost/materials_program_host.hlsli"
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIAL_PROGRAM_FILE
#include "MaterialsShaders/include/materialKernel.hlsli"

StructuredBuffer<MaterialsInstanceRow> g_rows : register(t2);


[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    MaterialsHostKernelInput input;
    input.index = id.x;
    const MaterialsForm f = MaterialsEvaluateFittedKernel(input, g_rows[0], float3(0.0f, 0.0f, 1.0f), MATERIAL_PROGRAM::kFitPresetCount);
    const uint base = id.x * 64u;
    g_out[base] = (float)f.closureCount;
    g_out[base + 1u] = (float)f.root;
    g_out[base + 2u] = f.emission.x;
    [unroll]
    for (uint n = 0; n < MATERIALS_FORM_MAX_NODES && n < 16u; ++n)
    {
        g_out[base + 3u + n] = f.alive[n] ? f.weight[n] : -1.0f;
    }
    [unroll]
    for (uint i = 0; i < MATERIALS_FORM_MAX_CLOSURES && i < 8u; ++i)
    {
        g_out[base + 20u + i * 4u] = f.closures[i].roughness;
        g_out[base + 21u + i * 4u] = f.closures[i].f0.x;
        g_out[base + 22u + i * 4u] = f.closures[i].diffuseAlbedo.x;
        g_out[base + 23u + i * 4u] = asfloat(f.closures[i].flags);
    }
}
