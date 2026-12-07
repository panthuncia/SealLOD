#ifndef BR_OIT_DEBUG_HLSLI
#define BR_OIT_DEBUG_HLSLI

// BasicRenderer's implementation of the transparency debug interface (OitHost/oit_debug.hlsli): the value goes into the renderer's
// debug visualization target (OitIn::DebugTarget, bound to Builtin::DebugVisualization by MakeBrOitBindings) as a float payload,
// which the debug resolve shows for the OUTPUT_TRANSPARENT_VBOIT_* outputs (BrOitDebugView maps them to the module's views).

#include "include/debugPayload.hlsli"

void OitHostWriteDebugValue(uint2 pixel, float value)
{
    RWTexture2D<uint2> target = ResourceDescriptorHeap[ResourceDescriptorIndex(OitIn::DebugTarget)];
    WriteDebugPixel(target, pixel, PackDebugFloat1(value));
}

#endif // BR_OIT_DEBUG_HLSLI
