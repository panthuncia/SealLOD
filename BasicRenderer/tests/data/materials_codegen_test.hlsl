// MaterialsCodegenGpuTests: runs one generated material program (MATERIAL_PROGRAM_FILE, namespace MATERIAL_PROGRAM) at each
// test point through the kernel skeleton and writes every slice's result. The record layout mirrors
// MaterialsCodegenGpuTests.cpp (RecordLayout): header, displacement, blends, closures, merges, splits, texture taps.

StructuredBuffer<float4> fuzzTable : register(t8);
// t9 is the host's g_lists. The fit tables: a parameter fold merges in the program (materialFold.hlsli, OP9.3).
StructuredBuffer<float2> ggxTable : register(t10);
StructuredBuffer<float> fonTable : register(t11);
StructuredBuffer<float2> averageTable : register(t12);
#define SLAB_TABLE_GGX(i) ggxTable[i]
#define SLAB_TABLE_FON(i) fonTable[i]
#define SLAB_TABLE_AVERAGE(i) averageTable[i]
#define SLAB_TABLE_FUZZ(i) (fuzzTable[i])

// The test's program host (data/MaterialsCodegen/MaterialsHost/materials_program_host.hlsli).
#define MATERIALS_PROGRAM_HOST_FILE "MaterialsHost/materials_program_host.hlsli"
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIAL_PROGRAM_FILE
#include "MaterialsShaders/include/materialKernel.hlsli"

StructuredBuffer<MaterialsInstanceRow> g_rows : register(t2);

#define CLOSURE_FLOATS 36u

void WriteClosure(uint at, MaterialsClosure c)
{
    g_out[at + 0u] = asfloat(c.kind);
    g_out[at + 1u] = asfloat(c.flags);
    g_out[at + 2u] = c.weight;
    g_out[at + 3u] = c.crossing;
    g_out[at + 4u] = c.normal.x;
    g_out[at + 5u] = c.normal.y;
    g_out[at + 6u] = c.normal.z;
    g_out[at + 7u] = c.diffuseAlbedo.x;
    g_out[at + 8u] = c.diffuseAlbedo.y;
    g_out[at + 9u] = c.diffuseAlbedo.z;
    g_out[at + 10u] = c.f0.x;
    g_out[at + 11u] = c.f0.y;
    g_out[at + 12u] = c.f0.z;
    g_out[at + 13u] = c.f90.x;
    g_out[at + 14u] = c.f90.y;
    g_out[at + 15u] = c.f90.z;
    g_out[at + 16u] = c.roughness;
    g_out[at + 17u] = c.diffuseRoughness;
    g_out[at + 18u] = c.emission.x;
    g_out[at + 19u] = c.emission.y;
    g_out[at + 20u] = c.emission.z;
    g_out[at + 21u] = c.mediumTransmittance.x;
    g_out[at + 22u] = c.mediumTransmittance.y;
    g_out[at + 23u] = c.mediumTransmittance.z;
    g_out[at + 24u] = c.mediumDistance;
    g_out[at + 25u] = c.glint.x;
    g_out[at + 26u] = c.glint.y;
    g_out[at + 27u] = c.glint.z;
    g_out[at + 28u] = c.glint.w;
    g_out[at + 29u] = c.record.x;
    g_out[at + 30u] = c.record.y;
    g_out[at + 31u] = c.record.z;
    g_out[at + 32u] = c.record.w;
}

[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const uint pointIndex = id.x;
    const uint taps = MATERIAL_PROGRAM::kSampleCount;
    const uint stride = 12u + 4u * MATERIAL_PROGRAM::kBlendCount + CLOSURE_FLOATS * MATERIAL_PROGRAM::kClosureCount +
        (CLOSURE_FLOATS + 1u) * MATERIAL_PROGRAM::kMergeCount + MATERIAL_PROGRAM::kSplitCount + 8u * taps;
    const uint base = pointIndex * stride;
    const MaterialsInstanceRow row = g_rows[0];
    MaterialsHostKernelInput input;
    input.index = pointIndex;
    g_tapBase = base + stride - 8u * taps;
    for (uint t = 0u; t < 8u * taps; ++t)
    {
        g_out[g_tapBase + t] = 0.0f;
    }

    MATERIAL_PROGRAM::Surface surface = MaterialsEvaluateKernel(input, row);
    g_tapBase = 0xFFFFFFFFu; // the other slices sample the same coordinates; the surface's taps are the ones compared

    const MaterialsHostSample s = MaterialsHostFetch(input, row, MATERIAL_PROGRAM::kRequirements);
    g_out[base + 0u] = MATERIAL_PROGRAM::EvaluateCoverage(s, row);
    g_out[base + 1u] = MATERIAL_PROGRAM::EvaluateAlphaCutoff(s, row);
    g_out[base + 2u] = MATERIAL_PROGRAM::EvaluateOcclusion(s, row);
    g_out[base + 3u] = surface.coverage;
    g_out[base + 4u] = surface.occupied.x;
    g_out[base + 5u] = surface.occupied.y;
    g_out[base + 6u] = surface.occupied.z;
    g_out[base + 7u] = surface.occlusion;
    const float4 d = MATERIAL_PROGRAM::EvaluateDisplacement(s, row);
    g_out[base + 8u] = d.x;
    g_out[base + 9u] = d.y;
    g_out[base + 10u] = d.z;
    g_out[base + 11u] = d.w;
    uint at = base + 12u;
    for (uint b = 0u; b < MATERIAL_PROGRAM::kBlendCount; ++b)
    {
        const float4 v = MATERIAL_PROGRAM::EvaluateBlend(s, row, b);
        g_out[at + 0u] = v.x;
        g_out[at + 1u] = v.y;
        g_out[at + 2u] = v.z;
        g_out[at + 3u] = v.w;
        at += 4u;
    }
    if (MATERIAL_PROGRAM::kMergeCount == 0u)
    {
        // With merges the test does them, and compares before the Layers' blur (ReferenceInputs::layerRoughening).
        MATERIAL_PROGRAM::RoughenSurface(surface);
    }
    for (uint c = 0u; c < MATERIAL_PROGRAM::kClosureCount; ++c)
    {
        WriteClosure(at, surface.closures[c]);
        at += CLOSURE_FLOATS;
    }
    for (uint m = 0u; m < MATERIAL_PROGRAM::kMergeCount; ++m)
    {
        WriteClosure(at, surface.mergeSources[m]);
        g_out[at + CLOSURE_FLOATS] = surface.mergeWeights[m];
        at += CLOSURE_FLOATS + 1u;
    }
    for (uint k = 0u; k < MATERIAL_PROGRAM::kSplitCount; ++k)
    {
        g_out[at + k] = surface.splitWeights[k];
    }
}
