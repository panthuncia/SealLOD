#ifndef BR_CLOD_HOST_RESOLVE_HLSLI
#define BR_CLOD_HOST_RESOLVE_HLSLI

// BasicRenderer's implementation of the CLod resolve interface (CLodHost/clod_material_resolve.hlsli). The surface is BR's shading
// sample behind a typedef and the functions are macros over BR's resolve family (clodResolveCommon.hlsli).

// A blended program's forward bucket (BR_MATERIALS_FORWARD_PROGRAM; docs/material/Materials_Cutover.md stage 6) evaluates
// the program's kernel instead: include/materials/clodHostProgramSurface.hlsli.
#if defined(BR_MATERIALS_FORWARD_PROGRAM)
#include "include/materials/clodHostProgramSurface.hlsli"
#else
#include "include/materials/clodResolveCommon.hlsli"

typedef ClodShadingSample ClodHostSurface;

#define ClodHostEvaluateSurface ResolveClodShadingSampleFromGeometry
#define ClodHostSurfaceLinearDepth(s) ((s).linearDepth)
#define ClodHostForwardSurface LoadAVBOITShadingSample

#include "include/materials/clodHostForwardSurface.hlsli"
#endif

#endif // BR_CLOD_HOST_RESOLVE_HLSLI
