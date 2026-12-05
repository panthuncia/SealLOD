#ifndef HOST_CLOD_MATERIAL_RESOLVE_HLSLI
#define HOST_CLOD_MATERIAL_RESOLVE_HLSLI

// The resolve part of the CLod host material interface (clod.material.resolve.v1): full material evaluation of a visible
// CLod surface, for passes that shade what CLod's visibility found (deep visibility resolve, AVBOIT). CLod hands the host a
// visibility key and never reads the material behind it; the host returns an opaque surface CLod only passes on.
//
//   ClodHostSurface                                                   the host's evaluated surface (opaque to CLod)
//   bool ClodHostResolveSurfaceFromVisKey(uint64_t visKey, uint2 pixel, bool isBackface, out ClodHostSurface surface)
//                                                                     evaluates the surface a visibility key names; false: none
//   float ClodHostSurfaceLinearDepth(ClodHostSurface surface)         the surface's view-space linear depth
//   bool ClodHostForwardSurface(VisBufferPSInput input, uint2 pixel, bool isBackface, out ClodHostSurface surface)
//                                                                     evaluates a forward-rasterized transparent fragment from
//                                                                     its interpolated raster outputs; only needed (and only
//                                                                     defined by BR) when CLOD_AVBOIT_FORWARD_TRANSPARENT is
//                                                                     defined; false: none
//
// The transparency module shades the surface through its own host interface (host/oit_shading.hlsli), which takes a
// ClodHostSurface as its OitSurface.
// BasicRenderer's implementation lives with its materials code (include/materials/clodHostResolve.hlsli).

#include "include/materials/clodHostResolve.hlsli"

#endif // HOST_CLOD_MATERIAL_RESOLVE_HLSLI
