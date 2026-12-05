#ifndef BR_CLOD_HOST_RESOLVE_HLSLI
#define BR_CLOD_HOST_RESOLVE_HLSLI

// BasicRenderer's implementation of the CLod resolve interface (host/clod_material_resolve.hlsli). The surface is BR's shading
// sample behind a typedef and the functions are macros over BR's existing resolve family (clodResolveCommon.hlsli), so a shader
// that reaches them compiles exactly the code it did before.

#include "include/materials/clodResolveCommon.hlsli"

typedef ClodShadingSample ClodHostSurface;

#define ClodHostResolveSurfaceFromVisKey ResolveClodShadingSampleFromVisKeyWithFace
#define ClodHostSurfaceLinearDepth(s) ((s).linearDepth)
#define ClodHostForwardSurface LoadAVBOITShadingSample

#include "include/materials/clodHostForwardSurface.hlsli"

#endif // BR_CLOD_HOST_RESOLVE_HLSLI
