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

#include "include/materials/clodHostMaterial.hlsli"

// A row held for its blended program (clodHostMaterial.hlsli BR_MATERIAL_FORWARD_BUCKET_HELD, stage 14b) is not evaluated
// here: it draws nothing until its program's forward bucket is live, never through the fixed forward path.
bool ClodHostEvaluateFixedSurface(inout ClodGeometrySample geo, ClodCamera cam, out ClodShadingSample sample)
{
    if (ClodHostForwardHeld(geo.materialSlot))
    {
        sample = (ClodShadingSample)0;
        return false;
    }
    return ResolveClodShadingSampleFromGeometry(geo, cam, sample);
}

#define ClodHostEvaluateSurface ClodHostEvaluateFixedSurface
#define ClodHostSurfaceLinearDepth(s) ((s).linearDepth)
#endif

#endif // BR_CLOD_HOST_RESOLVE_HLSLI
