#ifndef BR_WIND_SCENE_V1_HLSLI
#define BR_WIND_SCENE_V1_HLSLI

// BasicRenderer's wind.scene.v1 (Plugins/ProceduralWind/shaders/interfaces/windScene.v1.hlsli): the rows of the per-instance
// transform buffer the skinned placements name. Resources: Builtin::PerInstanceTransformBuffer (BrWindShaderInterfaces.cpp).

#include "WindHost/brWindHostCommon.hlsli"

OrgInstanceTransform WindLoadInstanceTransform(uint row)
{
    StructuredBuffer<PerObjectBuffer> transforms = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerInstanceTransformBuffer)];
    const PerObjectBuffer object = transforms[row];
    OrgInstanceTransform transform;
    transform.model = object.model;
    transform.prevModel = object.prevModel;
    return transform;
}

#endif // BR_WIND_SCENE_V1_HLSLI
