#ifndef VIS_UTIL_ROOT_CONSTANTS_H
#define VIS_UTIL_ROOT_CONSTANTS_H

// CLod's fetch constants (Plugins/ClusterLOD): through the module's include directory in C++, its staged shaders in HLSL,
// and the material resolve options CLod passes to the host's resolve. Then the program host's own constants.
#ifdef __cplusplus
#include <ORGClusterLOD/RootConstants/clodFetchRootConstants.h>
#include <ORGClusterLOD/RootConstants/clodMaterialResolveRootConstants.h>
#else
#include "CLodShaders/CLod/RootConstants/clodFetchRootConstants.h"
#include "CLodShaders/CLod/RootConstants/clodMaterialResolveRootConstants.h"
#endif
#include "materialsHostRootConstants.h"

// External visibility producers can reserve high cluster-id ranges in the
// existing vis-key payload. SARP grass owns this range and resolves those
// pixels in its own GBuffer pass.
#define VISBUF_SARP_GRASS_INDEX_BASE 0x02000000u

#endif // VIS_UTIL_ROOT_CONSTANTS_H
