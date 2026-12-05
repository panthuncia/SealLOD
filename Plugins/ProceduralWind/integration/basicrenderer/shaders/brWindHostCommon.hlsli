#ifndef BR_WIND_HOST_COMMON_HLSLI
#define BR_WIND_HOST_COMMON_HLSLI

// What BasicRenderer's implementations of the wind shader interfaces share: the renderer's structs next to the module
// shader ABI.
//
// The wind shaders include ORGModuleServices' orgModuleAbi.hlsli, which declares the root constants, descriptor-index table
// and samplers exactly as the renderer's cbuffers.hlsli does; cbuffers.hlsli, which the renderer's headers below include,
// skips its own when ORG_MODULE_ABI_ROOT_DECLARED is set.

#include "ORGModuleServices/Modules/orgModuleAbi.hlsli"
#include "ORGModuleServices/Modules/orgSceneContracts.hlsli"
#include "include/structs.hlsli"

#endif // BR_WIND_HOST_COMMON_HLSLI
