#ifndef BR_CLOD_HOST_RASTER_MATERIAL_HLSLI
#define BR_CLOD_HOST_RASTER_MATERIAL_HLSLI

// BasicRenderer's implementation of the CLod raster-time material interface (CLodHost/clod_material_raster.hlsli): the raster
// flags, the alpha tests of the hardware and software rasterizers, and the displacement check culling classifies by.
//
// In BR a raster material is a row of the material tables (ClodHostRasterMaterial in clodHostMaterial.hlsli). The raster flags
// and the alpha tests read the row's coverage (clodHostCoverage.hlsli; docs/material/Materials_Cutover.md stage 10): the
// program's when the row is bound to one, else the description's. The displacement check reads the PerMaterialDataBuffer row.
// The alpha tests ask texture streaming for nothing: what is seen asks through its material evaluation.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/materialFlags.hlsli"
#include "include/materialTextureBinding.hlsli"
#include "include/materialUvTransform.hlsli"
#include "include/materials/clodHostCoverage.hlsli"
#include "CLodShaders/include/clodMaterialSlot.hlsli"
#include "CLodShaders/include/clodRasterSample.hlsli"

// The per-slot raster flag table: the coverage row's, which a program row takes from the program's alpha mode and sidedness.
uint ClodHostRasterFlags(uint rasterMaterial)
{
    return ClodHostLoadCoverage(rasterMaterial).rasterFlags;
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

// The hardware rasterizer's coverage hook (clod.material.raster; buckets that test coverage, PSO_ALPHA_TEST): discards the pixel
// when the row's coverage at the sample's UV (the set ClodHostCoverageUvSet names) is below its cutoff. The UV gradients are the
// pixel's. The row asks the raster sample (CLodRasterSample) for nothing else. One coverage, as the software rasterizer
// (ClodHostAlphaTestFailed) and ray any-hit (ClodHostRayAlphaTransparent) compute it, tested once.
void ClodHostRasterCoverage(CLodRasterSample sample)
{
    const MaterialCoverageInfo coverage = ClodHostLoadCoverage(sample.rasterMaterial);
    float2 texcoords = sample.uv;
    float2 dTexcoordsDx = ddx(texcoords);
    float2 dTexcoordsDy = ddy(texcoords);
    texcoords = ApplyMaterialUvTransformToUv(coverage.uvTransformLinearDelta, coverage.uvTransformOffset, texcoords);
    dTexcoordsDx = ApplyMaterialUvTransformToGradient(coverage.uvTransformLinearDelta, dTexcoordsDx);
    dTexcoordsDy = ApplyMaterialUvTransformToGradient(coverage.uvTransformLinearDelta, dTexcoordsDy);

    const uint reads = coverage.reads & MATERIAL_COVERAGE_READ_COUNT_MASK;
    float alpha = coverage.factor;
    if (reads > 0u)
    {
        SamplerState samplerState = SamplerDescriptorHeap[NonUniformResourceIndex(coverage.read0.y)];
        alpha *= SampleAlphaTestMaterialTexture2DGrad(coverage.read0.x, samplerState, coverage.read0.z, texcoords, dTexcoordsDx,
            dTexcoordsDy)[ClodHostCoverageChannel(coverage, 0u)];
    }
    if (reads > 1u)
    {
        SamplerState samplerState = SamplerDescriptorHeap[NonUniformResourceIndex(coverage.read1.y)];
        alpha *= SampleAlphaTestMaterialTexture2DGrad(coverage.read1.x, samplerState, coverage.read1.z, texcoords, dTexcoordsDx,
            dTexcoordsDy)[ClodHostCoverageChannel(coverage, 1u)];
    }

    if (alpha < coverage.cutoff)
    {
        discard;
    }
}

// The software rasterizer's alpha test, in two steps: what it loads once per cluster (a thread group is one cluster, so this is
// uniform across the wave), then the test per covered sample.
struct ClodHostAlphaMaterial
{
    uint reads;     // MaterialCoverageInfo.reads
    float factor;
    float cutoff;
    uint texture0;  // the images the textures' streaming rows publish, as the hardware rasterizer's alpha test samples
    uint sampler0;
    uint texture1;
    uint sampler1;
    float4 uvTransformLinearDelta;
    float2 uvTransformOffset;
};

ClodHostAlphaMaterial ClodHostLoadAlphaMaterial(uint rasterMaterial)
{
    const MaterialCoverageInfo coverage = ClodHostLoadCoverage(rasterMaterial);
    ClodHostAlphaMaterial material;
    material.reads = coverage.reads;
    material.factor = coverage.factor;
    material.cutoff = coverage.cutoff;
    material.texture0 = ResolveMaterialTextureDescriptor(coverage.read0.x, coverage.read0.z);
    material.sampler0 = coverage.read0.y;
    material.texture1 = ResolveMaterialTextureDescriptor(coverage.read1.x, coverage.read1.z);
    material.sampler1 = coverage.read1.y;
    material.uvTransformLinearDelta = coverage.uvTransformLinearDelta;
    material.uvTransformOffset = coverage.uvTransformOffset;
    return material;
}

// Sampled with the texel's UV gradients, as the hardware raster's alpha test samples with its
// derivatives. Mip 0 cost a shadow texel covering many texture texels scattered, uncached samples.
bool ClodHostAlphaTestFailed(ClodHostAlphaMaterial material, float2 texcoords, float2 texcoordsDx, float2 texcoordsDy)
{
    float alpha = material.factor;
    texcoords = ApplyMaterialUvTransformToUv(material.uvTransformLinearDelta, material.uvTransformOffset, texcoords);
    texcoordsDx = ApplyMaterialUvTransformToGradient(material.uvTransformLinearDelta, texcoordsDx);
    texcoordsDy = ApplyMaterialUvTransformToGradient(material.uvTransformLinearDelta, texcoordsDy);

    const uint reads = material.reads & MATERIAL_COVERAGE_READ_COUNT_MASK;
    if (reads > 0u)
    {
        Texture2D<float4> texture = ResourceDescriptorHeap[material.texture0];
        SamplerState samplerState = SamplerDescriptorHeap[material.sampler0];
        alpha *= texture.SampleGrad(samplerState, texcoords, texcoordsDx, texcoordsDy)[(material.reads >> MATERIAL_COVERAGE_CHANNEL_SHIFT) & 3u];
    }
    if (reads > 1u)
    {
        Texture2D<float4> texture = ResourceDescriptorHeap[material.texture1];
        SamplerState samplerState = SamplerDescriptorHeap[material.sampler1];
        alpha *= texture.SampleGrad(samplerState, texcoords, texcoordsDx, texcoordsDy)[(material.reads >> (MATERIAL_COVERAGE_CHANNEL_SHIFT + 2u)) & 3u];
    }

    return alpha < material.cutoff;
}

#endif // BR_CLOD_HOST_RASTER_MATERIAL_HLSLI
