#ifndef BR_CLOD_HOST_RAY_MATERIAL_HLSLI
#define BR_CLOD_HOST_RAY_MATERIAL_HLSLI

// BasicRenderer's implementation of the CLod ray tracing material interface (CLodHost/clod_material_ray.hlsli): the any-hit alpha
// test, micromap identities, and the streaming requests that keep ray alpha tests' mips resident.
//
// A raster material is BR's PerMaterialDataBuffer row (clodHostMaterial.hlsli). The arithmetic is the code CLod ran before the
// interface, in the same order. Path hits (CLOD_RESOLVE_PATH_HIT, pathTracingHit.hlsli) record streaming feedback from primary
// hits here, as before: CLod has no say in what streams.

#include "include/structs.hlsli"
#include "include/utilities.hlsli"
#include "include/materialFlags.hlsli"
#include "include/clodAlphaCutoff.hlsli"
#include "include/clodRayTracingAlpha.hlsli"
#include "CLodShaders/include/clodMaterialSlot.hlsli"

#ifndef CLOD_RT_FIXED_ALPHA_MIP
#define CLOD_RT_FIXED_ALPHA_MIP 0
#endif

// Materials reach their real image through streaming, as raster's alpha test does. Normally it has no say in what streams in,
// since raster asks for what it draws. With no raster, a leaf rejected by a low mip would never reach the closest hit that asks
// for a better one, so primary rays ask here as well.
// testMip: the cluster has micromaps, so its any-hit answers must be theirs. A cluster without them (merge hierarchy
// node geometry has none yet) samples the footprint's mip instead: asking every primary hit for the test mip keeps
// distant foliage textures at full resolution.
float ClodHostRtSampleAlpha(uint textureIndex, uint samplerIndex, uint streamingTextureID, float2 uv, float footprintUv, bool testMip)
{
#if CLOD_RT_FIXED_ALPHA_MIP
    if (testMip) {
    // See clodRayTracingAlpha.hlsli: one mip whatever the distance, which opacity micromaps are baked against.
    const CLodRtAlphaImage alphaImage = CLodRtResolveAlphaImage(textureIndex, streamingTextureID);
    Texture2D<float4> fixedImage = ResourceDescriptorHeap[NonUniformResourceIndex(alphaImage.descriptor)];
    SamplerState fixedSampler = SamplerDescriptorHeap[NonUniformResourceIndex(samplerIndex)];
#if defined(CLOD_RESOLVE_PATH_HIT)
    if (g_clodPathHitIsPrimary && streamingTextureID != 0u) {
        const TextureStreamingGPUInfo streamingInfo = LoadTextureStreamingInfo(streamingTextureID);
        if (streamingInfo.imageDescriptorIndex != 0xFFFFFFFFu) {
            uint residentWidth = 1u;
            uint residentHeight = 1u;
            fixedImage.GetDimensions(residentWidth, residentHeight);
            const float2 texelScale = ResolveTextureStreamingTexelScale(streamingInfo, residentWidth, residentHeight);
            const float testFootprint = exp2(float(alphaImage.absoluteMip)) / float(alphaImage.fullMaxDimension);
            RecordTextureStreamingFeedback(streamingInfo, streamingTextureID, float2(testFootprint, 0.0f) * texelScale, float2(0.0f, testFootprint) * texelScale);
        }
    }
#endif
    return fixedImage.SampleLevel(fixedSampler, uv, float(alphaImage.mip)).a;
    }
#endif
    if (streamingTextureID != 0u) {
        const uint streamedImage = LoadTextureStreamingInfo(streamingTextureID).imageDescriptorIndex;
        if (streamedImage != 0xFFFFFFFFu) {
            textureIndex = streamedImage;
        }
    }
    Texture2D<float4> image = ResourceDescriptorHeap[NonUniformResourceIndex(textureIndex)];
    SamplerState imageSampler = SamplerDescriptorHeap[NonUniformResourceIndex(samplerIndex)];
    uint width = 1u;
    uint height = 1u;
    image.GetDimensions(width, height);
#if defined(CLOD_RESOLVE_PATH_HIT)
    if (g_clodPathHitIsPrimary && streamingTextureID != 0u) {
        const TextureStreamingGPUInfo streamingInfo = LoadTextureStreamingInfo(streamingTextureID);
        if (streamingInfo.imageDescriptorIndex != 0xFFFFFFFFu) {
            const float2 texelScale = ResolveTextureStreamingTexelScale(streamingInfo, width, height);
            RecordTextureStreamingFeedback(streamingInfo, streamingTextureID, float2(footprintUv, 0.0f) * texelScale, float2(0.0f, footprintUv) * texelScale);
        }
    }
#endif
    const float footprintTexels = footprintUv * float(max(width, height));
    const float mipLevel = log2(max(footprintTexels, 1.0f));
    return image.SampleLevel(imageSampler, uv, mipLevel).a;
}

