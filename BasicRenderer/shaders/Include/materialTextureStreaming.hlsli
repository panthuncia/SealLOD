#ifndef BR_MATERIAL_TEXTURE_STREAMING_HLSLI
#define BR_MATERIAL_TEXTURE_STREAMING_HLSLI

// BasicRenderer's material texture streaming (src/Assets/Textures/Streaming/): the streaming rows, the feedback words the
// streaming worker reads, the selected-mip debug view and the streaming-aware samplers. The materials module reaches it only
// through materials.textures.v1 (host/materials/materials_textures.hlsli); BasicRenderer's own samplers (terrain layers, RVT
// pages, Reyes displacement, ray tracing's alpha) call it directly.
//
// Split out of utilities.hlsli in stage 6 of docs/material/Materials_Module_Plan.md, unchanged.

#include "include/structs.hlsli"
#include "include/cbuffers.hlsli"
#include "Common/defines.h"
#include "include/materialTextureBinding.hlsli"
#include "include/outputTypes.hlsli"
#include "include/constants.hlsli"
#include "include/waveIntrinsicsHelpers.hlsli"

#if defined(CLOD_RESOLVE_PATH_HIT)
// A static rather than a parameter: the sampling code has dozens of call paths to its few readers, and CLodResolvePathHit sets it
// before anything reads it. Only the primary hit feeds streaming and uses the camera as its view.
static bool g_clodPathHitIsPrimary = false;
#endif

static const uint kTextureStreamingFlagEnabled = 1u << 1;

bool TextureStreamingHasFullMip0Dimensions(TextureStreamingGPUInfo streamingInfo)
{
    return streamingInfo.fullWidth != 0u && streamingInfo.fullHeight != 0u;
}

float2 ResolveTextureStreamingTexelScale(
    TextureStreamingGPUInfo streamingInfo,
    uint residentWidth,
    uint residentHeight)
{
    const uint width = TextureStreamingHasFullMip0Dimensions(streamingInfo)
        ? streamingInfo.fullWidth
        : residentWidth;
    const uint height = TextureStreamingHasFullMip0Dimensions(streamingInfo)
        ? streamingInfo.fullHeight
        : residentHeight;
    return float2((float)max(width, 1u), (float)max(height, 1u));
}

uint ComputeTextureStreamingRequestedTopMip(TextureStreamingGPUInfo streamingInfo, float2 texelDdx, float2 texelDdy)
{
    const float maxFootprintSq = max(dot(texelDdx, texelDdx), dot(texelDdy, texelDdy));
    const float lod = max(0.0f, 0.5f * log2(max(maxFootprintSq, 1e-8f)));
    const uint localRequestedTopMip = (uint)lod;
    const uint requestedTopMipBase = TextureStreamingHasFullMip0Dimensions(streamingInfo)
        ? 0u
        : streamingInfo.residentTopMip;
    return min(streamingInfo.totalMipCount - 1u, requestedTopMipBase + localRequestedTopMip);
}


// Texture streaming feedback (TextureStreamingManager). One buffer holds two kinds of word, interleaved so neither needs
// its own resource: a streamed texture's requested top mip + 1 at word 2 * streamingTextureID, and a material's
// footprint at word 2 * materialSlot + 1. Both keep the finest (smallest) value since the worker last reset them;
// 0xFFFFFFFF is no request. Zero is what a newly grown backing holds before its reset lands, so neither encoding uses it.
//
// Material evaluation writes ONE word per material: the footprint, log2 of the UV one pixel covers, which needs no
// texture's size (the worker turns it into each of the material's textures' mips). Samples taken inside a material
// evaluation write nothing of their own. Samplers outside one (terrain layers, RVT pages, displacement, ray tracing's
// alpha) still write their texture's word.
static const float kMaterialStreamingFootprintOffset = 32.0f;
static const float kMaterialStreamingFootprintScale = 256.0f;
static uint g_materialStreamingFeedbackDepth = 0u;

