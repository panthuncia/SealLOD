#ifndef BR_CLOD_HOST_RESOLVE_HLSLI
#define BR_CLOD_HOST_RESOLVE_HLSLI

// BasicRenderer's implementation of the CLod resolve interface (CLodHost/clod_material_resolve.hlsli).
//
// A blended program's forward bucket (BR_MATERIALS_FORWARD_PROGRAM; docs/material/Materials_Cutover.md stage 6) evaluates the
// program's kernel: include/materials/clodHostProgramSurface.hlsli. Every other pipeline's resolve evaluates nothing (stage
// 14c). A content row draws in its program's forward bucket, or is held (clodHostMaterial.hlsli BR_MATERIAL_FORWARD_BUCKET_HELD,
// stage 14b) and draws nothing until it is live there; terrain is never forward. So a fixed bucket's AVBOIT and deep visibility
// passes have no surface, and the deep visibility resolve shades nothing (its nodes are shaded at capture).
#if defined(BR_MATERIALS_FORWARD_PROGRAM)
#include "include/materials/clodHostProgramSurface.hlsli"
#else
#include "include/materials/clodHostMaterial.hlsli"

struct ClodNoSurface
{
    float linearDepth;
};

typedef ClodNoSurface ClodHostSurface;

bool ClodHostEvaluateSurface(inout ClodGeometrySample geo, ClodCamera cam, out ClodHostSurface surface)
{
    surface = (ClodHostSurface)0;
    return false;
}

#define ClodHostSurfaceLinearDepth(s) ((s).linearDepth)
#endif

#endif // BR_CLOD_HOST_RESOLVE_HLSLI
