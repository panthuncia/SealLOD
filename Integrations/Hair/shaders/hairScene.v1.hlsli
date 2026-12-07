#ifndef BR_HAIR_SCENE_V1_HLSLI
#define BR_HAIR_SCENE_V1_HLSLI

// BasicRenderer's hair.scene.v1 (Plugins/Hair/shaders/interfaces/hairScene.v1.hlsli): the entities' rows of the per-object
// buffer, the skinning instances and the bone palettes, as skinningCommon.hlsli reads them. It reads hair's imports
// HairIn::InstanceTransforms, HairIn::SkinningInstances and HairIn::BoneMatrices by the names BrHairBindings.cpp binds them
// to: Builtin::PerObjectBuffer, Builtin::SkeletonResources::SkinningInstanceInfo, Builtin::SkeletonResources::BoneTransforms.

#include "HairHost/brHairHostCommon.hlsli"

OrgInstanceTransform HairLoadInstanceTransform(uint row)
{
    StructuredBuffer<PerObjectBuffer> perObject = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)];
    const PerObjectBuffer object = perObject[row];
    OrgInstanceTransform transform;
    transform.model = object.model;
    transform.prevModel = object.prevModel;
    return transform;
}

OrgSkinningInstanceInfo HairLoadSkinningInstance(uint slot)
{
    // SkinningInstanceGPUInfo's layout.
    StructuredBuffer<OrgSkinningInstanceInfo> infos =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
    return infos[slot];
}

float4x4 HairLoadBoneMatrix(uint index)
{
    StructuredBuffer<OrgBoneMatrix> bones = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];
    return bones[index];
}

#endif // BR_HAIR_SCENE_V1_HLSLI
