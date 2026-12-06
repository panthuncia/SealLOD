#ifndef VIS_UTIL_ROOT_CONSTANTS_H
#define VIS_UTIL_ROOT_CONSTANTS_H

// CLod's fetch constants (Plugins/ClusterLOD): through the module's include directory in C++, its staged shaders in HLSL.
#ifdef __cplusplus
#include <CLod/RootConstants/clodFetchRootConstants.h>
#else
#include "CLodShaders/CLod/RootConstants/clodFetchRootConstants.h"
#endif

// Material resolve options read by the BR visibility resolve.
#define VISBUF_VOXEL_MATERIAL_BIN_INDEX UintRootConstant12
#define VISBUF_REYES_USE_NORMAL_MAPS UintRootConstant13
#define VISBUF_REYES_TERRAIN_NORMAL_BLEND_AS_UINT UintRootConstant14
#define VISBUF_REYES_TERRAIN_NORMAL_MIP_BIAS UintRootConstant15
#define VISBUF_REYES_OBJECT_NORMAL_MAP_BLEND_AS_UINT UintRootConstant16

// External visibility producers can reserve high cluster-id ranges in the
// existing vis-key payload. SARP grass owns this range and resolves those
// pixels in its own GBuffer pass.
#define VISBUF_SARP_GRASS_INDEX_BASE 0x02000000u

#endif // VIS_UTIL_ROOT_CONSTANTS_H
