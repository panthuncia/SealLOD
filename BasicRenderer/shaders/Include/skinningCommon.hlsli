#ifndef __SKINNING_COMMON_HLSLI__
#define __SKINNING_COMMON_HLSLI__

// BasicRenderer's skinning header: the headers its shaders have always reached through it, then CLod skinning
// (clod/clodSkinning.hlsli), which reads the renderer's skinning data through CLodHost/clod_deformation.hlsli
// (BasicRenderer's implementation, with the raw loads: clodHostDeformation.hlsli).

#include "cbuffers.hlsli"
#include "structs.hlsli"
#include "vertex.hlsli"
#include "clodStructs.hlsli"
#include "instanceDrawRecordHelpers.hlsli"

#include "CLodShaders/include/clodSkinning.hlsli"

#endif // __SKINNING_COMMON_HLSLI__
