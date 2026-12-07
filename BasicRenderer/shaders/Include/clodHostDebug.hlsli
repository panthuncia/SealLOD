#ifndef CLOD_HOST_DEBUG_HLSLI
#define CLOD_HOST_DEBUG_HLSLI

// BasicRenderer's implementation of CLodHost/clod_debug.hlsli: the debug mode is PerFrameBuffer.outputType, the modes are
// BasicRenderer's OUTPUT_* values, the target is Builtin::DebugVisualization, and the payload helpers are debugPayload.hlsli's.
// Everything is a macro naming BasicRenderer's own code, so CLod's debug output compiles exactly as BasicRenderer's.

#include "include/outputTypes.hlsli"
#include "include/debugPayload.hlsli"

#define ClodHostDebugMode(f) ((f).outputType)

#define CLOD_DEBUG_MODE_SW_RASTER OUTPUT_SW_RASTER
#define CLOD_DEBUG_MODE_ASSEMBLY_VOXEL_INHERITANCE OUTPUT_CLOD_ASSEMBLY_VOXEL_INHERITANCE
#define CLOD_DEBUG_MODE_ASSEMBLY_PARTS OUTPUT_CLOD_ASSEMBLY_PARTS
#define CLOD_DEBUG_MODE_TRANSPARENT_NODE_COUNT OUTPUT_TRANSPARENT_NODE_COUNT
#define CLOD_DEBUG_MODE_TRANSPARENT_DEPTH_COMPLEXITY OUTPUT_TRANSPARENT_DEPTH_COMPLEXITY
#define CLOD_DEBUG_MODE_TRANSPARENT_RESOLVED_SAMPLE_COUNT OUTPUT_TRANSPARENT_RESOLVED_SAMPLE_COUNT

#define ClodHostDebugTarget() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::DebugVisualization)]

#define ClodHostWriteDebugPixel WriteDebugPixel

#define ClodHostPackDebugUint PackDebugUint

#define ClodHostPackDebugFloat3 PackDebugFloat3

#define ClodHostDebugHashColor HashToColor

#define CLOD_DEBUG_NO_PAYLOAD uint2(DEBUG_SENTINEL, DEBUG_SENTINEL)

#endif // CLOD_HOST_DEBUG_HLSLI
