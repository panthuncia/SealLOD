#ifndef BR_CLOD_HOST_RAY_MATERIAL_HLSLI
#define BR_CLOD_HOST_RAY_MATERIAL_HLSLI

// BasicRenderer's implementation of the CLod ray tracing material interface (CLodHost/clod_material_ray.hlsli): the any-hit alpha
// test, micromap identities, and the streaming requests that keep ray alpha tests' mips resident.
//
// A raster material is a row of BR's material tables (clodHostMaterial.hlsli). The alpha test reads the row's coverage
// (MaterialCoverageInfo, docs/material/Materials_Cutover.md stage 10): the program's when the row is bound to one, else the
// description's. Path hits (CLOD_RESOLVE_PATH_HIT, pathTrace.lib.hlsl) record streaming feedback from primary hits here, as
// before: CLod has no say in what streams.
//
// A programmable coverage (class 3; Materials_Overhaul_Plan.md OP6.3c, §16 item 6) cannot run a program of its own inside a ray
// query loop. A pass that traces compiles the coverage dispatch instead (MATERIALS_COVERAGE_DISPATCH, BrMaterialPrograms.h: a
// generated switch over the programmable coverages the process has bound), and a row whose record names a coverage case
// (materialRowRecord.hlsli) is tested by its program's coverage on the hit's raster sample, through the program host's raster
// sample mode. A pass whose dispatch lacks the case (it builds the next one) tests the row's coverage row (Materials_Cutover.md
// W16).

#include "include/structs.hlsli"
#include "include/utilities.hlsli"
#include "include/materialTextureStreaming.hlsli"
#include "include/materialFlags.hlsli"
#include "include/clodAlphaCutoff.hlsli"
#include "include/clodRayTracingAlpha.hlsli"
#include "include/materialUvTransform.hlsli"
#include "include/materials/clodHostCoverage.hlsli"
#include "CLodShaders/include/clodMaterialSlot.hlsli"
#include "CLodShaders/include/clodRasterSample.hlsli"
#if defined(MATERIALS_COVERAGE_DISPATCH)
#if !CLOD_RASTER_SAMPLE_WANTS(CLOD_RASTER_SAMPLE_POSITION) || !CLOD_RASTER_SAMPLE_WANTS(CLOD_RASTER_SAMPLE_INSTANCE)
#error clodHostRayMaterial.hlsli: the coverage dispatch needs every raster sample field (BrMaterialCoverageDispatchDefines)
#endif
#include "include/materials/materialRowRecord.hlsli"
#define MATERIALS_HOST_RASTER_SAMPLE 1
#include "MaterialsShaders/include/surfaceTargets.hlsli"
// The programs' files need the slab table loaders; coverage reads no closure tables. A pass that lights (the path tracer)
// includes slabTableLoads.hlsli first: the slab tables' functions take whichever loaders come first (pathTrace.lib.hlsl).
#ifndef SLAB_TABLE_GGX
#define SLAB_TABLE_GGX(i) (0.0f).xx
#define SLAB_TABLE_FON(i) (0.0f)
#define SLAB_TABLE_AVERAGE(i) (0.0f).xxxx
#define SLAB_TABLE_FUZZ(i) (0.0f).xxxx
#endif
#ifndef MATERIALS_PROGRAM_HOST_FILE
#define MATERIALS_PROGRAM_HOST_FILE "MaterialsHost/materials_program_host.hlsli"
#endif
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIALS_COVERAGE_DISPATCH
#endif

#ifndef CLOD_RT_FIXED_ALPHA_MIP
#define CLOD_RT_FIXED_ALPHA_MIP 0
#endif

// Materials reach their real image through streaming, as raster's alpha test does. Normally it has no say in what streams in,
// since raster asks for what it draws. With no raster, a leaf rejected by a low mip would never reach the closest hit that asks
// for a better one, so primary rays ask here as well.
// testMip: the cluster has micromaps, so its any-hit answers must be theirs. A cluster without them (merge hierarchy
// node geometry has none yet) samples the footprint's mip instead: asking every primary hit for the test mip keeps
// distant foliage textures at full resolution.
float ClodHostRtSampleAlpha(uint textureIndex, uint samplerIndex, uint streamingTextureID, float2 uv, float footprintUv, bool testMip, uint channel)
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
    return fixedImage.SampleLevel(fixedSampler, uv, float(alphaImage.mip))[channel];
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
    return image.SampleLevel(imageSampler, uv, mipLevel)[channel];
}