void RecordStreamingFeedbackWord(uint word, uint value)
{
#if defined(CLOD_RESOLVE_PATH_HIT)
    // Reordering moves threads between hits, so there is no wave to reduce over: every sample writes for itself.
    if (g_clodPathHitIsPrimary)
    {
        RWStructuredBuffer<uint> pathHitFeedbackBuffer =
            ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Material::TextureStreamingFeedbackBuffer)];
        uint pathHitPrevious;
        InterlockedMin(pathHitFeedbackBuffer[word], value, pathHitPrevious);
    }
#else
    RWStructuredBuffer<uint> textureStreamingFeedbackBuffer =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Material::TextureStreamingFeedbackBuffer)];

    if (WaveActiveAllEqual(word))
    {
        const uint waveValue = WaveActiveMin(value);
        if (WaveIsFirstLane())
        {
            uint previous;
            InterlockedMin(textureStreamingFeedbackBuffer[word], waveValue, previous);
        }
        return;
    }

    // Mixed words in one wave: peel off one word per iteration, reducing while all its lanes are still active.
    // (A WaveMatch leader reading its group's lanes after they have returned reads inactive lanes, which is undefined.)
    // Wave ops skip helper lanes, so a helper whose word no live lane shares would never lead and would loop forever:
    // a virtual shadow pixel shader whose alpha test followed its early returns hung the GPU here (DRED: device hung
    // in the hardware raster). Helpers' requests are not needed.
    if (IsHelperLane())
    {
        return;
    }
    // The reduction masks other words' lanes out itself rather than relying on only the leader's lanes being active
    // inside the branch: SM 6 does not guarantee lanes reconverge that way in a loop with divergent returns, and on
    // NVIDIA lanes of other textures took part, so a texture was sent other materials' (finer) requests. Under raster
    // on Zorah that kept about 7 GB of textures at mip 0 that feedback for their own pixels put at mip 2-5.
    for (;;)
    {
        const uint leaderWord = WaveReadLaneFirst(word);
        const uint groupValue = WaveActiveMin(word == leaderWord ? value : 0xFFFFFFFFu);
        if (word == leaderWord)
        {
            if (WaveIsFirstLane())
            {
                uint previous;
                InterlockedMin(textureStreamingFeedbackBuffer[leaderWord], groupValue, previous);
            }
            return;
        }
    }
#endif
}

void RecordTextureStreamingFeedbackRequestedTopMip(
    TextureStreamingGPUInfo streamingInfo,
    uint streamingTextureID,
    uint requestedTopMip)
{
    if (streamingTextureID == 0u) {
        return;
    }

    if ((streamingInfo.flags & kTextureStreamingFlagEnabled) == 0u || streamingInfo.totalMipCount <= 1u) {
        return;
    }
#if defined(BR_TEXTURE_STREAMING_REQUEST_OBSERVER)
    // Someone wants to know what was asked of streaming (the terrain module's page generation: TerrainHost/terrain_textures.hlsli).
    // The resident top mip is 31 while the texture has no image.
    BR_TEXTURE_STREAMING_REQUEST_OBSERVER(streamingTextureID, requestedTopMip,
        streamingInfo.imageDescriptorIndex != 0xffffffffu ? streamingInfo.residentTopMip : 31u);
#endif
    // Stored as mip + 1: zero is what a newly grown backing holds before its reset lands, and must not read as mip 0.
    RecordStreamingFeedbackWord(streamingTextureID * 2u, requestedTopMip + 1u);
}

bool InMaterialStreamingFeedbackScope()
{
    return g_materialStreamingFeedbackDepth != 0u;
}

void RecordTextureStreamingFeedback(
    TextureStreamingGPUInfo streamingInfo,
    uint streamingTextureID,
    float2 texelDdx,
    float2 texelDdy)
{
    if (streamingTextureID == 0u || InMaterialStreamingFeedbackScope()) {
        return;
    }

    if ((streamingInfo.flags & kTextureStreamingFlagEnabled) == 0u || streamingInfo.totalMipCount <= 1u) {
        return;
    }

    const uint requestedTopMip = ComputeTextureStreamingRequestedTopMip(streamingInfo, texelDdx, texelDdy);
    RecordTextureStreamingFeedbackRequestedTopMip(streamingInfo, streamingTextureID, requestedTopMip);
}


