#ifndef BR_MATERIAL_DEBUG_VIEWS_HLSLI
#define BR_MATERIAL_DEBUG_VIEWS_HLSLI

// Where BasicRenderer shows the materials module's debug views (MaterialsShaders/include/materialDebug.hlsli): the views are
// BasicRenderer output types (PerFrameBuffer.outputType), written to Builtin::DebugVisualization in debugPayload.hlsli's
// packing. Writers declare both (the deferred pass and the terrain evaluation's debug variants do). Host code only: the module
// calls none of it.

#include "include/outputTypes.hlsli"
#include "include/cbuffers.hlsli"
#include "include/debugPayload.hlsli"
#include "MaterialsShaders/include/materialDebug.hlsli"

uint BrMaterialDebugView()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    switch (perFrame.outputType)
    {
    case OUTPUT_NORMAL:
        return MATERIALS_DEBUG_VIEW_NORMAL;
    case OUTPUT_ALBEDO:
        return MATERIALS_DEBUG_VIEW_BASE_COLOR;
    case OUTPUT_METALLIC:
        return MATERIALS_DEBUG_VIEW_METALLIC;
    case OUTPUT_ROUGHNESS:
        return MATERIALS_DEBUG_VIEW_ROUGHNESS;
    case OUTPUT_EMISSIVE:
        return MATERIALS_DEBUG_VIEW_EMISSIVE;
    case OUTPUT_AO:
        return MATERIALS_DEBUG_VIEW_AO;
    case OUTPUT_TERRAIN_GEOMETRIC_HEIGHT:
        return MATERIALS_DEBUG_VIEW_GEOMETRIC_HEIGHT;
    case OUTPUT_MATERIAL_SELECTED_MIP:
        return MATERIALS_DEBUG_VIEW_SELECTED_MIP;
    case OUTPUT_PARALLAX_PIXELS:
        return MATERIALS_DEBUG_VIEW_PARALLAX_PIXELS;
    case OUTPUT_MATERIAL_PROVIDER_DEFAULTS:
        return MATERIALS_DEBUG_VIEW_PROVIDER_DEFAULTS;
    default:
        return MATERIALS_DEBUG_VIEW_NONE;
    }
}

void BrWriteMaterialDebugValue(uint2 pixel, float3 value)
{
    RWTexture2D<uint2> debugTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::DebugVisualization)];
    WriteDebugPixel(debugTexture, pixel, PackDebugFloat3(value));
}

void BrWriteMaterialDebugMip(uint2 pixel, uint mip, uint maxMip)
{
    RWTexture2D<uint2> debugTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::DebugVisualization)];
    WriteDebugPixel(debugTexture, pixel, PackDebugUint2(mip, maxMip));
}

#endif // BR_MATERIAL_DEBUG_VIEWS_HLSLI
