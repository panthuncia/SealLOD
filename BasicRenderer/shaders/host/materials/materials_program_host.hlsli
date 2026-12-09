#ifndef HOST_MATERIALS_PROGRAM_HOST_HLSLI
#define HOST_MATERIALS_PROGRAM_HOST_HLSLI

// BasicRenderer's host for generated material programs (the interface MaterialsShaders/include/materialProgram.hlsli documents;
// docs/material/Materials_Program_Bins.md): a sample is a pixel of CLod's visibility buffer, fetched with world derivatives
// (ClodFetchVisSample). The program data lives in buffers BasicRenderer's program table fills
// (Integrations/Materials/Programs/BrMaterialPrograms.h):
//   Materials::Programs::Rows        MaterialsInstanceRow per instance
//   Materials::Programs::Constants   the constant pool, 16 bytes a row
//   Materials::Programs::Spans       MaterialBindingSpanEntry per binding role of an instance
//
// Inputs: positions, normals, the tangent frame, UV sets 0-3 and vertex colour 0, by the FNV-1a 32 id of their name (SlabCore
// GeometricName), with screen gradients for positions and UVs. Time and frame, per-frame and per-instance records, field
// surfaces and glints are not provided yet (the program's defaults apply; a glint closure renders as its smooth lobe).
//
// Textures: a span entry whose descriptorIndex has MATERIALS_PROGRAM_PROCEDURAL_TEXTURE set names a procedural texture (the
// codegen tests' MaterialsTestTexel, by the file id in the low bits; samplerIndex holds the address modes, 4 bits per axis).
// Fixture documents name placeholder files, so in-app fixtures render through it and match the CPU reference. Any other entry
// is a bindless SRV and sampler, sampled with explicit gradients.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/utilities.hlsli"
#include "PerPassRootConstants/visUtilRootConstants.h"
#include "CLodShaders/include/clodFetch.hlsli"
#include "CLodHost/clod_material.hlsli"

#define MATERIALS_PROGRAM_PROCEDURAL_TEXTURE 0x80000000u

struct MaterialsHostSample
{
    ClodGeometrySample geo;
};

struct MaterialsHostKernelInput
{
    ClodGeometrySample geo;
};

MaterialsHostSample MaterialsHostFetch(MaterialsHostKernelInput input, MaterialsInstanceRow row, uint requirements)
{
    MaterialsHostSample s;
    s.geo = input.geo;
    return s;
}

uint4 MaterialsHostLoadConstantRow(uint byteOffset)
{
    StructuredBuffer<uint4> constants = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Constants)];
    return constants[byteOffset / 16u];
}

MaterialBindingSpanEntry MaterialsHostLoadSpanEntry(uint index)
{
    StructuredBuffer<MaterialBindingSpanEntry> spans = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Spans)];
    return spans[index];
}

bool MaterialsHostLoadDynamicRow(MaterialsHostSample s, uint constantClass, uint byteOffset, out uint4 row)
{
    row = uint4(0u, 0u, 0u, 0u);
    return false;
}

// Input name ids (FNV-1a 32, SlabCore HlslInputId).
#define MATERIALS_PROGRAM_INPUT_POBJECT 0xcfb4bbacu
#define MATERIALS_PROGRAM_INPUT_PWORLD 0xc7a83f0du
#define MATERIALS_PROGRAM_INPUT_PMODEL 0xf2f3ab6cu
#define MATERIALS_PROGRAM_INPUT_NOBJECT 0x61739aeeu
#define MATERIALS_PROGRAM_INPUT_NWORLD 0x859528a7u
#define MATERIALS_PROGRAM_INPUT_NMODEL 0xd0059d26u
#define MATERIALS_PROGRAM_INPUT_TWORLD 0xf5af44e9u
#define MATERIALS_PROGRAM_INPUT_BWORLD 0xd3a14353u
#define MATERIALS_PROGRAM_INPUT_UV0 0xf6997b06u
#define MATERIALS_PROGRAM_INPUT_UV1 0xf7997c99u
#define MATERIALS_PROGRAM_INPUT_UV2 0xf49977e0u
#define MATERIALS_PROGRAM_INPUT_UV3 0xf5997973u
#define MATERIALS_PROGRAM_INPUT_COLOR0 0x35f4e9b8u
#define MATERIALS_PROGRAM_MATRIX_OBJECT_TO_WORLD 0xb5953020u
#define MATERIALS_PROGRAM_MATRIX_MODEL_TO_WORLD 0x32c6aedau

