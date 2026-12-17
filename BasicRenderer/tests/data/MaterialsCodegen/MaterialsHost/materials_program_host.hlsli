#ifndef MATERIALS_CODEGEN_TEST_HOST_HLSLI
#define MATERIALS_CODEGEN_TEST_HOST_HLSLI

// MaterialsCodegenGpuTests' host (the interface materialProgram.hlsli documents): values from buffers the test fills from the
// same sample the f64 reference reads, and a procedural texture the test's texel fixture evaluates the same way. Layouts mirror
// MaterialsCodegenGpuTests.cpp.

#include "MaterialsShaders/include/materialDynamicRecord.hlsli"

struct MaterialsHostSample
{
    uint index;
};
struct MaterialsHostKernelInput
{
    uint index;
};

StructuredBuffer<uint4> g_constantPool : register(t0);
StructuredBuffer<MaterialBindingSpanEntry> g_spans : register(t1);
// Per point, per input slot: value, ddx, ddy, (present, 0, 0, 0).
StructuredBuffer<float4> g_inputs : register(t3);
// Per matrix slot: four rows.
StructuredBuffer<float4> g_matrices : register(t4);
// Per input slot: a field surface's closure (9 float4, MaterialsCodegenGpuTests.cpp PackClosure).
StructuredBuffer<float4> g_fields : register(t5);
// The per-frame record's rows, then the per-instance record's, each as hosts store them (materialDynamicRecord.hlsli: the
// presence mask, then the data), then a decoy record and the per-instance table (the host finds the record through it).
StructuredBuffer<uint4> g_dynamic : register(t6);
// [0] x: points, y: input slots, z: per-frame record rows, w: per-instance record rows (0: no record).
// [1] the per-instance table's first row in g_dynamic, then the sample's object id (low, high) and program.
StructuredBuffer<uint4> g_params : register(t7);

// Record lists (OP9.2): test.splats' state rows (kListStateRows), then its export (MaterialsCodegenGpuTests.cpp BuildLists). The
// test names the resources TestSplatState and TestSplatRecords; any other resource is absent.
StructuredBuffer<uint4> g_lists : register(t9);
#define OptionalResourceDescriptorIndex(name) MATERIALS_TEST_RESOURCE_##name
#define MATERIALS_TEST_RESOURCE_TestSplatState 0u
#define MATERIALS_TEST_RESOURCE_TestSplatRecords 4u
#define MATERIALS_HOST_LIST_LOADS
#define MATERIALS_HOST_NO_VIEWS // no descriptor heap at cs_6_2: no resource view is served
uint4 MaterialsHostListStateRow(uint stateIndex, uint row)
{
    return g_lists[stateIndex + row];
}
uint4 MaterialsHostListRow(uint exportIndex, uint row)
{
    return g_lists[exportIndex + row];
}

RWStructuredBuffer<float> g_out : register(u0);
static uint g_tapBase = 0xFFFFFFFFu; // where the current point's texture taps go (the kernel sets it)

MaterialsHostSample MaterialsHostFetch(MaterialsHostKernelInput input, MaterialsInstanceRow row, uint requirements)
{
    MaterialsHostSample s;
    s.index = input.index;
    return s;
}

uint4 MaterialsHostLoadConstantRow(uint byteOffset)
{
    return g_constantPool[byteOffset / 16u];
}

MaterialBindingSpanEntry MaterialsHostLoadSpanEntry(uint index)
{
    return g_spans[index];
}

bool MaterialsHostLoadDynamicRow(MaterialsHostSample s, uint constantClass, uint byteOffset, out uint4 row)
{
    const uint4 p = g_params[0];
    row = uint4(0u, 0u, 0u, 0u);
    uint base = 0u;
    const uint rows = constantClass == MATERIALS_CONSTANT_PER_FRAME ? p.z : p.w;
    if (constantClass != MATERIALS_CONSTANT_PER_FRAME)
    {
        const uint4 q = g_params[1];
        base = MaterialsFindInstanceRecord(g_dynamic, q.x, q.yz, q.w);
        if (base == MATERIALS_INSTANCE_RECORD_EMPTY)
        {
            return false;
        }
    }
    const uint r = MaterialsDynamicDataRow(byteOffset);
    if (r >= rows || !MaterialsDynamicSlotPresent(g_dynamic[base], byteOffset))
    {
        return false;
    }
    row = g_dynamic[base + r];
    return true;
}

bool MaterialsHostInput(MaterialsHostSample s, uint source, uint id, uint slot, out float4 value, out float4 ddx, out float4 ddy)
{
    const uint base = (s.index * g_params[0].y + slot) * 4u;
    value = g_inputs[base];
    ddx = g_inputs[base + 1u];
    ddy = g_inputs[base + 2u];
    return g_inputs[base + 3u].x != 0.0f;
}

