#ifndef HOST_CLOD_MATERIAL_RESOLVE_HLSLI
#define HOST_CLOD_MATERIAL_RESOLVE_HLSLI

// The resolve part of the CLod host material interface (clod.material.resolve): full material evaluation of a visible
// CLod surface, for passes that shade what CLod's visibility found (deep visibility resolve, AVBOIT). CLod fetches the
// geometry a visibility key names (ClodFetchVisKey, CLodShaders/include/clodSurface.hlsli) and never reads the material
// behind it; the host evaluates its material on that geometry and returns an opaque surface CLod only passes on.
//
//   ClodHostSurface                                                   the host's evaluated surface (opaque to CLod)
//   bool ClodHostEvaluateSurface(inout ClodGeometrySample geo, ClodCamera cam, out ClodHostSurface surface)
//                                                                     evaluates the material on a sample ClodFetchVisKey filled
//                                                                     under cam, finishing the fetch as the material needs
//                                                                     (ClodFetchSurfaceCorners, displacement, ClodFetchSurface);
//                                                                     voxel samples come complete. The host reads the sample's
//                                                                     surface fields and CLod's ClodFetch* functions, never its
//                                                                     decode state. false: none
//   float ClodHostSurfaceLinearDepth(ClodHostSurface surface)         the surface's view-space linear depth
//   ClodHostThroughput                                                how much light a surface lets through, alone (opaque to CLod)
//   bool ClodHostEvaluateThroughput(inout ClodGeometrySample geo, ClodCamera cam, out ClodHostThroughput throughput)
//                                                                     evaluates only that, for passes that need no more (AVBOIT's
//                                                                     occupancy and capture), finishing the fetch as
//                                                                     ClodHostEvaluateSurface does (the sample's linearDepth is
//                                                                     the surface's). false: none
//   float3 ClodHostThroughputThrough(ClodHostThroughput throughput)   its throughput Q per channel: what ClodHostSurfaceThrough
//                                                                     answers for the surface ClodHostEvaluateSurface makes
//                                                                     (callers saturate it)
//
// What the surface looks like to light and to the camera is the shade interface's (CLodHost/clod_material_shade.hlsli).
// BasicRenderer's implementation lives with its materials code (include/materials/clodHostResolve.hlsli).

#include "include/materials/clodHostResolve.hlsli"

#endif // HOST_CLOD_MATERIAL_RESOLVE_HLSLI
