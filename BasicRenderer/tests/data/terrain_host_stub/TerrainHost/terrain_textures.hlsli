// terrain.textures for RenderingModuleGpuTests: a host without texture streaming (TerrainShaders/include/terrainTextures.hlsli).
#ifndef TERRAIN_TEXTURES_STUB_HLSLI
#define TERRAIN_TEXTURES_STUB_HLSLI

static const uint MATERIAL_DEBUG_INVALID_MIP_LEVEL = 0xffffffffu; // the host's, which the RVT's debug values read

struct TerrainHostFeedback
{
    uint unused;
};

float4 TerrainHostSampleGrad(Texture2D<float4> tex, SamplerState samp, uint streamingId, float2 uv, float2 ddx, float2 ddy)
{
    return tex.SampleGrad(samp, uv, ddx, ddy);
}

float4 TerrainHostSampleGrad(Texture2D<float4> tex, SamplerState samp, uint streamingId, float2 uv, float2 ddx, float2 ddy,
    inout TerrainHostFeedback feedback)
{
    return tex.SampleGrad(samp, uv, ddx, ddy);
}

float2 TerrainHostTextureFullSize(uint streamingId, uint residentWidth, uint residentHeight)
{
    return float2(residentWidth, residentHeight);
}

uint TerrainHostResidentTopMip(uint streamingId)
{
    return TERRAIN_HOST_NOT_STREAMED;
}

void TerrainHostRequestTopMip(uint streamingId, uint mip)
{
}

#endif