float4x4 MaterialsHostSpaceMatrix(MaterialsHostSample s, uint id, uint slot)
{
    return float4x4(g_matrices[slot * 4u], g_matrices[slot * 4u + 1u], g_matrices[slot * 4u + 2u], g_matrices[slot * 4u + 3u]);
}

// Address modes in samplerIndex: bits 0-3 u, 4-7 v (0 periodic, 1 clamp, 2 mirror, 3 constant: clamp here, the program tests
// the outside).
float MaterialsTestAddress(float x, uint mode)
{
    if (mode == 1u || mode == 3u)
    {
        return saturate(x);
    }
    if (mode == 2u)
    {
        const float t = x - 2.0f * floor(x / 2.0f);
        return t > 1.0f ? 2.0f - t : t;
    }
    return x - floor(x);
}

// The test texture: smooth and periodic, distinct per file (descriptorIndex is the file's id). MaterialsCodegenGpuTests.cpp
// TestTexel is the same function.
float4 MaterialsTestTexel(uint file, float2 uv)
{
    const float k = frac(float(file) * 0.618034f);
    const float tau = 6.28318530718f;
    return float4(0.5f + 0.35f * sin(tau * (uv.x + k)), 0.5f + 0.35f * cos(tau * (uv.y + 0.5f * k)),
        0.5f + 0.3f * sin(tau * (uv.x + uv.y + 0.25f * k)), 0.6f + 0.3f * cos(tau * (uv.x - uv.y + k)));
}

float4 MaterialsHostSampleRole(MaterialsHostSample s, MaterialBindingSpanEntry entry, uint role, uint sampleId, float2 uv, float2 ddx, float2 ddy)
{
    if (g_tapBase != 0xFFFFFFFFu && sampleId != MATERIALS_SAMPLE_CUSTOM)
    {
        const uint t = g_tapBase + sampleId * 8u;
        g_out[t] = 1.0f;
        g_out[t + 1u] = uv.x;
        g_out[t + 2u] = uv.y;
        g_out[t + 3u] = ddx.x;
        g_out[t + 4u] = ddx.y;
        g_out[t + 5u] = ddy.x;
        g_out[t + 6u] = ddy.y;
    }
    const float2 a = float2(MaterialsTestAddress(uv.x, entry.samplerIndex & 15u), MaterialsTestAddress(uv.y, (entry.samplerIndex >> 4u) & 15u));
    return MaterialsTestTexel(entry.descriptorIndex, a);
}

// Texture handles beyond 2D (W103; materialTextureDims.hlsli): no descriptor heap at cs_6_2, so the host samples them, from the
// test texture (MaterialsCodegenGpuTests.cpp TestTexelDims is the same function): a 2D array of 4 layers, each its own texture;
// a 3D texture and a cube read as smooth functions of the coordinate and of the normalised direction.
#define MATERIALS_HOST_TEXTURE_DIMS
float4 MaterialsHostSampleTexture2DArray(MaterialBindingSpanEntry entry, float2 uv, int layer, float2 ddx, float2 ddy)
{
    return MaterialsTestTexel(entry.descriptorIndex + 101u * uint(clamp(layer, 0, 3)), uv);
}
float4 MaterialsHostSampleTexture3D(MaterialBindingSpanEntry entry, float3 uvw, float3 ddx, float3 ddy)
{
    return MaterialsTestTexel(entry.descriptorIndex, float2(uvw.x + 0.5f * uvw.z, uvw.y - 0.25f * uvw.z));
}
float4 MaterialsHostSampleTextureCube(MaterialBindingSpanEntry entry, float3 direction, float3 ddx, float3 ddy)
{
    const float3 d = normalize(direction);
    return MaterialsTestTexel(entry.descriptorIndex, float2(0.5f * d.x + 0.25f * d.z, 0.5f * d.y - 0.125f * d.z));
}

bool MaterialsHostFieldSurface(MaterialsHostSample s, uint id, uint slot, out MaterialsClosure c)
{
    const uint b = slot * 9u;
    const float4 h = g_fields[b];
    c = MaterialsDefaultClosure();
    c.kind = asuint(h.x);
    c.flags = asuint(h.y);
    c.normal = g_fields[b + 1u].xyz;
    c.diffuseAlbedo = g_fields[b + 2u].xyz;
    c.f0 = g_fields[b + 3u].xyz;
    c.f90 = g_fields[b + 4u].xyz;
    c.roughness = g_fields[b + 5u].x;
    c.diffuseRoughness = g_fields[b + 5u].y;
    c.mediumDistance = g_fields[b + 5u].z;
    c.emission = g_fields[b + 6u].xyz;
    c.mediumTransmittance = g_fields[b + 7u].xyz;
    c.glint = g_fields[b + 8u];
    return h.z != 0.0f;
}

#endif
