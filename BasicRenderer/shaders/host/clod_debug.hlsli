#ifndef HOST_CLOD_DEBUG_HLSLI
#define HOST_CLOD_DEBUG_HLSLI

// The CLod host debug interface: CLod's debug views write a 64-bit payload per pixel into a host debug target, and the
// host chooses which view is active and decodes the payload. Everything CLod reads or writes for debugging goes through
// these names. The host supplies them (as functions or macros); BasicRenderer's implementation is include/clodHostDebug.hlsli.
//
// Debug mode (compare it against the CLOD_DEBUG_MODE_* values; the host supplies the values, any other value means no CLod view):
//   uint ClodHostDebugMode(ClodFrameConstants frame)     the active debug view, from the frame's constants
//   CLOD_DEBUG_MODE_SW_RASTER                            mark pixels drawn by software raster (payload: uint, 1 = cluster
//                                                        software raster, 2 = voxel software raster)
//   CLOD_DEBUG_MODE_ASSEMBLY_VOXEL_INHERITANCE           colour pixels by assembly role (payload: float3 colour)
//   CLOD_DEBUG_MODE_ASSEMBLY_PARTS                       identify assembly parts (payload: uint id the host hashes to a colour)
//   CLOD_DEBUG_MODE_TRANSPARENT_NODE_COUNT               deep visibility: fragments per pixel (payload: uint)
//   CLOD_DEBUG_MODE_TRANSPARENT_DEPTH_COMPLEXITY         deep visibility: their count as a heatmap (payload: float3 colour)
//   CLOD_DEBUG_MODE_TRANSPARENT_RESOLVED_SAMPLE_COUNT    deep visibility: fragments resolved (payload: uint)
//
// Target and payload:
//   RWTexture2D<uint2> ClodHostDebugTarget()             the debug target, one uint2 payload per pixel
//   void ClodHostWriteDebugPixel(RWTexture2D<uint2> target, uint2 pixel, uint2 payload)
//   uint2 ClodHostPackDebugUint(uint v)
//   uint2 ClodHostPackDebugFloat3(float3 v)
//   float3 ClodHostDebugHashColor(uint v)                a deterministic colour for an id, in [0, 1]
//   CLOD_DEBUG_NO_PAYLOAD                                the payload of a pixel the view leaves empty

#include "include/clodHostDebug.hlsli"

#endif // HOST_CLOD_DEBUG_HLSLI
