// Regression_slab7_thin_glass_throughput: one generated program through the two kernels raster's transparent phases run: the fitted tree the
// shade phase reads its throughput from (clodHostShade.hlsli ClodHostSurfaceThrough: the tree's Q and its thin specular
// transmission) and the throughput-only kernel the occupancy and capture phases read (clodHostProgramSurface.hlsli
// ClodHostEvaluateThroughput, ClodHostThroughputThrough). The host is MaterialsCodegenGpuTests'
// with white textures (slab7_thin_glass_host.hlsli).
//
// u0: floats: 0-2 the shade phase's Q, 3 its coverage, 4-6 the capture phase's Q, 7 its coverage.

StructuredBuffer<float4> fuzzTable : register(t8);
StructuredBuffer<float2> ggxTable : register(t9);
StructuredBuffer<float> fonTable : register(t10);
StructuredBuffer<float2> averageTable : register(t11);
#define SLAB_TABLE_GGX(i) ggxTable[i]
#define SLAB_TABLE_FON(i) fonTable[i]
#define SLAB_TABLE_FUZZ(i) fuzzTable[i]

#define MATERIALS_PROGRAM_HOST_FILE "slab7_thin_glass_host.hlsli"
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIAL_PROGRAM_FILE
#include "MaterialsShaders/include/materialKernel.hlsli"

StructuredBuffer<MaterialsInstanceRow> g_rows : register(t2);

#if SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT == 0
#error the generated registered kinds must come first on the include path
#endif

[numthreads(1, 1, 1)]
void CSMain()
{
    MaterialsHostKernelInput input;
    input.index = 0u;
    const float3 v = float3(0.0f, 0.0f, 1.0f); // along the test host's normal

    const MaterialsTree tree = MaterialsTreeFromForm(MaterialsEvaluateFittedKernel(input, g_rows[0], v, MATERIAL_PROGRAM::kFitSurfacePreset));
    const float3 shade = saturate(MaterialsTreeThroughput(tree) + MaterialsTreeSpecularThrough(tree, v));
    const float4 occupiedCoverage = MaterialsEvaluateThroughputKernel(input, g_rows[0], v);
    const float3 capture = saturate(MaterialsThroughput(occupiedCoverage.w, occupiedCoverage.xyz));
    g_out[0] = shade.x;
    g_out[1] = shade.y;
    g_out[2] = shade.z;
    g_out[3] = tree.coverage;
    g_out[4] = capture.x;
    g_out[5] = capture.y;
    g_out[6] = capture.z;
    g_out[7] = occupiedCoverage.w;
}
