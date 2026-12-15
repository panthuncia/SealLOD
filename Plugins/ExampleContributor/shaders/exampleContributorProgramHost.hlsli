#ifndef EXAMPLE_CONTRIBUTOR_PROGRAM_HOST_HLSLI
#define EXAMPLE_CONTRIBUTOR_PROGRAM_HOST_HLSLI

// The example contributor's program host (MATERIALS_PROGRAM_HOST_FILE; the interface MaterialsShaders/include/materialProgram.hlsli
// documents): the fetch its programs read through, for a sphere point exampleContributor.hlsl found itself. It answers every
// input from the module's own data:
//   Pworld, Nworld, Tworld, Bworld   the point, its normal and a tangent frame around it (tangent along the latitude)
//   Vworld                           from the camera toward the point
//   UV0                              the sphere's longitude and latitude, MaterialX space
//   COLOR0                           the vertex colour stream: the sphere's tint (as a host answers a stream from its mesh)
// Everything else reads as missing (its default). Storage is the inline variant: the instance's block compiled in
// (ExampleContributor.cpp adds MATERIALS_PROGRAM_INLINE_BLOCK), no binding roles (a role samples white), no per-frame or
// per-instance records.

#define MATERIALS_PROGRAM_STORAGE_INLINE 1

struct MaterialsHostSample
{
    float3 positionWS;
    float3 normalWS;
    float3 tangentWS;
    float3 bitangentWS;
    float2 uv;
    float3 tint;
    float3 cameraPosition;
};

struct MaterialsHostKernelInput
{
    MaterialsHostSample sample;
};

MaterialsHostSample MaterialsHostFetch(MaterialsHostKernelInput input, MaterialsInstanceRow row, uint requirements)
{
    return input.sample;
}

bool MaterialsHostLoadDynamicRow(MaterialsHostSample s, uint constantClass, uint byteOffset, out uint4 row)
{
    row = 0u.xxxx;
    return false;
}

// Input name ids (FNV-1a 32 of the names, SlabCore HlslInputId).
#define EXAMPLE_CONTRIBUTOR_INPUT_PWORLD 0xc7a83f0du
#define EXAMPLE_CONTRIBUTOR_INPUT_NWORLD 0x859528a7u
#define EXAMPLE_CONTRIBUTOR_INPUT_TWORLD 0xf5af44e9u
#define EXAMPLE_CONTRIBUTOR_INPUT_BWORLD 0xd3a14353u
#define EXAMPLE_CONTRIBUTOR_INPUT_VWORLD 0x09145e8fu
#define EXAMPLE_CONTRIBUTOR_INPUT_UV0 0xf6997b06u
#define EXAMPLE_CONTRIBUTOR_INPUT_COLOR0 0x35f4e9b8u

bool MaterialsHostInput(MaterialsHostSample s, uint source, uint id, uint slot, out float4 value, out float4 ddx, out float4 ddy)
{
    value = 0.0f.xxxx;
    ddx = 0.0f.xxxx;
    ddy = 0.0f.xxxx;
    switch (id)
    {
    case EXAMPLE_CONTRIBUTOR_INPUT_PWORLD:
        value = float4(s.positionWS, 1.0f);
        return true;
    case EXAMPLE_CONTRIBUTOR_INPUT_NWORLD:
        value = float4(s.normalWS, 0.0f);
        return true;
    case EXAMPLE_CONTRIBUTOR_INPUT_TWORLD:
        value = float4(s.tangentWS, 0.0f);
        return true;
    case EXAMPLE_CONTRIBUTOR_INPUT_BWORLD:
        value = float4(s.bitangentWS, 0.0f);
        return true;
    case EXAMPLE_CONTRIBUTOR_INPUT_VWORLD:
        value = float4(normalize(s.positionWS - s.cameraPosition), 0.0f);
        return true;
    case EXAMPLE_CONTRIBUTOR_INPUT_UV0:
        value = float4(s.uv, 0.0f, 0.0f);
        return true;
    case EXAMPLE_CONTRIBUTOR_INPUT_COLOR0:
        value = float4(s.tint, 1.0f);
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
    return 1.0f.xxxx;
}

bool MaterialsHostFieldSurface(MaterialsHostSample s, uint id, uint slot, out MaterialsClosure closure)
{
    closure = MaterialsDefaultClosure();
    return false;
}

#endif // EXAMPLE_CONTRIBUTOR_PROGRAM_HOST_HLSLI