// The raster sample bits a hit fills for the material (clodRasterSample.hlsli): what its programmable coverage reads, while the
// row is bound to one and the pass has the dispatch; nothing otherwise.
uint ClodHostRaySampleRequirements(uint rasterMaterial)
{
#if defined(MATERIALS_COVERAGE_DISPATCH)
    return BrLoadMaterialRowRecord(rasterMaterial).coverage.y;
#else
    return 0u;
#endif
}

// The any-hit alpha test: whether the material is transparent at the sample's uv (the set ClodHostCoverageUvSet names).
// footprintUv is the ray cone's footprint in the triangle's UV space; testMip says the cluster has micromaps, whose answers
// any-hit must reproduce (see ClodHostRtSampleAlpha). A programmable coverage tests its program (above).
bool ClodHostRayAlphaTransparent(CLodRasterSample sample, float footprintUv, bool testMip)
{
    const uint rasterMaterial = sample.rasterMaterial;
#if defined(MATERIALS_COVERAGE_DISPATCH)
    const BrMaterialRowRecord record = BrLoadMaterialRowRecord(rasterMaterial);
    if (record.coverage.x != 0u && record.binding.x != 0u)
    {
        StructuredBuffer<MaterialsInstanceRow> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Rows)];
        MaterialsHostKernelInput input = (MaterialsHostKernelInput)0;
        input.geo = MaterialsHostRasterGeometryFromSample(sample);
        input.instanceRow = record.binding.x - 1u;
        const MaterialsInstanceRow row = rows[input.instanceRow];
        bool covered;
        if (MaterialsCoverageDispatch(record.coverage.x, MaterialsHostFetch(input, row, 0u), row, covered))
        {
            return !covered;
        }
    }
#endif
    const float2 uv = sample.uv;
    const MaterialCoverageInfo coverage = ClodHostLoadCoverage(rasterMaterial);
    // The row's UV transform. Its micromaps were baked with it (OP6.2).
    const float2 materialUv = ApplyMaterialUvTransformToUv(coverage.uvTransformLinearDelta, coverage.uvTransformOffset, uv);
    const float materialFootprintUv = footprintUv * MaterialUvTransformFootprintScale(coverage.uvTransformLinearDelta);
    const uint reads = coverage.reads & MATERIAL_COVERAGE_READ_COUNT_MASK;
    float alpha = coverage.factor;
    if (reads > 0u) {
        alpha *= ClodHostRtSampleAlpha(coverage.read0.x, coverage.read0.y, coverage.read0.z, materialUv, materialFootprintUv, testMip,
            ClodHostCoverageChannel(coverage, 0u));
    }
    if (reads > 1u) {
        alpha *= ClodHostRtSampleAlpha(coverage.read1.x, coverage.read1.y, coverage.read1.z, materialUv, materialFootprintUv, testMip,
            ClodHostCoverageChannel(coverage, 1u));
    }
    return !CLodRtAlphaIsOpaque(alpha, coverage.cutoff);
}

// The identity of the opacity micromaps baked offline for the row's coverage (CLodOpacityMicromapCache.h; BasicRenderer's
// MaterialCoverageOmmIdentity), else 0.
uint ClodHostOmmIdentity(uint rasterMaterial)
{
    return ClodHostLoadCoverage(rasterMaterial).ommIdentity;
}

// What a ray tracing instance drawing the material adds to a ray's hit group index. BasicRenderer has one set of hit groups:
// every material shades in its program's group, which ray generation selects (pathTrace.lib.hlsl PathTraceProgramGroup).
uint ClodHostRayHitGroupContribution(uint rasterMaterial)
{
    return 0u;
}

void ClodHostRequestRayAlphaTestMip(uint textureIndex, uint streamingTextureID)
{
    if (streamingTextureID != 0u) {
        const CLodRtAlphaImage image = CLodRtResolveAlphaImage(textureIndex, streamingTextureID);
        RecordTextureStreamingFeedbackRequestedTopMip(LoadTextureStreamingInfo(streamingTextureID), streamingTextureID, image.absoluteMip);
    }
}

// Asks streaming for each coverage texture's test mip (clodRayTracingAlpha.hlsli), for an alpha-tested instance in the BVH.
void ClodHostRequestRayAlphaTestMips(uint rasterMaterial)
{
    const MaterialCoverageInfo coverage = ClodHostLoadCoverage(rasterMaterial);
    const uint reads = coverage.reads & MATERIAL_COVERAGE_READ_COUNT_MASK;
    if (reads > 0u) {
        ClodHostRequestRayAlphaTestMip(coverage.read0.x, coverage.read0.z);
    }
    if (reads > 1u) {
        ClodHostRequestRayAlphaTestMip(coverage.read1.x, coverage.read1.z);
    }
}

#endif // BR_CLOD_HOST_RAY_MATERIAL_HLSLI
