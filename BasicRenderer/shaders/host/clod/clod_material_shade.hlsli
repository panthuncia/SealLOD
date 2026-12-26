#ifndef HOST_CLOD_MATERIAL_SHADE_HLSLI
#define HOST_CLOD_MATERIAL_SHADE_HLSLI

// The shade part of the CLod host material interface (clod.material.shade): what a surface clod.material.resolve
// evaluated (ClodHostSurface) looks like to light passing through it and to the camera. CLod's transparent passes that shade
// (AVBOIT's shading raster, the deep visibility resolve) ask it and hand the answers on as plain values; CLod keeps no light
// loop and no material model of its own. AVBOIT's occupancy and capture rasters need only the throughput and take it from the
// resolve interface (ClodHostEvaluateThroughput) without making a surface.
//
//   ClodHostShadingOptions                                            the host's lighting switches (opaque to CLod)
//   ClodHostShadingOptions ClodHostMakeShadingOptions(bool shadowMap, bool punctualLights)
//                                                                     the switches a pass was given: whether the host's shadow
//                                                                     map answers occlusion, whether analytic lights are lit
//   float3 ClodHostSurfaceThrough(ClodHostSurface surface)            the throughput Q per channel: the share of light behind the
//                                                                     surface that passes straight through it (oit.fragment's
//                                                                     "through"; callers saturate it); reads the surface alone
//   float ClodHostSurfaceCoverage(ClodHostSurface surface)            the share of the pixel the surface covers; 0: nothing to
//                                                                     shade. A clear surface covers and has a throughput of 1
//   float3 ClodHostShadeSurface(ClodHostSurface surface, ClodCamera camera, uint2 pixel, bool isFrontFace,
//                               ClodHostShadingOptions options)       the radiance the surface sends towards the camera,
//                                                                     premultiplied by its coverage (oit.fragment's
//                                                                     "premultipliedRadiance")
//
// The pass that calls ClodHostShadeSurface declares the interface (the resources the host's lighting reads); the throughput
// needs only what the resolve interface lists.
// BasicRenderer's implementation lives with its materials code (include/materials/clodHostShade.hlsli).

#include "include/materials/clodHostShade.hlsli"

#endif // HOST_CLOD_MATERIAL_SHADE_HLSLI
