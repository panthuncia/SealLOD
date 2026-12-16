#ifndef HOST_TERRAIN_RVT_BAKE_HOST_HLSLI
#define HOST_TERRAIN_RVT_BAKE_HOST_HLSLI

// The program host of the terrain RVT's bake (terrain_rvt_bake.hlsli; MATERIALS_PROGRAM_HOST_FILE, the interface
// MaterialsShaders/include/materialProgram.hlsli documents): a texel of a page on the terrain plane.
//   Pworld   the texel's world position, its gradients one texel along terrain X and Y
//   Nworld   up
//   COLOR0   white (the RVT holds the layers' colour; a sample multiplies in its own vertex colour)
// Everything else reads as missing. Storage is inline: the bake row's block compiled in (BrTerrain.cpp).

#define MATERIALS_PROGRAM_STORAGE_INLINE 1

struct MaterialsHostSample
{
    float3 positionWS;
    float3 dpdxWS;
    float3 dpdyWS;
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
#define BR_TERRAIN_BAKE_INPUT_PWORLD 0xc7a83f0du
#define BR_TERRAIN_BAKE_INPUT_NWORLD 0x859528a7u
#define BR_TERRAIN_BAKE_INPUT_COLOR0 0x35f4e9b8u

bool MaterialsHostInput(MaterialsHostSample s, uint source, uint id, uint slot, out float4 value, out float4 ddx, out float4 ddy)
{
    value = 0.0f.xxxx;
    ddx = 0.0f.xxxx;
    ddy = 0.0f.xxxx;
    switch (id)
    {
    case BR_TERRAIN_BAKE_INPUT_PWORLD:
        value = float4(s.positionWS, 1.0f);
        ddx = float4(s.dpdxWS, 0.0f);
        ddy = float4(s.dpdyWS, 0.0f);
        return true;
    case BR_TERRAIN_BAKE_INPUT_NWORLD:
        value = float4(0.0f, 1.0f, 0.0f, 0.0f);
        return true;
    case BR_TERRAIN_BAKE_INPUT_COLOR0:
        value = 1.0f.xxxx;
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

#endif // HOST_TERRAIN_RVT_BAKE_HOST_HLSLI
