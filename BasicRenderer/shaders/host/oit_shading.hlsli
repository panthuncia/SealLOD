#ifndef HOST_OIT_SHADING_HLSLI
#define HOST_OIT_SHADING_HLSLI

// The transparency module's host shading interface (oit.shading.v1): the host turns a surface sample into the values
// order-independent transparency accumulates (radiance, alpha, the tint chromatic extinction uses). The transparency code
// and the geometry providers that feed it (CLod's transparent raster, deep visibility) keep no light loop of their own;
// everything they read for shading goes through these names. The host supplies them (as functions or macros);
// BasicRenderer's implementation is include/oit/brOitShading.hlsli.
//
// Types (opaque to the caller; only passed back to the host):
//   OitSurface              an evaluated surface sample. A geometry provider passes its own host surface here: CLod
//                           passes ClodHostSurface (host/clod_material_resolve.hlsli), so a host implementing both
//                           interfaces makes them the same type (BR: ClodShadingSample)
//   OitShadingPoint         the surface prepared for lighting at one pixel (BR: FragmentInfo)
//   OitCamera               the camera the surface is lit for. CLod passes its ClodCamera (host/clod_scene.hlsli), so a
//                           host implementing both makes them the same type (BR: Camera)
//   OitShadingContext       the host's per-frame shading state. CLod passes its ConstantBuffer<ClodFrameConstants>
//                           (ClodHostFrameConstants(), host/clod_scene.hlsli), so a host implementing both makes them
//                           the same type (BR: ConstantBuffer<PerFrameBuffer>). Passing CLod's frame rather than loading
//                           a second context is part of keeping CLod's compiled shaders unchanged.
//
// Shading:
//   OitShadingContext OitHostLoadShadingContext()                 this frame's shading context, for callers without one;
//                                                                 they only initialize an OitShadingContext from it, so a
//                                                                 host may define it as a macro (BR does)
//   OitHostPrepareShadingPoint(surface, camera, pixel, isFrontFace, outPoint)
//                                                                 a statement: fills OitShadingPoint outPoint for
//                                                                 OitSurface surface seen from OitCamera camera at uint2
//                                                                 pixel, front or back face
//   float OitHostAlpha(OitShadingPoint p)                         the point's opacity (callers saturate it)
//   float3 OitHostAlbedo(OitShadingPoint p)                       the point's albedo, the tint of chromatic extinction
//   float3 OitHostShade(OitShadingPoint p, OitCamera camera, OitShadingContext ctx)
//                                                                 the radiance the point reflects towards the camera
//
// Debug views (compare the mode against the OIT_DEBUG_MODE_* values; the host supplies the values, any other value means
// no transparency view):
//   uint OitHostDebugMode(OitShadingContext ctx)                  the active debug view
//   OIT_DEBUG_MODE_NODE_COUNT, OIT_DEBUG_MODE_DEPTH_COMPLEXITY, OIT_DEBUG_MODE_RESOLVED_SAMPLE_COUNT
//                                                                 deep visibility: fragments per pixel (uint), their count
//                                                                 as a heatmap (float3), fragments resolved (uint)
//   OIT_DEBUG_MODE_VBOIT_TRANSMITTANCE, _COVERAGE, _ZERO_SLICE, _VIRTUAL_SLICE_COUNT, _PHYSICAL_SLICE_COUNT,
//   _FITTED_VIRTUAL_SLICE_COUNT, _OCCUPIED_VIRTUAL_SLICE_COUNT, _DEPTH_DISTRIBUTION_EXPONENT
//                                                                 AVBOIT volume views (payload: float, normalized)
//   RWTexture2D<uint2> OitHostDebugTarget()                       the debug target, one uint2 payload per pixel
//   void OitHostWriteDebugPixel(RWTexture2D<uint2> target, uint2 pixel, uint2 payload)
//   uint2 OitHostPackDebugUint(uint v), OitHostPackDebugFloat1(float v), OitHostPackDebugFloat3(float3 v)
//   OIT_DEBUG_NO_PAYLOAD                                          the payload of a pixel the view leaves empty
//
// Known coupling, removed in T3: BasicRenderer's OitHostShade reads the lighting options from the calling pass's root
// constants 24/25 (MiscEnablePunctualLights, MiscShadowingMode through DirectLightingOptionsFromRoot), which the CLod
// passes push for it (ClusterRasterizationPass.cpp and DeepVisibilityResolvePass.cpp). An implementation must not rely on
// any other root constant of the caller.

#include "include/oit/brOitShading.hlsli"

#endif // HOST_OIT_SHADING_HLSLI
