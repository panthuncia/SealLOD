#ifndef BR_HAIR_PROGRAM_HOST_HLSLI
#define BR_HAIR_PROGRAM_HOST_HLSLI

// Hair's host for its material program (docs/material/Materials_Cutover.md stage 12): the interface
// MaterialsShaders/include/materialProgram.hlsli documents, for one pixel of hair's resolve (HairSurfaceSample). The
// hair.surface.write registration (BrHairShaderInterfaces.cpp) defines MATERIALS_PROGRAM_HOST_FILE as this file, so the
// program and its kernel see hair's fetch instead of CLod's.
//
// Hair has no material rows. The instance's constant block comes from BR_HAIR_PROGRAM_BLOCK (one uint4 a 16 bytes, as the
// compiler wrote it), and the span entries are the role ids alone. The groom's values reach the program as inputs:
//   COLOR0                          the sample's base colour (the program's base colour is 1 times vertex colour)
//   BR_HAIR_PROGRAM_SURFACE_ROLE    a texel (roughness, ambient occlusion, 0, 1): the program reads its roughness from channel 0
//                                   and its occlusion from channel 1
//   BR_HAIR_PROGRAM_EMISSION_ROLE   a texel (emissive, 1): the program's emission is 1 times it
// Inputs: Pworld, Nworld (the resolve's shading normal), a frame around it with Tworld along the strand, Vworld, and UV set 0
// at the origin (the roles ignore it). Everything else reads as missing (its default). No footprint feedback, no glints.

#ifndef BR_HAIR_PROGRAM_BLOCK_ROWS
#error "hairProgramHost.hlsli: BrHairShaderInterfaces.cpp defines the program's block"
#endif

struct MaterialsHostSample
{
    float3 positionWS;
    float3 normalWS;      // unit, the resolve's shading normal
    float3 tangentWS;     // unit, along the strand, made orthogonal to the normal
    float3 bitangentWS;
    float3 cameraPosition;
    HairSurfaceSample surface;
};

struct MaterialsHostKernelInput
{
    MaterialsHostSample sample;
};

MaterialsHostSample MaterialsHostFetch(MaterialsHostKernelInput input, MaterialsInstanceRow row, uint requirements)
{
    return input.sample;
}

static const uint4 kBrHairProgramBlock[BR_HAIR_PROGRAM_BLOCK_ROWS] = { BR_HAIR_PROGRAM_BLOCK };

uint4 MaterialsHostLoadConstantRow(uint byteOffset)
{
    return kBrHairProgramBlock[min(byteOffset / 16u, BR_HAIR_PROGRAM_BLOCK_ROWS - 1u)];
}

MaterialBindingSpanEntry MaterialsHostLoadSpanEntry(uint index)
{
    MaterialBindingSpanEntry entry = (MaterialBindingSpanEntry)0;
    entry.packedRole = index & 0xFFu;
    return entry;
}

bool MaterialsHostLoadDynamicRow(MaterialsHostSample s, uint constantClass, uint byteOffset, out uint4 row)
{
    row = uint4(0u, 0u, 0u, 0u);
    return false;
}

// Input name ids (FNV-1a 32, SlabCore HlslInputId), as BasicRenderer's host lists them.
#define BR_HAIR_PROGRAM_INPUT_PWORLD 0xc7a83f0du
#define BR_HAIR_PROGRAM_INPUT_NWORLD 0x859528a7u
#define BR_HAIR_PROGRAM_INPUT_TWORLD 0xf5af44e9u
#define BR_HAIR_PROGRAM_INPUT_BWORLD 0xd3a14353u
#define BR_HAIR_PROGRAM_INPUT_VWORLD 0x09145e8fu
#define BR_HAIR_PROGRAM_INPUT_UV0 0xf6997b06u
#define BR_HAIR_PROGRAM_INPUT_COLOR0 0x35f4e9b8u

bool MaterialsHostInput(MaterialsHostSample s, uint source, uint id, uint slot, out float4 value, out float4 ddx, out float4 ddy)
{
    value = 0.0f.xxxx;
    ddx = 0.0f.xxxx;
    ddy = 0.0f.xxxx;
    switch (id)
    {
    case BR_HAIR_PROGRAM_INPUT_PWORLD:
        value = float4(s.positionWS, 1.0f);
        return true;
    case BR_HAIR_PROGRAM_INPUT_NWORLD:
        value = float4(s.normalWS, 0.0f);
        return true;
    case BR_HAIR_PROGRAM_INPUT_TWORLD:
        value = float4(s.tangentWS, 0.0f);
        return true;
    case BR_HAIR_PROGRAM_INPUT_BWORLD:
        value = float4(s.bitangentWS, 0.0f);
        return true;
    case BR_HAIR_PROGRAM_INPUT_VWORLD:
    {
        const float3 v = s.positionWS - s.cameraPosition;
        const float l = dot(v, v);
        if (!(l > 0.0f))
        {
            return false;
        }
        value = float4(v * rsqrt(l), 0.0f);
        return true;
    }
    case BR_HAIR_PROGRAM_INPUT_UV0:
        return true;
    case BR_HAIR_PROGRAM_INPUT_COLOR0:
        value = float4(s.surface.baseColor, 1.0f);
        return true;
    default:
        return false;
    }
}

float4x4 MaterialsHostSpaceMatrix(MaterialsHostSample s, uint id, uint slot)
{
    return float4x4(1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
}

float4 MaterialsHostSampleRole(MaterialsHostSample s, MaterialBindingSpanEntry entry, uint role, uint sampleId, float2 uv, float2 ddx, float2 ddy)
{
    if (role == BR_HAIR_PROGRAM_SURFACE_ROLE)
    {
        return float4(s.surface.roughness, s.surface.ambientOcclusion, 0.0f, 1.0f);
    }
    if (role == BR_HAIR_PROGRAM_EMISSION_ROLE)
    {
        return float4(s.surface.emissive, 1.0f);
    }
    return 1.0f.xxxx;
}

bool MaterialsHostFieldSurface(MaterialsHostSample s, uint id, uint slot, out MaterialsClosure closure)
{
    closure = MaterialsDefaultClosure();
    return false;
}

#endif // BR_HAIR_PROGRAM_HOST_HLSLI
