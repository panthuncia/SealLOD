#ifndef HOST_CLOD_MATERIAL_SHADE_HLSLI
#define HOST_CLOD_MATERIAL_SHADE_HLSLI

// The shade part of the CLod host material interface (clod.material.shade.v2): what a surface clod.material.resolve.v3
// evaluated (ClodHostSurface) looks like to light passing through it and to the camera. CLod's transparent passes (AVBOIT's
// occupancy, capture and shading rasters, the deep visibility resolve) ask it and hand the answers on as plain values; CLod
// keeps no light loop and no material model of its own.
//
//   ClodHostShadingOptions                                            the host's lighting switches (opaque to CLod)
//   ClodHostShadingOptions ClodHostMakeShadingOptions(bool shadowMap, bool punctualLights)
//                                                                     the switches a pass was given: whether the host's shadow
//                                                                     map answers occlusion, whether analytic lights are lit
//   float3 ClodHostSurfaceThrough(ClodHostSurface surface)            the throughput Q per channel: the share of light behind the
//                                                                     surface that passes straight through it (oit.fragment.v3's
//                                                                     "through"; callers saturate it); reads the surface alone
//   float3 ClodHostShadeSurface(ClodHostSurface surface, ClodCamera camera, uint2 pixel, bool isFrontFace,
//                               ClodHostShadingOptions options)       the radiance the surface sends towards the camera,
//                                                                     premultiplied by its coverage (oit.fragment.v3's
//                                                                     "premultipliedRadiance")
//
// The pass that calls ClodHostShadeSurface declares the interface (the resources the host's lighting reads); the throughput
// needs only what the resolve interface lists.
// BasicRenderer's implementation lives with its materials code (include/materials/clodHostShade.hlsli).

#include "include/materials/clodHostShade.hlsli"

#endif // HOST_CLOD_MATERIAL_SHADE_HLSLI
