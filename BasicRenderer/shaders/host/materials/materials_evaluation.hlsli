#ifndef HOST_MATERIALS_EVALUATION_HLSLI
#define HOST_MATERIALS_EVALUATION_HLSLI

// BasicRenderer's pixel resolve for the module's material evaluation (MaterialsShaders/include/materialEvaluation.hlsli):
// CLod's visibility fetch reconstructs the pixel's geometry and evaluates its material on it (clodResolveCommon.hlsli calls
// the module's MaterialEvaluateAtGeometry), and the debug output types add their views after the surface write.
//
// Material evaluation programs read the resolved texture table (materialTextureBinding.hlsli) and the material's binding span
// (materialBindingSpan.hlsli). A writer that wants neither (terrain region evaluation) defines
// MATERIALS_HOST_NO_EVALUATION_DEFAULTS before it includes the module's evaluation header.
#if !defined(MATERIALS_HOST_NO_EVALUATION_DEFAULTS)
// 0 keeps the binding but resolves through the streaming rows, for A/B with pso.recompile.
#ifndef MATERIAL_EVAL_RESOLVED_TEXTURE_TABLE
#define MATERIAL_EVAL_RESOLVED_TEXTURE_TABLE 1
#endif
#define MATERIAL_EVAL_BINDING_SPANS 1
#endif

// Terrain variants (PSO_TERRAIN) carry the terrain's own surface, not MaterialInputs (Materials_Cutover.md C5), and write it
// themselves through the module's encoder (terrainSurfaceWrite.hlsli).
#if defined(PSO_TERRAIN)
#define MATERIALS_HOST_SURFACE_WRITE "include/materials/terrainSurfaceWrite.hlsli"
#endif

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/visUtilCommon.hlsli"
#include "include/clodResolveCommon.hlsli"
#include "include/debugPayload.hlsli"
#include "include/canonicalSurfaceDebug.hlsli"

// The debug sample: a superset of the colour sample (motion and material), which the debug views read further.
typedef ClodGBufferDebugSample MaterialsHostPixelSample;

bool MaterialsHostResolveColorPixel(uint2 pixel, uint64_t visibility, out MaterialsHostPixelSample sample)
{
    sample = (MaterialsHostPixelSample)0;
    ClodGBufferColorSample color;
    if (!ResolveClodGBufferColorSampleFromVisKey(visibility, pixel, color))
    {
        return false;
    }
    sample.motionVector = color.motionVector;
    CLOD_COPY_SAMPLE_MATERIAL(sample, color);
    return true;
}

bool MaterialsHostResolvePixel(uint2 pixel, uint64_t visibility, out MaterialsHostPixelSample sample)
{
#if defined(VISUTIL_COLOR_ONLY_GBUFFER_EVAL)
    return MaterialsHostResolveColorPixel(pixel, visibility, sample);
#else
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (perFrame.outputType == OUTPUT_COLOR)
    {
        return MaterialsHostResolveColorPixel(pixel, visibility, sample);
    }
    return ResolveClodGBufferDebugSampleFromVisKey(visibility, pixel, sample);
#endif
}

void MaterialsHostFinishPixel(uint2 pixel, uint64_t visibility, MaterialsHostPixelSample sample)
{
#if !defined(VISUTIL_COLOR_ONLY_GBUFFER_EVAL)
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (perFrame.outputType != OUTPUT_COLOR)
    {
        WriteCanonicalSurfaceDebugPixel(pixel, visibility, perFrame.outputType, sample);
    }
#endif
}

#endif // HOST_MATERIALS_EVALUATION_HLSLI
