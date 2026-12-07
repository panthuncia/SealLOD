#ifndef WIND_INTERFACE_SCENE_V1_HLSLI
#define WIND_INTERFACE_SCENE_V1_HLSLI

// Shader interface wind.scene.v1: the host's per-instance transforms, for the passes that place a skinned assembly's bounds
// and its wind root in the world.
//
// The host implements the function below in WindHost/windScene.v1.hlsli. It reads wind's import WindIn::InstanceTransforms,
// which a pass whose shader includes this header declares and the host binds to its own resource; the HLSL may name it either
// way.
//
// OrgInstanceTransform WindLoadInstanceTransform(uint row)
//     Row `row` of the host's per-instance transforms (a skinned placement's instanceTransformIndex): this frame's model
//     matrix and the previous frame's (orgSceneContracts.hlsli).

#include "ORGModuleServices/Modules/orgSceneContracts.hlsli"
#include "WindHost/windScene.v1.hlsli"

#endif // WIND_INTERFACE_SCENE_V1_HLSLI