// The finest footprint a material evaluation saw, written once to the material's word.
void RecordMaterialStreamingFootprint(uint streamingFeedbackSlot, float footprintLog2)
{
    if (streamingFeedbackSlot == 0u) {
        return;
    }
#if defined(CLOD_RESOLVE_PATH_HIT)
    if (!g_clodPathHitIsPrimary) {
        return;
    }
#endif
    const uint value = max(1u, (uint)(max(footprintLog2 + kMaterialStreamingFootprintOffset, 0.0f) * kMaterialStreamingFootprintScale));
    RecordStreamingFeedbackWord((streamingFeedbackSlot - 1u) * 2u + 1u, value);
}

// Ends a scope opened by one of the BeginMaterialStreamingFeedback overloads below.
void EndMaterialStreamingFeedback()
{
    g_materialStreamingFeedbackDepth = g_materialStreamingFeedbackDepth > 0u ? g_materialStreamingFeedbackDepth - 1u : 0u;
}

float4 Sample2DGrad(Texture2D<float4> tex, SamplerState samp, float2 uv, float2 dUVdx, float2 dUVdy)
{
    return tex.SampleGrad(samp, uv, dUVdx, dUVdy);
}
float Sample2DGrad(Texture2D<float> tex, SamplerState samp, float2 uv, float2 dUVdx, float2 dUVdy)
{
    return tex.SampleGrad(samp, uv, dUVdx, dUVdy);
}

float ComputeMaterialSelectedMipLod(float2 texelDdx, float2 texelDdy)
{
    const float maxFootprintSq = max(dot(texelDdx, texelDdx), dot(texelDdy, texelDdy));
    return max(0.0f, 0.5f * log2(max(maxFootprintSq, 1.0e-8f)));
}

bool ShouldTrackMaterialSelectedMipDebug()
{
#if defined(CLOD_RESOLVE_PATH_HIT)
    return false; // A constant buffer read per texture sample, for a debug view the path tracer doesn't output.
#else
    ConstantBuffer<PerFrameBuffer> perFrameBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return perFrameBuffer.outputType == OUTPUT_MATERIAL_SELECTED_MIP;
#endif
}

struct MaterialTextureFeedback
{
    uint selectedMaterialMipLevel;
    uint selectedMaterialMipMaxLevel;
};

void InitializeMaterialTextureFeedback(out MaterialTextureFeedback feedback)
{
    feedback.selectedMaterialMipLevel = MATERIAL_DEBUG_INVALID_MIP_LEVEL;
    feedback.selectedMaterialMipMaxLevel = 0u;
}

void AccumulateMaterialSelectedMipDebug(inout MaterialTextureFeedback feedback, uint selectedMipLevel, uint selectedMipMaxLevel)
{
    if (feedback.selectedMaterialMipLevel == MATERIAL_DEBUG_INVALID_MIP_LEVEL ||
        selectedMipLevel > feedback.selectedMaterialMipLevel)
    {
        feedback.selectedMaterialMipLevel = selectedMipLevel;
        feedback.selectedMaterialMipMaxLevel = selectedMipMaxLevel;
        return;
    }

    if (selectedMipLevel == feedback.selectedMaterialMipLevel)
    {
        feedback.selectedMaterialMipMaxLevel = max(feedback.selectedMaterialMipMaxLevel, selectedMipMaxLevel);
    }
}

void RecordMaterialSelectedMipDebug(
    inout MaterialTextureFeedback feedback,
    TextureStreamingGPUInfo streamingInfo,
    bool hasStreamingInfo,
    uint width,
    uint height,
	uint resourceMipCount,
    float2 dUVdx,
    float2 dUVdy)
{
    uint residentTopMip = 0u;
	uint totalMipCount = max(resourceMipCount, 1u);
    float2 texelScale = float2((float)width, (float)height);
    if (hasStreamingInfo)
    {
        residentTopMip = streamingInfo.residentTopMip;
        totalMipCount = max(streamingInfo.totalMipCount, 1u);
        texelScale = ResolveTextureStreamingTexelScale(streamingInfo, width, height);
    }

    const uint selectedMipBase = (hasStreamingInfo && TextureStreamingHasFullMip0Dimensions(streamingInfo))
        ? 0u
        : residentTopMip;
    const uint selectedMipLevel = min(
        totalMipCount - 1u,
        selectedMipBase + (uint)ComputeMaterialSelectedMipLod(dUVdx * texelScale, dUVdy * texelScale));
    AccumulateMaterialSelectedMipDebug(feedback, selectedMipLevel, totalMipCount - 1u);
}

