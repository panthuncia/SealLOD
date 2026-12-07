#ifndef BR_CLOD_HOST_RESOLVE_HLSLI
#define BR_CLOD_HOST_RESOLVE_HLSLI

// BasicRenderer's implementation of the CLod resolve interface (CLodHost/clod_material_resolve.hlsli). The surface is BR's shading
// sample behind a typedef and the functions are macros over BR's resolve family (clodResolveCommon.hlsli).

#include "include/materials/clodResolveCommon.hlsli"

typedef ClodShadingSample ClodHostSurface;

#define ClodHostEvaluateSurface ResolveClodShadingSampleFromGeometry
#define ClodHostSurfaceLinearDepth(s) ((s).linearDepth)
#define ClodHostForwardSurface LoadAVBOITShadingSample

#include "include/materials/clodHostForwardSurface.hlsli"

#endif // BR_CLOD_HOST_RESOLVE_HLSLI
