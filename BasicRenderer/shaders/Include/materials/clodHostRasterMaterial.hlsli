#ifndef BR_CLOD_HOST_RASTER_MATERIAL_HLSLI
#define BR_CLOD_HOST_RASTER_MATERIAL_HLSLI

// BasicRenderer's implementation of the CLod raster-time material interface (CLodHost/clod_material_raster.hlsli): the raster
// flags, the alpha tests of the hardware and software rasterizers, and the displacement check culling classifies by.
//
// In BR a raster material is a row of the material tables (ClodHostRasterMaterial in clodHostMaterial.hlsli). The raster flags
// and the alpha tests read the row's coverage (clodHostCoverage.hlsli; docs/material/Materials_Cutover.md stage 10): the
// program's when the row is bound to one, else the description's. The displacement check reads the row's program displacement
// entry (clodProgramDisplacementEntry.hlsli; OP6.4), and the PerMaterialDataBuffer row only for terrain, the fixed path.
// The alpha tests ask texture streaming for nothing: what is seen asks through its material evaluation.
//
// A programmable coverage (class 3; Materials_Overhaul_Plan.md OP6.3b) is tested by its program: the program's coverage raster
// buckets (BrMaterialPrograms.cpp) compile this file with BR_MATERIALS_COVERAGE_PROGRAM and the program (MATERIAL_PROGRAM_FILE),
// and both hooks run its coverage slice (MaterialsEvaluateCoverageKernel) on the raster sample through the program host's raster
// sample mode (materials_program_host.hlsli MATERIALS_HOST_RASTER_SAMPLE). The bucket's defines ask the sample for what the
// coverage reads (CLOD_HOST_RASTER_SAMPLE_REQUIREMENTS). A row in such a bucket that is not live on a program tests its row.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/materialFlags.hlsli"
#include "include/materialTextureBinding.hlsli"
#include "include/materialUvTransform.hlsli"
#include "include/materials/clodHostCoverage.hlsli"
#include "include/materials/clodProgramDisplacementEntry.hlsli"
#include "CLodShaders/include/clodMaterialSlot.hlsli"
#include "CLodShaders/include/clodRasterSample.hlsli"
#if defined(BR_MATERIALS_COVERAGE_PROGRAM)
#define MATERIALS_HOST_RASTER_SAMPLE 1
#include "MaterialsShaders/include/surfaceTargets.hlsli"
// The program's file needs the slab table loaders; coverage reads no closure tables, and the raster passes declare none.
#ifndef SLAB_TABLE_GGX
#define SLAB_TABLE_GGX(i) (0.0f).xx
#define SLAB_TABLE_FON(i) (0.0f)
#define SLAB_TABLE_AVERAGE(i) (0.0f).xxxx
#define SLAB_TABLE_FUZZ(i) (0.0f).xxxx
#endif
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIAL_PROGRAM_FILE
#include "MaterialsShaders/include/materialKernel.hlsli"
#endif

// The per-slot raster flag table: the coverage row's, which a program row takes from the program's alpha mode and sidedness.
uint ClodHostRasterFlags(uint rasterMaterial)
{
    return ClodHostLoadCoverage(rasterMaterial).rasterFlags;
}

// Whether the material displaces its surface by enough to matter: Reyes takes the cluster, and ray tracing leaves it to raster.
// A row displacing through its program: once the program table marks its displacement live, by its binding's bound (OP6.4).
// Until then, and for a row with no displacing program, content is not displaced (stage 14b), so it is not a candidate: only
// terrain is, by its material row.
bool ClodHostHasMeaningfulDisplacement(uint rasterMaterial)
{
    const ClodProgramDisplacement program = ClodLoadProgramDisplacement(rasterMaterial);
    if (program.caseId != 0u)
    {
        return program.bound > 1e-5f;
    }
    StructuredBuffer<MaterialInfo> materialDataBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];
    const MaterialInfo materialInfo = materialDataBuffer[rasterMaterial];
    const bool terrainDisplacement = materialInfo.geometricDisplacementEnabled != 0u && (materialInfo.materialFlags & MATERIAL_TERRAIN) != 0u;
    const float displacementSpan = max(0.0f, materialInfo.geometricDisplacementMax - materialInfo.geometricDisplacementMin);
    return terrainDisplacement && displacementSpan > 1e-5f;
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

#if defined(BR_MATERIALS_COVERAGE_PROGRAM)
// The program's coverage at a raster sample whose gradients are filled: whether it is below the program's cutoff. instance is
// the row's program instance + 1 (MaterialsHostProgramInstance).
bool ClodHostProgramCoverageFailed(uint instance, CLodRasterSample sample)
{
    StructuredBuffer<MaterialsInstanceRow> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Rows)];
    MaterialsHostKernelInput input = (MaterialsHostKernelInput)0;
    input.geo = MaterialsHostRasterGeometryFromSample(sample);
    input.instanceRow = instance - 1u;
    return !MaterialsEvaluateCoverageKernel(input, rows[input.instanceRow]);
}
#endif

// The hardware rasterizer's coverage hook (clod.material.raster; buckets that test coverage, PSO_ALPHA_TEST): discards the pixel
// when the row's coverage at the sample's UV (the set ClodHostCoverageUvSet names) is below its cutoff. The UV gradients are the
// pixel's. The row asks the raster sample (CLodRasterSample) for nothing else. One coverage, as the software rasterizer
// (ClodHostAlphaTestFailed) and ray any-hit (ClodHostRayAlphaTransparent) compute it, tested once. In a programmable coverage's
// bucket the program decides, on the sample with the pixel's derivatives as its gradients.
void ClodHostRasterCoverage(CLodRasterSample sample)
{
#if defined(BR_MATERIALS_COVERAGE_PROGRAM)
    sample.gradients = 1u;
    sample.uvDx = ddx(sample.uv);
    sample.uvDy = ddy(sample.uv);
    sample.positionDx = ddx(sample.position);
    sample.positionDy = ddy(sample.position);
    [unroll]
    for (uint set = 0u; set < CLOD_RASTER_SAMPLE_MAX_UV_SETS; ++set)
    {
        sample.uvSetsDx[set] = ddx(sample.uvSets[set]);
        sample.uvSetsDy[set] = ddy(sample.uvSets[set]);
    }
    const uint instance = MaterialsHostProgramInstance(sample.rasterMaterial);
    if (instance != 0u)
    {
        if (ClodHostProgramCoverageFailed(instance, sample))
        {
            discard;
        }
        return;
    }
#endif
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
#if defined(BR_MATERIALS_COVERAGE_PROGRAM)
    uint programInstance; // MaterialsHostProgramInstance of the row: 0 tests the row
#endif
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
#if defined(BR_MATERIALS_COVERAGE_PROGRAM)
    material.programInstance = MaterialsHostProgramInstance(rasterMaterial);
#endif
    return material;
}

// Sampled with the texel's UV gradients (the sample's, which the software rasterizer fills), as the hardware raster's alpha test
// samples with its derivatives. Mip 0 cost a shadow texel covering many texture texels scattered, uncached samples. In a
// programmable coverage's bucket the program decides.
bool ClodHostAlphaTestFailed(ClodHostAlphaMaterial material, CLodRasterSample sample)
{
#if defined(BR_MATERIALS_COVERAGE_PROGRAM)
    if (material.programInstance != 0u)
    {
        return ClodHostProgramCoverageFailed(material.programInstance, sample);
    }
#endif
    float2 texcoords = sample.uv;
    float2 texcoordsDx = sample.uvDx;
    float2 texcoordsDy = sample.uvDy;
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
