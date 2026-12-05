#ifndef CLOD_HOST_DEBUG_HLSLI
#define CLOD_HOST_DEBUG_HLSLI

// BasicRenderer's implementation of host/clod_debug.hlsli: the debug mode is PerFrameBuffer.outputType, the modes are
// BasicRenderer's OUTPUT_* values, the target is Builtin::DebugVisualization, and the payload helpers are debugPayload.hlsli's.
// Everything is a macro naming BasicRenderer's own code, so CLod's debug output compiles exactly as BasicRenderer's.

#include "include/debugPayload.hlsli"

#define ClodHostDebugMode(f) ((f).outputType)

#define CLOD_DEBUG_MODE_SW_RASTER OUTPUT_SW_RASTER
#define CLOD_DEBUG_MODE_ASSEMBLY_VOXEL_INHERITANCE OUTPUT_CLOD_ASSEMBLY_VOXEL_INHERITANCE
#define CLOD_DEBUG_MODE_ASSEMBLY_PARTS OUTPUT_CLOD_ASSEMBLY_PARTS

#define ClodHostDebugTarget() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::DebugVisualization)]

#define ClodHostWriteDebugPixel WriteDebugPixel

#define ClodHostPackDebugUint PackDebugUint

#define ClodHostPackDebugFloat3 PackDebugFloat3

#define ClodHostDebugHashColor HashToColor

#endif // CLOD_HOST_DEBUG_HLSLI
