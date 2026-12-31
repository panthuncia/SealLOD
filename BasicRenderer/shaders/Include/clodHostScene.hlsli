#ifndef CLOD_HOST_SCENE_HLSLI
#define CLOD_HOST_SCENE_HLSLI

// BasicRenderer's implementation of CLodHost/clod_scene.hlsli. It reads BasicRenderer's own scene buffers (structs.hlsli) and
// copies the fields CLod reads into CLod's types; the copies compile away. It reads them by BasicRenderer's names, which
// BrCLodBindings.cpp binds CLod's imports to (CLodIn::View::Cameras, CLodIn::Scene): the cameras, the draw records, the instance
// transforms and the skinned assembly placements. BasicRenderer's own shaders reach the same loaders, and CLod's scene layer on top, through
// instanceDrawRecordHelpers.hlsli.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/clodHostSceneTypes.hlsli"

#define ClodHostCameras() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)]

InstanceDrawRecordBuffer LoadInstanceDrawRecord(uint drawRecordIndex)
{
    StructuredBuffer<InstanceDrawRecordBuffer> drawRecords =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::InstanceDrawRecordBuffer)];
    return drawRecords[drawRecordIndex];
}

PerObjectBuffer LoadInstanceTransform(uint instanceTransformIndex)
{
    StructuredBuffer<PerObjectBuffer> instanceTransforms =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerInstanceTransformBuffer)];
    return instanceTransforms[instanceTransformIndex];
}

PerObjectBuffer LoadInstanceTransformForDrawRecord(InstanceDrawRecordBuffer record)
{
    return LoadInstanceTransform(record.instanceTransformIndex);
}

PerObjectBuffer LoadInstanceTransformForDraw(uint drawRecordIndex)
{
    return LoadInstanceTransformForDrawRecord(LoadInstanceDrawRecord(drawRecordIndex));
}

ClodDrawRecord ClodHostLoadDrawRecord(uint drawRecordIndex)
{
    const InstanceDrawRecordBuffer record = LoadInstanceDrawRecord(drawRecordIndex);
    ClodDrawRecord draw;
    draw.meshTemplateIndex = record.meshTemplateIndex;
    draw.instanceTransformIndex = record.instanceTransformIndex;
    return draw;
}

ClodInstanceTransform ClodHostLoadInstanceTransform(uint instanceTransformIndex)
{
    const PerObjectBuffer object = LoadInstanceTransform(instanceTransformIndex);
    ClodInstanceTransform transform;
    transform.model = object.model;
    transform.prevModel = object.prevModel;
    transform.modelInverse = object.modelInverse;
    transform.flags = object.objectFlags & (CLOD_INSTANCE_FLAG_REVERSE_WINDING | CLOD_INSTANCE_FLAG_NO_SHADOW); // BR's bits are the same (OBJECT_FLAG_*)
    transform.stableSceneIdLo = object.stableSceneIdLo;
    transform.stableSceneIdHi = object.stableSceneIdHi;
    return transform;
}

// A skinned assembly placement (what procedural wind moves) culls with its own fitted sphere and scale while the placement is live for
// the draw's instance; everything else uses the template's. So does an object with several skeletons, whose placements bound what each
// one moves. Both are grown by how far the wind can move them.
ClodBoundingSphere ClodHostLoadCoarseCullBounds(uint drawRecordIndex, ClodMeshTemplate meshTemplate, out float boundsScale)
{
    boundsScale = max(meshTemplate.deformedBoundsScale, 1.0f);
    const InstanceDrawRecordBuffer record = LoadInstanceDrawRecord(drawRecordIndex);
    if (record.skinnedAssemblyPlacementIndex == 0xFFFFFFFFu)
    {
        return meshTemplate.boundingSphere;
    }

    StructuredBuffer<SkinnedAssemblyPlacementBuffer> placements =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkinnedAssemblyPlacements)];
    uint placementCount = 0u;
    uint placementStride = 0u;
    placements.GetDimensions(placementCount, placementStride);
    if (record.skinnedAssemblyPlacementIndex >= placementCount)
    {
        return meshTemplate.boundingSphere;
    }

    const SkinnedAssemblyPlacementBuffer placement = placements[record.skinnedAssemblyPlacementIndex];
    if (placement.generation == 0u || placement.instanceTransformIndex != record.instanceTransformIndex)
    {
        return meshTemplate.boundingSphere;
    }

    // Only the wind's skeletons have a reach: the template's sphere holds what clips do.
    StructuredBuffer<SkinningInstanceGPUInfo> skinningInfos =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
    float reach = asfloat(skinningInfos[placement.skinningTypeSlot].pad0); // IWindPaletteService::SetWindReach
    ClodBoundingSphere assemblyBounds;
    if (placement.slotCount <= 1u)
    {
        assemblyBounds.sphere = placement.localBoundingSphere;
        boundsScale = max(placement.boundsScale, 1.0f);
    }
    else
    {
        assemblyBounds = meshTemplate.boundingSphere;
        const uint slotCount = min(min(placement.slotCount, 1024u), placementCount - record.skinnedAssemblyPlacementIndex); // CLOD_MAX_SKELETON_SLOTS
        for (uint slot = 1u; slot < slotCount; ++slot)
        {
            reach = max(reach, asfloat(skinningInfos[placements[record.skinnedAssemblyPlacementIndex + slot].skinningTypeSlot].pad0));
        }
    }
    assemblyBounds.sphere.w += reach;
    return assemblyBounds;
}

#endif // CLOD_HOST_SCENE_HLSLI
