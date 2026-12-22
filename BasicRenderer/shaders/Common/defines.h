#pragma once

#define AS_THREADS_PER_WAVE 32
#define AS_GROUP_SIZE AS_THREADS_PER_WAVE
#define MS_THREAD_GROUP_SIZE 32

// The meshlet sizes (MS_MESHLET_SIZE, MS_MESHLET_MIN_SIZE) and the CLOD_* page-tile constants are CLod's cache format
// (Plugins/ClusterLOD: include/ORGClusterLOD/clodPageFormat.h), through the module's include directory in C++ and its staged shaders in HLSL.
#ifdef __cplusplus
#include <ORGClusterLOD/clodPageFormat.h>
#else
#include "CLodShaders/CLod/clodPageFormat.h"
#endif

// MaterialRasterFlagsSkinned (RasterBucketFlags.h; BrCLodRasterBuckets.cpp checks they agree): the raster bucket bit of deforming
// geometry. A blended program's forward buckets are keyed by it (ClodHostRasterBucket, clodHostMaterial.hlsli).
#define BR_MATERIAL_RASTER_FLAGS_SKINNED (1u << 3)

// How analytic lights are shadowed: ShadowingMode in RenderContext.h, GetRootShadowingMode() in shaders.
#define SHADOWING_MODE_NONE 0
#define SHADOWING_MODE_VIRTUAL_SHADOW_MAPS 1 // The sun and the budgeted local lights through the virtual shadow map.
#define SHADOWING_MODE_STOCHASTIC 2 // Every analytic light, the sun included, from stochastic lighting; no shadow map.

// Which screen-space ambient occlusion lighting reads: ScreenSpaceAOMode in RenderContext.h, GetRootScreenSpaceAOMode() in
// shaders.
#define SCREEN_SPACE_AO_MODE_OFF 0
#define SCREEN_SPACE_AO_MODE_XEGTAO 1 // Builtin::GTAO::OutputAOTerm: visibility only.
#define SCREEN_SPACE_AO_MODE_CORTAO 2 // Cortao::OutputAO: world-space bent normal and visibility.