bool MaterialsHostInput(MaterialsHostSample s, uint source, uint id, uint slot, out float4 value, out float4 ddx, out float4 ddy)
{
    value = 0.0f.xxxx;
    ddx = 0.0f.xxxx;
    ddy = 0.0f.xxxx;
    uint uvSet = 0xFFFFFFFFu;
    switch (id)
    {
    case MATERIALS_PROGRAM_INPUT_PWORLD:
        value = float4(s.geo.positionWS, 1.0f);
        ddx = float4(s.geo.dpdxWS, 0.0f);
        ddy = float4(s.geo.dpdyWS, 0.0f);
        return true;
    case MATERIALS_PROGRAM_INPUT_POBJECT:
    case MATERIALS_PROGRAM_INPUT_PMODEL:
        value = float4(s.geo.posOS, 1.0f);
        ddx = float4(s.geo.dpdxOS, 0.0f);
        ddy = float4(s.geo.dpdyOS, 0.0f);
        return true;
    case MATERIALS_PROGRAM_INPUT_NWORLD:
        value = float4(normalize(s.geo.normalWS), 0.0f);
        return true;
    case MATERIALS_PROGRAM_INPUT_NOBJECT:
    case MATERIALS_PROGRAM_INPUT_NMODEL:
        value = float4(normalize(s.geo.normalOS), 0.0f);
        return true;
    case MATERIALS_PROGRAM_INPUT_TWORLD:
        value = float4(s.geo.tangentWS.xyz, 0.0f);
        return any(s.geo.tangentWS.xyz != 0.0f);
    case MATERIALS_PROGRAM_INPUT_BWORLD:
        value = float4(cross(normalize(s.geo.normalWS), s.geo.tangentWS.xyz) * (s.geo.tangentWS.w < 0.0f ? -1.0f : 1.0f), 0.0f);
        return any(s.geo.tangentWS.xyz != 0.0f);
    case MATERIALS_PROGRAM_INPUT_COLOR0:
        value = float4(s.geo.vertexColor, 1.0f);
        return true;
    case MATERIALS_PROGRAM_INPUT_UV0:
        uvSet = 0u;
        break;
    case MATERIALS_PROGRAM_INPUT_UV1:
        uvSet = 1u;
        break;
    case MATERIALS_PROGRAM_INPUT_UV2:
        uvSet = 2u;
        break;
    case MATERIALS_PROGRAM_INPUT_UV3:
        uvSet = 3u;
        break;
    default:
        return false;
    }
    const ClodUvSample uv = ClodFetchUvSet(s.geo, uvSet);
    value = float4(uv.uv, 0.0f, 0.0f);
    ddx = float4(uv.dUVdx, 0.0f, 0.0f);
    ddy = float4(uv.dUVdy, 0.0f, 0.0f);
    return true;
}

float4x4 MaterialsHostSpaceMatrix(MaterialsHostSample s, uint id, uint slot)
{
    if (id == MATERIALS_PROGRAM_MATRIX_OBJECT_TO_WORLD || id == MATERIALS_PROGRAM_MATRIX_MODEL_TO_WORLD)
    {
        return s.geo.obj.model;
    }
    return float4x4(1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
}

// The procedural texture's address modes (samplerIndex bits 0-3 u, 4-7 v: 0 periodic, 1 clamp, 2 mirror, 3 constant, clamped
// here; the program tests the outside) and texel: MaterialsCodegenGpuTests' MaterialsTestTexel and TestTexel, bit for bit.
float MaterialsProgramProceduralAddress(float x, uint mode)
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

float4 MaterialsProgramProceduralTexel(uint file, float2 uv)
{
    const float k = frac(float(file) * 0.618034f);
    const float tau = 6.28318530718f;
    return float4(0.5f + 0.35f * sin(tau * (uv.x + k)), 0.5f + 0.35f * cos(tau * (uv.y + 0.5f * k)),
        0.5f + 0.3f * sin(tau * (uv.x + uv.y + 0.25f * k)), 0.6f + 0.3f * cos(tau * (uv.x - uv.y + k)));
}

float4 MaterialsHostSampleRole(MaterialsHostSample s, MaterialBindingSpanEntry entry, uint role, uint sampleId, float2 uv, float2 ddx, float2 ddy)
{
    if ((entry.descriptorIndex & MATERIALS_PROGRAM_PROCEDURAL_TEXTURE) != 0u && entry.descriptorIndex != 0xFFFFFFFFu)
    {
        const float2 a = float2(MaterialsProgramProceduralAddress(uv.x, entry.samplerIndex & 15u),
            MaterialsProgramProceduralAddress(uv.y, (entry.samplerIndex >> 4u) & 15u));
        return MaterialsProgramProceduralTexel(entry.descriptorIndex & ~MATERIALS_PROGRAM_PROCEDURAL_TEXTURE, a);
    }
    if (entry.descriptorIndex == 0xFFFFFFFFu || entry.samplerIndex == 0xFFFFFFFFu)
    {
        return 1.0f.xxxx;
    }
    Texture2D<float4> texture = ResourceDescriptorHeap[NonUniformResourceIndex(entry.descriptorIndex)];
    SamplerState sampler = SamplerDescriptorHeap[NonUniformResourceIndex(entry.samplerIndex)];
    return texture.SampleGrad(sampler, uv, ddx, ddy);
}

bool MaterialsHostFieldSurface(MaterialsHostSample s, uint id, uint slot, out MaterialsClosure closure)
{
    closure = MaterialsDefaultClosure();
    return false;
}

#endif // HOST_MATERIALS_PROGRAM_HOST_HLSLI
