#ifndef CLOD_SKINNING_HLSLI
#define CLOD_SKINNING_HLSLI

// CLod skinning: assembly bone remaps, linear blend skinning and assembly-local skin matrices, written against the
// host deformation interface (host/clod_deformation.hlsli) and the host scene interface (host/clod_scene.hlsli, for
// assembly transforms). The code lives in two parts, clodSkinningRemap.hlsli and clodSkinningBlend.hlsli.

#include "include/clodStructs.hlsli"
#include "include/clod/vertex.hlsli"
#include "host/clod_scene.hlsli"
#include "host/clod_deformation.hlsli"
#include "include/clod/clodSkinningRemap.hlsli"
#include "include/clod/clodSkinningBlend.hlsli"

#endif // CLOD_SKINNING_HLSLI
