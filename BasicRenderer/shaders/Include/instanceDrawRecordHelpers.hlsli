#ifndef INSTANCE_DRAW_RECORD_HELPERS_HLSLI
#define INSTANCE_DRAW_RECORD_HELPERS_HLSLI

InstanceDrawRecordBuffer LoadInstanceDrawRecord(uint drawRecordIndex);

#include "include/clodStructs.hlsli"
// CLod's material palettes (part of clod/clodAssembly.hlsli).
#include "CLodShaders/include/clodMaterialPalette.hlsli"

InstanceDrawRecordBuffer LoadInstanceDrawRecord(uint drawRecordIndex)
{
    StructuredBuffer<InstanceDrawRecordBuffer> drawRecords =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::InstanceDrawRecordBuffer)];
    return drawRecords[drawRecordIndex];
}

PerMeshInstanceBuffer LoadMeshTemplateForDrawRecord(InstanceDrawRecordBuffer record)
{
    StructuredBuffer<PerMeshInstanceBuffer> meshTemplates =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMeshInstanceBuffer)];
    return meshTemplates[record.meshTemplateIndex];
}

PerMeshInstanceBuffer LoadMeshTemplateForDraw(uint drawRecordIndex)
{
    return LoadMeshTemplateForDrawRecord(LoadInstanceDrawRecord(drawRecordIndex));
}

BoundingSphere LoadCoarseCullBoundsForDrawRecord(
    InstanceDrawRecordBuffer record,
    PerMeshInstanceBuffer meshTemplate,
    out float boundsScale)
{
    boundsScale = max(meshTemplate.skinnedBoundsScale, 1.0f);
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

    const SkinnedAssemblyPlacementBuffer placement =
        placements[record.skinnedAssemblyPlacementIndex];
    if (placement.generation == 0u ||
        placement.instanceTransformIndex != record.instanceTransformIndex)
    {
        return meshTemplate.boundingSphere;
    }

    BoundingSphere assemblyBounds = { placement.localBoundingSphere };
    boundsScale = max(placement.boundsScale, 1.0f);
    return assemblyBounds;
}

PerObjectBuffer LoadInstanceTransformForDrawRecord(InstanceDrawRecordBuffer record)
{
    StructuredBuffer<PerObjectBuffer> instanceTransforms =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerInstanceTransformBuffer)];
    return instanceTransforms[record.instanceTransformIndex];
}

PerObjectBuffer LoadInstanceTransformForDraw(uint drawRecordIndex)
{
    return LoadInstanceTransformForDrawRecord(LoadInstanceDrawRecord(drawRecordIndex));
}

// CLod's assembly transform composition (part of clod/clodAssembly.hlsli). It calls the ClodHost* scene names, so
// BasicRenderer's macros for them are defined first (macros only: no text of their own).
#include "include/clodHostSceneMacros.hlsli"
#include "CLodShaders/include/clodAssemblyTransforms.hlsli"

#endif // INSTANCE_DRAW_RECORD_HELPERS_HLSLI
