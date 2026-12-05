#ifndef BR_CLOD_HOST_RASTER_MATERIAL_HLSLI
#define BR_CLOD_HOST_RASTER_MATERIAL_HLSLI

// BasicRenderer's implementation of the CLod raster-time material interface (host/clod_material_raster.hlsli): the raster
// flags, the alpha tests of the hardware and software rasterizers, and the displacement check culling classifies by.
//
// In BR a raster material is the material's PerMaterialDataBuffer row (ClodHostRasterMaterial in clodHostMaterial.hlsli).
// Every function here reads that row as the code it replaced read it, in the same order, so results are bit-identical.
// The alpha tests ask texture streaming for nothing: what is seen asks through its material evaluation.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/materialFlags.hlsli"
#include "include/materialTextureBinding.hlsli"
#include "include/clod/clodMaterialSlot.hlsli"

// The raster material of a drawing mesh's own record, for passes that hold its PerMeshBuffer row already (Reyes, ray tracing
// coverage). Equal to ClodHostRasterMaterial(CLodMeshMaterialSlot(row)) without reading the record again.
uint ClodHostRasterMaterialFromMesh(PerMeshBuffer perMesh)
{
    return perMesh.materialDataIndex;
}

uint ClodHostRasterFlagsFromMaterialFlags(uint materialFlags)
{
    uint flags = 0u;
    if ((materialFlags & MATERIAL_ALPHA_TEST) != 0u)
    {
        flags |= CLOD_RASTER_FLAG_ALPHA_TEST;
    }
    if ((materialFlags & MATERIAL_DOUBLE_SIDED) != 0u)
    {
        flags |= CLOD_RASTER_FLAG_DOUBLE_SIDED;
    }
    if ((materialFlags & MATERIAL_TERRAIN) != 0u)
    {
        flags |= CLOD_RASTER_FLAG_TERRAIN;
    }
    return flags;
}

// The per-slot raster flag table, read from the material's own flags.
uint ClodHostRasterFlags(uint rasterMaterial)
{
    StructuredBuffer<MaterialInfo> materialDataBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    return ClodHostRasterFlagsFromMaterialFlags(materialDataBuffer[rasterMaterial].materialFlags);
}

// Whether the material displaces its surface by enough to matter: Reyes takes the cluster, and ray tracing leaves it to raster.
bool ClodHostHasMeaningfulDisplacement(uint rasterMaterial)
{
    StructuredBuffer<MaterialInfo> materialDataBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    const MaterialInfo materialInfo = materialDataBuffer[rasterMaterial];

    const bool displacementEnabled =
        materialInfo.geometricDisplacementEnabled != 0u &&
        (((materialInfo.materialFlags & MATERIAL_TERRAIN) != 0u) ||
         (((materialInfo.materialFlags & MATERIAL_GEOMETRIC_DISPLACEMENT) != 0u) &&
          ((materialInfo.materialFlags & MATERIAL_HEIGHT_FROM_BASE_ALPHA) == 0u)));
    const float displacementSpan = max(0.0f, materialInfo.geometricDisplacementMax - materialInfo.geometricDisplacementMin);
    return displacementEnabled && displacementSpan > 1e-5f;
}

float4 SampleAlphaTestMaterialTexture2DGrad(
    uint directTextureDescriptorIndex,
    SamplerState samplerState,
    uint streamingTextureID,
    float2 uv,
    float2 dUVdx,
    float2 dUVdy)
{
    uint resolvedTextureDescriptorIndex = directTextureDescriptorIndex;
    TextureStreamingGPUInfo streamingInfo = (TextureStreamingGPUInfo)0;
    bool hasStreamingInfo = streamingTextureID != 0u;
    if (hasStreamingInfo)
    {
        streamingInfo = LoadTextureStreamingInfo(streamingTextureID);
        if (streamingInfo.imageDescriptorIndex != 0xffffffffu)
        {
            resolvedTextureDescriptorIndex = streamingInfo.imageDescriptorIndex;
        }
    }

    // Alpha tests (depth, shadow and visibility raster) ask for nothing: their fragments include overdraw and shadow
    // texels. What is seen asks through its material evaluation, and alpha-tested textures keep the minimum resident
    // size that holds their coverage (AlphaTestedMaterialTextureMaxResidentTopMip).
    Texture2D<float4> texture = ResourceDescriptorHeap[
        NonUniformResourceIndex(resolvedTextureDescriptorIndex)];
    return texture.SampleGrad(samplerState, uv, dUVdx, dUVdy);
}

// The hardware rasterizer's pixel alpha test: discards the pixel when the material's coverage at texcoords is below its cutoff.
// The UV gradients are the pixel's. The base colour test applies to alpha-tested and blended variants (PSO_ALPHA_TEST,
// PSO_BLEND); the opacity texture's always does.
void ClodHostAlphaTest(uint rasterMaterial, float2 texcoords)
{
    StructuredBuffer<MaterialInfo> materialDataBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    MaterialInfo materialInfo = materialDataBuffer[rasterMaterial];
    uint materialFlags = materialInfo.materialFlags;
    float2 dTexcoordsDx = ddx(texcoords);
    float2 dTexcoordsDy = ddy(texcoords);
    TransformMaterialUvAndGradients(materialInfo, texcoords, dTexcoordsDx, dTexcoordsDy);

    float4 baseColor = materialInfo.baseColorFactor;

    if (materialFlags & MATERIAL_BASE_COLOR_TEXTURE)
    {
        SamplerState baseColorSamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.baseColorSamplerIndex)];
        float4 sampledColor = SampleAlphaTestMaterialTexture2DGrad(
            materialInfo.baseColorTextureIndex,
            baseColorSamplerState,
            materialInfo.baseColorStreamingTextureID,
            texcoords,
            dTexcoordsDx,
            dTexcoordsDy);
