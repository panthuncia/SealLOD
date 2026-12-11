#ifndef BR_CLOD_HOST_RESOLVE_HLSLI
#define BR_CLOD_HOST_RESOLVE_HLSLI

// BasicRenderer's implementation of the CLod resolve interface (CLodHost/clod_material_resolve.hlsli).
//
// Only a blended program's forward bucket (BR_MATERIALS_FORWARD_PROGRAM; docs/material/Materials_Cutover.md stage 6) has a
// surface: the program's kernel, include/materials/clodHostProgramSurface.hlsli. A material's own bucket is skipped by the
// passes that resolve one (AVBOIT and deep visibility's capture; CLodRasterBucketTraitNoTransparentSurface, stage 14f), and a
// content row is held in its program's forward bucket until it is live there (clodHostMaterial.hlsli
// BR_MATERIAL_FORWARD_BUCKET_HELD, stage 14b); terrain is never forward. The deep visibility resolve reads no surface (its nodes
// are shaded at capture).
#if !defined(BR_MATERIALS_FORWARD_PROGRAM)
#error clodHostResolve.hlsli: only a blended program's forward bucket resolves a surface (BR_MATERIALS_FORWARD_PROGRAM)
#endif
#include "include/materials/clodHostProgramSurface.hlsli"

#endif // BR_CLOD_HOST_RESOLVE_HLSLI
