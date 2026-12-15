#ifndef MATERIAL_TEXTURE_BINDING_HLSLI
#define MATERIAL_TEXTURE_BINDING_HLSLI

#include "include/structs.hlsli"
#include "include/cbuffers.hlsli"
#include "include/materialUvTransform.hlsli"

// A material texture is bound two ways. Its streaming row (the texture image table) names the image the streaming
// system last published; the material's own descriptor index is set when the material is built, and is a neutral
// fallback while the texture has no image (MaterialTextureFallbacks). Only an unstreamed texture (ID 0) is current
// through the material's index alone, so every sampler of a material texture resolves through the row first.

// The table is read through the per-frame buffer's index, not a declared binding: a publication of the table then changes no
// recording (M6 step 5). Passes still declare Builtin::Material::TextureStreamingMetadataBuffer, for the table's upload waits.
TextureStreamingGPUInfo LoadTextureStreamingInfo(uint streamingTextureID)
{
    ConstantBuffer<PerFrameBuffer> textureTablePerFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<TextureStreamingGPUInfo> textureStreamingMetadataBuffer =
        ResourceDescriptorHeap[textureTablePerFrame.textureImageTableDescriptorIndex];
    TextureStreamingGPUInfo row = textureStreamingMetadataBuffer[streamingTextureID];
    // A row the table does not hold yet reads as zeros: a texture registered after the frame's table was published sits past
    // its extent or in a row not yet written. A written row always has a mip count, so zeros mean "no image": sampling them
    // as written would select descriptor 0 (D63: the RVT baked black pages, and recorded no deficit to re-render them).
    if (row.totalMipCount == 0u && row.imageDescriptorIndex == 0u)
    {
        row.imageDescriptorIndex = 0xffffffffu;
        row.samplerDescriptorIndex = 0xffffffffu;
    }
    return row;
}

// The descriptor a material texture samples: the image its streaming row publishes, else the material's own index.
uint ResolveMaterialTextureDescriptor(uint materialDescriptorIndex, uint streamingTextureID)
{
    if (streamingTextureID != 0u)
    {
        const TextureStreamingGPUInfo binding = LoadTextureStreamingInfo(streamingTextureID);
        if (binding.imageDescriptorIndex != 0xffffffffu)
            return binding.imageDescriptorIndex;
    }
    return materialDescriptorIndex;
}

#endif // MATERIAL_TEXTURE_BINDING_HLSLI