#if defined(PSO_ALPHA_TEST) || defined (PSO_BLEND)
        if (baseColor.a * sampledColor.a < materialInfo.alphaCutoff){
            discard;
        }
#endif // PSO_ALPHA_TEST || PSO_BLEND
    }

    if (materialFlags & MATERIAL_OPACITY_TEXTURE)
    {
        SamplerState opacitySamplerState = SamplerDescriptorHeap[NonUniformResourceIndex(materialInfo.opacitySamplerIndex)];
        float4 opacitySample = SampleAlphaTestMaterialTexture2DGrad(
            materialInfo.opacityTextureIndex,
            opacitySamplerState,
            materialInfo.opacityStreamingTextureID,
            texcoords,
            dTexcoordsDx,
            dTexcoordsDy);
        float opacity = opacitySample.a;
        baseColor.a *= opacity;
        if (baseColor.a < materialInfo.alphaCutoff)
        {
            discard;
        }
    }
}

// The software rasterizer's alpha test, in two steps: what it loads once per cluster (a thread group is one cluster, so this is
// uniform across the wave), then the test per covered sample.
struct ClodHostAlphaMaterial
{
    uint materialFlags;
    float baseAlpha;
    float alphaCutoff;
    uint baseColorTextureIndex;
    uint baseColorSamplerIndex;
    uint opacityTextureIndex;
    uint opacitySamplerIndex;
    float4 uvTransformLinearDelta; // The material's KHR_texture_transform (materialUvTransform.hlsli).
    float2 uvTransformOffset;
};

ClodHostAlphaMaterial ClodHostLoadAlphaMaterial(uint rasterMaterial)
{
    StructuredBuffer<MaterialInfo> materialDataBuffer =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    const MaterialInfo materialInfo = materialDataBuffer[rasterMaterial];

    ClodHostAlphaMaterial material;
    material.materialFlags = materialInfo.materialFlags;
    material.baseAlpha = materialInfo.baseColorFactor.a;
    material.alphaCutoff = materialInfo.alphaCutoff;
    // The images the textures' streaming rows publish, as the hardware rasterizer's alpha test samples.
    material.baseColorTextureIndex = ResolveMaterialTextureDescriptor(
        materialInfo.baseColorTextureIndex, materialInfo.baseColorStreamingTextureID);
    material.baseColorSamplerIndex = materialInfo.baseColorSamplerIndex;
    material.opacityTextureIndex = ResolveMaterialTextureDescriptor(
        materialInfo.opacityTextureIndex, materialInfo.opacityStreamingTextureID);
    material.opacitySamplerIndex = materialInfo.opacitySamplerIndex;
    material.uvTransformLinearDelta = materialInfo.uvTransformLinearDelta;
    material.uvTransformOffset = materialInfo.uvTransformOffset;
    return material;
}

// Sampled with the texel's UV gradients, as the hardware raster's alpha test samples with its
// derivatives. Mip 0 cost a shadow texel covering many texture texels scattered, uncached samples.
bool ClodHostAlphaTestFailed(ClodHostAlphaMaterial material, float2 texcoords, float2 texcoordsDx, float2 texcoordsDy)
{
    float alpha = material.baseAlpha;
    texcoords = ApplyMaterialUvTransformToUv(material.uvTransformLinearDelta, material.uvTransformOffset, texcoords);
    texcoordsDx = ApplyMaterialUvTransformToGradient(material.uvTransformLinearDelta, texcoordsDx);
    texcoordsDy = ApplyMaterialUvTransformToGradient(material.uvTransformLinearDelta, texcoordsDy);

    if ((material.materialFlags & MATERIAL_BASE_COLOR_TEXTURE) != 0u)
    {
        Texture2D<float4> baseColorTexture = ResourceDescriptorHeap[material.baseColorTextureIndex];
        SamplerState baseColorSamplerState = SamplerDescriptorHeap[material.baseColorSamplerIndex];
        alpha *= baseColorTexture.SampleGrad(baseColorSamplerState, texcoords, texcoordsDx, texcoordsDy).a;
    }

    if ((material.materialFlags & MATERIAL_OPACITY_TEXTURE) != 0u)
    {
        Texture2D<float4> opacityTexture = ResourceDescriptorHeap[material.opacityTextureIndex];
        SamplerState opacitySamplerState = SamplerDescriptorHeap[material.opacitySamplerIndex];
        alpha *= opacityTexture.SampleGrad(opacitySamplerState, texcoords, texcoordsDx, texcoordsDy).a;
    }

    return alpha < material.alphaCutoff;
}

#endif // BR_CLOD_HOST_RASTER_MATERIAL_HLSLI