float4 SampleResidentMaterialTexture2DGrad(
    Texture2D<float4> tex,
    SamplerState samp,
    float2 uv,
    float2 dUVdx,
    float2 dUVdy,
    inout MaterialTextureFeedback feedback)
{
    if (ShouldTrackMaterialSelectedMipDebug())
    {
        uint width;
        uint height;
		uint mipCount;
		tex.GetDimensions(0u, width, height, mipCount);
		RecordMaterialSelectedMipDebug(feedback, (TextureStreamingGPUInfo)0, false, width, height, mipCount, dUVdx, dUVdy);
    }

    return Sample2DGrad(tex, samp, uv, dUVdx, dUVdy);
}

#if defined(CLOD_RESOLVE_PATH_HIT)
// Past the primary hit: the streamed image without asking for more of it. Unlike SampleMaterialTexture2DGradNoFeedback, this
// resolves the stable texture ID, without which materials stay on their bootstrap fallback.
float4 SampleStreamingMaterialTexture2DGradNoFeedback(Texture2D<float4> tex, SamplerState samp, uint streamingTextureID, float2 uv, float2 dUVdx, float2 dUVdy)
{
    if (streamingTextureID != 0u)
    {
        const uint streamedImage = LoadTextureStreamingInfo(streamingTextureID).imageDescriptorIndex;
        if (streamedImage != 0xffffffffu)
        {
            Texture2D<float4> streamedTexture = ResourceDescriptorHeap[NonUniformResourceIndex(streamedImage)];
            return Sample2DGrad(streamedTexture, samp, uv, dUVdx, dUVdy);
        }
    }
    return Sample2DGrad(tex, samp, uv, dUVdx, dUVdy);
}

float SampleStreamingMaterialTexture2DGradNoFeedback(Texture2D<float> tex, SamplerState samp, uint streamingTextureID, float2 uv, float2 dUVdx, float2 dUVdy)
{
    if (streamingTextureID != 0u)
    {
        const uint streamedImage = LoadTextureStreamingInfo(streamingTextureID).imageDescriptorIndex;
        if (streamedImage != 0xffffffffu)
        {
            Texture2D<float> streamedTexture = ResourceDescriptorHeap[NonUniformResourceIndex(streamedImage)];
            return Sample2DGrad(streamedTexture, samp, uv, dUVdx, dUVdy);
        }
    }
    return Sample2DGrad(tex, samp, uv, dUVdx, dUVdy);
}
#endif

