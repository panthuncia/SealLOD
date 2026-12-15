#ifndef HOST_TERRAIN_TEXTURES_HLSLI
#define HOST_TERRAIN_TEXTURES_HLSLI

// BasicRenderer's terrain.textures: the terrain module's (Plugins/Terrain) layer textures through BasicRenderer's texture
// streaming. Included from TerrainShaders/include/terrainTextures.hlsli.
//
//   TerrainHostFeedback                the material's selected-mip debug state (MaterialTextureFeedback)
//   TerrainHostSampleGrad              SampleMaterialTexture2DGrad: the resident image, and the wanted mip recorded in the
//                                      streaming feedback buffer (word 2 * id, materialTextureStreaming.hlsli)
//   TerrainHostTextureFullSize         the streaming metadata's full mip 0 size
//   TerrainHostResidentTopMip          the streaming metadata's resident top mip; 31 while the row has no image, whether
//                                      the texture streams or not
//   TerrainHostRequestTopMip           the streaming feedback buffer's word for the texture
//
// The module's page generation observes the streamed requests (TERRAIN_HOST_TEXTURE_REQUEST_OBSERVER), through materialTextureStreaming.hlsli's
// BR_TEXTURE_STREAMING_REQUEST_OBSERVER. A texture sampled through its stand-in descriptor (no image in its row yet) is
// observed too, as wanting mip 30 with none resident, streamed or not: a page cached from the stand-in is re-rendered once
// the image lands (D63). Readers declare Builtin::PerFrameBuffer (the selected-mip debug view),
// Builtin::Material::TextureStreamingMetadataBuffer and, for requests, Builtin::Material::TextureStreamingFeedbackBuffer (BrTerrain's
// declareTextures, and each consumer pass).

#if defined(TERRAIN_HOST_TEXTURE_REQUEST_OBSERVER)
#if defined(__UTILITY_HLSL__) || defined(BR_MATERIAL_TEXTURE_STREAMING_HLSLI)
#error "TerrainHost/terrain_textures.hlsli: utilities.hlsli (or materialTextureStreaming.hlsli) was included before the module's request observer was defined"
#endif
#define BR_TEXTURE_STREAMING_REQUEST_OBSERVER TERRAIN_HOST_TEXTURE_REQUEST_OBSERVER
#endif

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/utilities.hlsli"
#include "include/materialTextureStreaming.hlsli"

typedef MaterialTextureFeedback TerrainHostFeedback;

float4 TerrainHostSampleGrad(Texture2D<float4> tex, SamplerState samp, uint streamingId, float2 uv, float2 ddx, float2 ddy,
    inout TerrainHostFeedback feedback)
{
    return SampleMaterialTexture2DGrad(tex, samp, streamingId, uv, ddx, ddy, feedback);
}

float4 TerrainHostSampleGrad(Texture2D<float4> tex, SamplerState samp, uint streamingId, float2 uv, float2 ddx, float2 ddy)
{
    return SampleMaterialTexture2DGrad(tex, samp, streamingId, uv, ddx, ddy);
}

float2 TerrainHostTextureFullSize(uint streamingId, uint residentWidth, uint residentHeight)
{
    return ResolveTextureStreamingTexelScale(LoadTextureStreamingInfo(streamingId), residentWidth, residentHeight);
}

uint TerrainHostResidentTopMip(uint streamingId)
{
    const TextureStreamingGPUInfo streamingInfo = LoadTextureStreamingInfo(streamingId);
    // No image yet, streamed or not (or no row yet): a page generated from the stand-in waits for it (D63).
    if (streamingInfo.imageDescriptorIndex == 0xffffffffu)
    {
        return 31u;
    }
    if ((streamingInfo.flags & kTextureStreamingFlagEnabled) == 0u)
    {
        return TERRAIN_HOST_NOT_STREAMED;
    }
    return streamingInfo.residentTopMip;
}

void TerrainHostRequestTopMip(uint streamingId, uint mip)
{
    RWStructuredBuffer<uint> textureFeedback =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Material::TextureStreamingFeedbackBuffer)];
    uint previousRequestedTopMip;
    // Texture words sit at 2 * streamingId, stored as mip + 1; the odd words are material footprints (utilities.hlsli).
    InterlockedMin(textureFeedback[streamingId * 2u], mip + 1u, previousRequestedTopMip);
}

#endif // HOST_TERRAIN_TEXTURES_HLSLI
