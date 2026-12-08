#ifndef HOST_MATERIALS_TEXTURES_HLSLI
#define HOST_MATERIALS_TEXTURES_HLSLI

// BasicRenderer's materials.textures.v1 (MaterialsShaders/include/materialTextures.hlsli): the materials module's texture
// samples through BasicRenderer's texture streaming (include/materialTextureStreaming.hlsli). Readers declare
// Builtin::PerFrameBuffer, Builtin::Material::TextureStreamingMetadataBuffer and Builtin::Material::TextureStreamingFeedbackBuffer
// (each material evaluation and shading pass already does).

#include "include/materialTextureStreaming.hlsli"

typedef MaterialTextureFeedback MaterialsHostTextureFeedback;

MaterialsHostTextureFeedback MaterialsHostMakeTextureFeedback(uint selectedMip, uint selectedMaxMip)
{
    MaterialsHostTextureFeedback feedback;
    feedback.selectedMaterialMipLevel = selectedMip;
    feedback.selectedMaterialMipMaxLevel = selectedMaxMip;
    return feedback;
}

void MaterialsHostReadTextureFeedback(MaterialsHostTextureFeedback feedback, out uint selectedMip, out uint selectedMaxMip)
{
    selectedMip = feedback.selectedMaterialMipLevel;
    selectedMaxMip = feedback.selectedMaterialMipMaxLevel;
}

void MaterialsHostInitTextureFeedback(out MaterialsHostTextureFeedback feedback)
{
    InitializeMaterialTextureFeedback(feedback);
}

float4 MaterialsHostSampleGrad(Texture2D<float4> tex, SamplerState samp, uint streamingId, float2 uv, float2 ddx, float2 ddy,
    inout MaterialsHostTextureFeedback feedback)
{
    return SampleMaterialTexture2DGrad(tex, samp, streamingId, uv, ddx, ddy, feedback);
}

float MaterialsHostSampleGrad(Texture2D<float> tex, SamplerState samp, uint streamingId, float2 uv, float2 ddx, float2 ddy,
    inout MaterialsHostTextureFeedback feedback)
{
    return SampleMaterialTexture2DGrad(tex, samp, streamingId, uv, ddx, ddy, feedback);
}

float4 MaterialsHostSampleGrad(Texture2D<float4> tex, SamplerState samp, uint streamingId, float2 uv, float2 ddx, float2 ddy)
{
    return SampleMaterialTexture2DGrad(tex, samp, streamingId, uv, ddx, ddy);
}

float MaterialsHostSampleGrad(Texture2D<float> tex, SamplerState samp, uint streamingId, float2 uv, float2 ddx, float2 ddy)
{
    return SampleMaterialTexture2DGrad(tex, samp, streamingId, uv, ddx, ddy);
}

void MaterialsHostRecordTriplanarAccess(Texture2D<float4> tex, uint streamingId, float2 xDdx, float2 xDdy, float2 yDdx,
    float2 yDdy, float2 zDdx, float2 zDdy, inout MaterialsHostTextureFeedback feedback)
{
    RecordObjectSurfaceTriplanarTextureAccess(tex, streamingId, xDdx, xDdy, yDdx, yDdy, zDdx, zDdy, feedback);
}

void MaterialsHostRecordTriplanarAccess(Texture2D<float> tex, uint streamingId, float2 xDdx, float2 xDdy, float2 yDdx,
    float2 yDdy, float2 zDdx, float2 zDdy, inout MaterialsHostTextureFeedback feedback)
{
    RecordObjectSurfaceTriplanarTextureAccess(tex, streamingId, xDdx, xDdy, yDdx, yDdy, zDdx, zDdy, feedback);
}

uint MaterialsHostStreamedImage(uint streamingId)
{
    return streamingId != 0u ? LoadTextureStreamingInfo(streamingId).imageDescriptorIndex : 0xffffffffu;
}

uint MaterialsHostResolveTextureDescriptor(uint descriptor, uint streamingId)
{
    return ResolveMaterialTextureDescriptor(descriptor, streamingId);
}

uint MaterialsHostResolveEvalTextureDescriptor(uint slot, uint descriptor, uint streamingId)
{
    return ResolveMaterialEvalTextureDescriptor(slot, descriptor, streamingId);
}

bool MaterialsHostEnterMaterialFeedback()
{
    const uint depth = g_materialStreamingFeedbackDepth;
    g_materialStreamingFeedbackDepth = depth + 1u;
    return depth == 0u;
}

void MaterialsHostRecordMaterialFootprint(uint feedbackSlot, float footprintLog2)
{
    RecordMaterialStreamingFootprint(feedbackSlot, footprintLog2);
}

void MaterialsHostLeaveMaterialFeedback()
{
    EndMaterialStreamingFeedback();
}

bool MaterialsHostSamplesFeedStreaming()
{
#if defined(CLOD_RESOLVE_PATH_HIT)
    return g_clodPathHitIsPrimary;
#else
    return true;
#endif
}

#endif // HOST_MATERIALS_TEXTURES_HLSLI