float4 SampleStreamingMaterialTexture2DGrad(
    Texture2D<float4> tex,
    SamplerState samp,
    uint streamingTextureID,
    float2 uv,
    float2 dUVdx,
    float2 dUVdy,
    inout MaterialTextureFeedback feedback)
{
#if defined(CLOD_RESOLVE_PATH_HIT)
    if (!g_clodPathHitIsPrimary)
    {
        return SampleStreamingMaterialTexture2DGradNoFeedback(tex, samp, streamingTextureID, uv, dUVdx, dUVdy);
    }
#endif
	if (streamingTextureID != 0u)
	{
		TextureStreamingGPUInfo currentBinding = LoadTextureStreamingInfo(streamingTextureID);
		if (currentBinding.imageDescriptorIndex != 0xffffffffu)
		{
			Texture2D<float4> currentTexture = ResourceDescriptorHeap[NonUniformResourceIndex(currentBinding.imageDescriptorIndex)];
			uint currentWidth;
			uint currentHeight;
			uint currentMipCount;
			currentTexture.GetDimensions(0u, currentWidth, currentHeight, currentMipCount);
			const float2 currentTexelScale = ResolveTextureStreamingTexelScale(
				currentBinding, currentWidth, currentHeight);
			RecordTextureStreamingFeedback(currentBinding, streamingTextureID,
				dUVdx * currentTexelScale, dUVdy * currentTexelScale);
			if (ShouldTrackMaterialSelectedMipDebug())
				RecordMaterialSelectedMipDebug(feedback, currentBinding, true,
					currentWidth, currentHeight, currentMipCount, dUVdx, dUVdy);
			return Sample2DGrad(currentTexture, samp, uv, dUVdx, dUVdy);
		}
	}
    uint width;
    uint height;
	uint mipCount;
	tex.GetDimensions(0u, width, height, mipCount);

    const bool hasStreamingInfo = streamingTextureID != 0u;
    TextureStreamingGPUInfo streamingInfo = (TextureStreamingGPUInfo)0;
    if (hasStreamingInfo) {
        streamingInfo = LoadTextureStreamingInfo(streamingTextureID);
    }

    if (hasStreamingInfo) {
        const float2 texelScale = ResolveTextureStreamingTexelScale(streamingInfo, width, height);
        RecordTextureStreamingFeedback(streamingInfo, streamingTextureID, dUVdx * texelScale, dUVdy * texelScale);
    }

    if (ShouldTrackMaterialSelectedMipDebug())
    {
		RecordMaterialSelectedMipDebug(feedback, streamingInfo, hasStreamingInfo, width, height, mipCount, dUVdx, dUVdy);
    }

    return Sample2DGrad(tex, samp, uv, dUVdx, dUVdy);
}

float4 SampleMaterialTexture2DGrad(
    Texture2D<float4> tex,
    SamplerState samp,
    uint streamingTextureID,
    float2 uv,
    float2 dUVdx,
    float2 dUVdy,
    inout MaterialTextureFeedback feedback)
{
    // Stable texture IDs define how streamed material images are resolved;
    // that is binding correctness, not a PSO specialization.  The direct
    // descriptor is only the ID-zero/non-streamed fallback.  Conditioning
    // this lookup on PSO_TEXTURE_STREAMING left otherwise valid material
    // variants permanently sampling their bootstrap fallback descriptors.
    return SampleStreamingMaterialTexture2DGrad(tex, samp, streamingTextureID, uv, dUVdx, dUVdy, feedback);
}

float4 SampleMaterialTexture2DGrad(Texture2D<float4> tex, SamplerState samp, uint streamingTextureID, float2 uv, float2 dUVdx, float2 dUVdy)
{
    MaterialTextureFeedback unusedFeedback;
    InitializeMaterialTextureFeedback(unusedFeedback);
    return SampleMaterialTexture2DGrad(tex, samp, streamingTextureID, uv, dUVdx, dUVdy, unusedFeedback);
}

float SampleResidentMaterialTexture2DGrad(
    Texture2D<float> tex,
    SamplerState samp,
    float2 uv,
    float2 dUVdx,
    float2 dUVdy,
    inout MaterialTextureFeedback feedback)
{
    if (ShouldTrackMaterialSelectedMipDebug())
    {
        uint width;
        uint height;
		uint mipCount;
		tex.GetDimensions(0u, width, height, mipCount);
		RecordMaterialSelectedMipDebug(feedback, (TextureStreamingGPUInfo)0, false, width, height, mipCount, dUVdx, dUVdy);
    }

    return Sample2DGrad(tex, samp, uv, dUVdx, dUVdy);
}

