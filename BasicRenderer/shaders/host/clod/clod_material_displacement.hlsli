#ifndef HOST_CLOD_MATERIAL_DISPLACEMENT_HLSLI
#define HOST_CLOD_MATERIAL_DISPLACEMENT_HLSLI

// The displacement part of the CLod host material interface (listed in CLodHost/clod_material.hlsli): what Reyes splits, dices and
// rasterizes displaced patches with.
//
// Besides the functions listed there, the host supplies:
//   float ClodHostDisplacementFadeStart()   distance from the camera where displacement starts fading (full before it)
//   float ClodHostDisplacementFadeEnd()     distance where displacement has faded out
//   ClodHostDisplacementMaterialInfo(ClodHostDisplacementMaterial m)   the host's material row, for host-only diagnostics

#include "include/materials/clodHostDisplacement.hlsli"

#endif // HOST_CLOD_MATERIAL_DISPLACEMENT_HLSLI
