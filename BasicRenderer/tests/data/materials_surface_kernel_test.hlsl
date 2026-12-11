// MaterialsSurfaceGpuTests' kernel part: one generated program (MATERIAL_PROGRAM_FILE, namespace MATERIAL_PROGRAM) through
// materialKernel.hlsli's fitted kernel, with MATERIALS_KERNEL_COMPOSE optional (a synthetic overlay source). Compiled per
// fixture program for a compile check and the instruction count; the host is MaterialsCodegenGpuTests'.

StructuredBuffer<float4> fuzzTable : register(t8);
StructuredBuffer<float2> ggxTable : register(t9);
StructuredBuffer<float> fonTable : register(t10);
StructuredBuffer<float4> averageTable : register(t11);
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

#if MATERIALS_KERNEL_COMPOSE
// The synthetic source: one dielectric slab ("wet", MixOver) or one fuzz ("moss", LayerOver), by the sample's index.
bool MaterialsHostOverlaySource(MaterialsHostKernelInput input, MaterialsInstanceRow row, out MaterialsKernelOverlay o)
{
    const bool fuzz = (input.index & 1u) != 0u;
    MaterialsClosure c = MaterialsDefaultClosure();
    c.kind = fuzz ? 1u : 0u;
    c.weight = 1.0f;
    c.diffuseAlbedo = fuzz ? float3(0.6f, 0.5f, 0.4f) : float3(0.3f, 0.32f, 0.35f);
    c.roughness = fuzz ? 0.6f : 0.25f;
    o.source = MaterialsFormEmpty();
    o.source.closures[0] = c;
    o.source.weight[0] = 1.0f;
    o.source.alive[0] = true;
    o.source.closureCount = 1u;
    o.source.nodeCount = 1u;
    o.source.root = 0;
    o.source.coverage = 1.0f;
    o.source.occlusion = 1.0f;
    o.op = fuzz ? MATERIALS_OVERLAY_LAYER_OVER : MATERIALS_OVERLAY_MIX_OVER;
    o.weight = asfloat(g_params[0].x);
    o.thickness = 0.3f;
    o.sourceId = fuzz ? MATERIALS_SURFACE_MOSS_ID : MATERIALS_SURFACE_WET_ID; // FNV-1a 32 of the names (the test defines them)
    return true;
}
#endif

[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    MaterialsHostKernelInput input;
    input.index = id.x;
    const MaterialsForm f = MaterialsEvaluateFittedKernel(input, g_rows[0], float3(0.0f, 0.0f, 1.0f), g_params[0].y);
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