float SampleStreamingMaterialTexture2DGrad(
    Texture2D<float> tex,
    SamplerState samp,
    uint streamingTextureID,
    float2 uv,
    float2 dUVdx,
    float2 dUVdy,
    inout MaterialTextureFeedback feedback)
{
#if defined(CLOD_RESOLVE_PATH_HIT)
    if (!g_clodPathHitIsPrimary)
    {
        return SampleStreamingMaterialTexture2DGradNoFeedback(tex, samp, streamingTextureID, uv, dUVdx, dUVdy);
    }
#endif
	if (streamingTextureID != 0u)
	{
		TextureStreamingGPUInfo currentBinding = LoadTextureStreamingInfo(streamingTextureID);
		if (currentBinding.imageDescriptorIndex != 0xffffffffu)
		{
			Texture2D<float> currentTexture = ResourceDescriptorHeap[NonUniformResourceIndex(currentBinding.imageDescriptorIndex)];
			uint currentWidth;
			uint currentHeight;
			uint currentMipCount;
			currentTexture.GetDimensions(0u, currentWidth, currentHeight, currentMipCount);
			const float2 currentTexelScale = ResolveTextureStreamingTexelScale(
				currentBinding, currentWidth, currentHeight);
			RecordTextureStreamingFeedback(currentBinding, streamingTextureID,
				dUVdx * currentTexelScale, dUVdy * currentTexelScale);
			if (ShouldTrackMaterialSelectedMipDebug())
				RecordMaterialSelectedMipDebug(feedback, currentBinding, true,
					currentWidth, currentHeight, currentMipCount, dUVdx, dUVdy);
			return Sample2DGrad(currentTexture, samp, uv, dUVdx, dUVdy);
		}
	}
    uint width;
    uint height;
	uint mipCount;
	tex.GetDimensions(0u, width, height, mipCount);

    const bool hasStreamingInfo = streamingTextureID != 0u;
    TextureStreamingGPUInfo streamingInfo = (TextureStreamingGPUInfo)0;
    if (hasStreamingInfo) {
        streamingInfo = LoadTextureStreamingInfo(streamingTextureID);
    }

    if (hasStreamingInfo) {
        const float2 texelScale = ResolveTextureStreamingTexelScale(streamingInfo, width, height);
        RecordTextureStreamingFeedback(streamingInfo, streamingTextureID, dUVdx * texelScale, dUVdy * texelScale);
    }

    if (ShouldTrackMaterialSelectedMipDebug())
    {
		RecordMaterialSelectedMipDebug(feedback, streamingInfo, hasStreamingInfo, width, height, mipCount, dUVdx, dUVdy);
    }

    return Sample2DGrad(tex, samp, uv, dUVdx, dUVdy);
}

float SampleMaterialTexture2DGrad(
    Texture2D<float> tex,
    SamplerState samp,
    uint streamingTextureID,
    float2 uv,
    float2 dUVdx,
    float2 dUVdy,
    inout MaterialTextureFeedback feedback)
{
    // See the float4 overload above.  Stable-ID binding must not depend on a
    // compile-time residency specialization.
    return SampleStreamingMaterialTexture2DGrad(tex, samp, streamingTextureID, uv, dUVdx, dUVdy, feedback);
}

float SampleMaterialTexture2DGrad(Texture2D<float> tex, SamplerState samp, uint streamingTextureID, float2 uv, float2 dUVdx, float2 dUVdy)
{
    MaterialTextureFeedback unusedFeedback;
    InitializeMaterialTextureFeedback(unusedFeedback);
    return SampleMaterialTexture2DGrad(tex, samp, streamingTextureID, uv, dUVdx, dUVdy, unusedFeedback);
}

uint ComputeObjectSurfaceTriplanarRequestedTopMip(
    TextureStreamingGPUInfo streamingInfo,
    float2 texelScale,
    float2 xDdx,
    float2 xDdy,
    float2 yDdx,
    float2 yDdy,
    float2 zDdx,
    float2 zDdy)
{
    const uint xRequestedTopMip = ComputeTextureStreamingRequestedTopMip(streamingInfo, xDdx * texelScale, xDdy * texelScale);
    const uint yRequestedTopMip = ComputeTextureStreamingRequestedTopMip(streamingInfo, yDdx * texelScale, yDdy * texelScale);
    const uint zRequestedTopMip = ComputeTextureStreamingRequestedTopMip(streamingInfo, zDdx * texelScale, zDdy * texelScale);
    return min(xRequestedTopMip, min(yRequestedTopMip, zRequestedTopMip));
}