// The any-hit alpha test: whether the material is transparent at uv. footprintUv is the ray cone's footprint in the triangle's
// UV space; testMip says the cluster has micromaps, whose answers any-hit must reproduce (see ClodHostRtSampleAlpha).
bool ClodHostRayAlphaTransparent(uint rasterMaterial, float2 uv, float footprintUv, bool testMip)
{
    StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    const MaterialInfo material = materials[rasterMaterial];
    // The material's KHR_texture_transform. Such a material has no micromaps (Material::SetUvTransform).
    const float2 materialUv = TransformMaterialUv(material, uv);
    const float materialFootprintUv = footprintUv * MaterialUvTransformFootprintScale(material.uvTransformLinearDelta);
    float alpha = material.baseColorFactor.a;
    if ((material.materialFlags & MATERIAL_BASE_COLOR_TEXTURE) != 0u) {
        alpha *= ClodHostRtSampleAlpha(material.baseColorTextureIndex, material.baseColorSamplerIndex, material.baseColorStreamingTextureID, materialUv, materialFootprintUv,
            testMip);
    }
    if ((material.materialFlags & MATERIAL_OPACITY_TEXTURE) != 0u) {
        alpha *= ClodHostRtSampleAlpha(material.opacityTextureIndex, material.opacitySamplerIndex, material.opacityStreamingTextureID, materialUv, materialFootprintUv,
            testMip);
    }
    return !CLodRtAlphaIsOpaque(alpha, material.alphaCutoff);
}

// The identity of the opacity micromaps baked offline for the material (CLodOpacityMicromapCache.h), else 0.
uint ClodHostOmmIdentity(uint rasterMaterial)
{
    StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    return materials[rasterMaterial].ommIdentity;
}

// Asks streaming for each alpha texture's test mip (clodRayTracingAlpha.hlsli), for an alpha-tested instance in the BVH.
void ClodHostRequestRayAlphaTestMips(uint rasterMaterial)
{
    StructuredBuffer<MaterialInfo> materials = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    const MaterialInfo alphaMaterial = materials[rasterMaterial];
    const uint materialFlags = alphaMaterial.materialFlags;
    if ((materialFlags & MATERIAL_BASE_COLOR_TEXTURE) != 0u && alphaMaterial.baseColorStreamingTextureID != 0u) {
        const CLodRtAlphaImage image = CLodRtResolveAlphaImage(alphaMaterial.baseColorTextureIndex, alphaMaterial.baseColorStreamingTextureID);
        RecordTextureStreamingFeedbackRequestedTopMip(LoadTextureStreamingInfo(alphaMaterial.baseColorStreamingTextureID), alphaMaterial.baseColorStreamingTextureID, image.absoluteMip);
    }
    if ((materialFlags & MATERIAL_OPACITY_TEXTURE) != 0u && alphaMaterial.opacityStreamingTextureID != 0u) {
        const CLodRtAlphaImage image = CLodRtResolveAlphaImage(alphaMaterial.opacityTextureIndex, alphaMaterial.opacityStreamingTextureID);
        RecordTextureStreamingFeedbackRequestedTopMip(LoadTextureStreamingInfo(alphaMaterial.opacityStreamingTextureID), alphaMaterial.opacityStreamingTextureID, image.absoluteMip);
    }
}

#endif // BR_CLOD_HOST_RAY_MATERIAL_HLSLI