void RecordObjectSurfaceTriplanarTextureAccess(
    Texture2D<float4> tex,
    uint streamingTextureID,
    float2 xDdx,
    float2 xDdy,
    float2 yDdx,
    float2 yDdy,
    float2 zDdx,
    float2 zDdy,
    inout MaterialTextureFeedback feedback)
{
    const bool hasStreamingInfo = streamingTextureID != 0u;
    const bool trackMipDebug = ShouldTrackMaterialSelectedMipDebug();
    if (!hasStreamingInfo && !trackMipDebug)
    {
        return;
    }

    uint width;
    uint height;
    uint mipCount;
    tex.GetDimensions(0u, width, height, mipCount);

    TextureStreamingGPUInfo streamingInfo = (TextureStreamingGPUInfo)0;
    if (hasStreamingInfo)
    {
        streamingInfo = LoadTextureStreamingInfo(streamingTextureID);
        if ((streamingInfo.flags & kTextureStreamingFlagEnabled) != 0u && streamingInfo.totalMipCount > 1u &&
            !InMaterialStreamingFeedbackScope())
        {
            const float2 texelScale = ResolveTextureStreamingTexelScale(streamingInfo, width, height);
            const uint requestedTopMip = ComputeObjectSurfaceTriplanarRequestedTopMip(
                streamingInfo,
                texelScale,
                xDdx,
                xDdy,
                yDdx,
                yDdy,
                zDdx,
                zDdy);
            RecordTextureStreamingFeedbackRequestedTopMip(streamingInfo, streamingTextureID, requestedTopMip);
        }
    }

    if (trackMipDebug)
    {
		RecordMaterialSelectedMipDebug(feedback, streamingInfo, hasStreamingInfo, width, height, mipCount, xDdx, xDdy);
		RecordMaterialSelectedMipDebug(feedback, streamingInfo, hasStreamingInfo, width, height, mipCount, yDdx, yDdy);
		RecordMaterialSelectedMipDebug(feedback, streamingInfo, hasStreamingInfo, width, height, mipCount, zDdx, zDdy);
    }
}

void RecordObjectSurfaceTriplanarTextureAccess(
    Texture2D<float> tex,
    uint streamingTextureID,
    float2 xDdx,
    float2 xDdy,
    float2 yDdx,
    float2 yDdy,
    float2 zDdx,
    float2 zDdy,
    inout MaterialTextureFeedback feedback)
{
    const bool hasStreamingInfo = streamingTextureID != 0u;
    const bool trackMipDebug = ShouldTrackMaterialSelectedMipDebug();
    if (!hasStreamingInfo && !trackMipDebug)
    {
        return;
    }

    uint width;
    uint height;
	uint mipCount;
	tex.GetDimensions(0u, width, height, mipCount);

    TextureStreamingGPUInfo streamingInfo = (TextureStreamingGPUInfo)0;
    if (hasStreamingInfo)
    {
        streamingInfo = LoadTextureStreamingInfo(streamingTextureID);
        if ((streamingInfo.flags & kTextureStreamingFlagEnabled) != 0u && streamingInfo.totalMipCount > 1u &&
            !InMaterialStreamingFeedbackScope())
        {
            const float2 texelScale = ResolveTextureStreamingTexelScale(streamingInfo, width, height);
            const uint requestedTopMip = ComputeObjectSurfaceTriplanarRequestedTopMip(
                streamingInfo,
                texelScale,
                xDdx,
                xDdy,
                yDdx,
                yDdy,
                zDdx,
                zDdy);
            RecordTextureStreamingFeedbackRequestedTopMip(streamingInfo, streamingTextureID, requestedTopMip);
        }
    }

    if (trackMipDebug)
    {
		RecordMaterialSelectedMipDebug(feedback, streamingInfo, hasStreamingInfo, width, height, mipCount, xDdx, xDdy);
		RecordMaterialSelectedMipDebug(feedback, streamingInfo, hasStreamingInfo, width, height, mipCount, yDdx, yDdy);
		RecordMaterialSelectedMipDebug(feedback, streamingInfo, hasStreamingInfo, width, height, mipCount, zDdx, zDdy);
    }
}

#endif // BR_MATERIAL_TEXTURE_STREAMING_HLSLI
