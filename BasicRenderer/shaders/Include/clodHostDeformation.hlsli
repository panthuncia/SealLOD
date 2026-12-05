#ifndef CLOD_HOST_DEFORMATION_HLSLI
#define CLOD_HOST_DEFORMATION_HLSLI

// BasicRenderer's implementation of host/clod_deformation.hlsli: which skinning instance CLod reads for a draw record.
// Procedural wind gives some skinned instances a transient skeleton at SKINNING_TRANSIENT_SLOT_BASE plus the instance's
// transform index; every other instance keeps its own slot. Included from skinningCommon.hlsli, after
// IsValidSkinningInstanceSlot.

#ifndef SKINNING_TRANSIENT_SLOT_BASE
#define SKINNING_TRANSIENT_SLOT_BASE 65536u
#endif

uint ClodHostResolveSkinningSlot(uint drawRecordIndex, uint sourceSlot)
{
    if (!IsValidSkinningInstanceSlot(sourceSlot)) return sourceSlot;
    StructuredBuffer<SkinningInstanceGPUInfo> infos =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
	uint infoCount = 0u;
	uint infoStride = 0u;
	infos.GetDimensions(infoCount, infoStride);
    StructuredBuffer<InstanceDrawRecordBuffer> drawRecords =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::InstanceDrawRecordBuffer)];
	uint drawRecordCount = 0u;
	uint drawRecordStride = 0u;
	drawRecords.GetDimensions(drawRecordCount, drawRecordStride);
	if (drawRecordIndex >= drawRecordCount) return 0xFFFFFFFFu;
	const InstanceDrawRecordBuffer drawRecord = drawRecords[drawRecordIndex];
	const uint effectiveSourceSlot = IsValidSkinningInstanceSlot(drawRecord.skinningTypeSlot)
		? drawRecord.skinningTypeSlot
		: sourceSlot;
	if (effectiveSourceSlot >= infoCount) return 0xFFFFFFFFu;
	const SkinningInstanceGPUInfo source = infos[effectiveSourceSlot];
	if ((source.flags & 2u) == 0u) return sourceSlot;
	if (drawRecord.instanceTransformIndex > 0xFFFFFFFFu - SKINNING_TRANSIENT_SLOT_BASE) return 0xFFFFFFFFu;
	const uint transientSlot = SKINNING_TRANSIENT_SLOT_BASE + drawRecord.instanceTransformIndex;
	if (transientSlot >= infoCount) return 0xFFFFFFFFu;
	const SkinningInstanceGPUInfo transientInfo = infos[transientSlot];
	return transientInfo.boneCount != 0u ? transientSlot : 0xFFFFFFFFu;
}

uint ClodHostResolveAssemblySkinningSlot(
    uint drawRecordIndex,
    uint sourceSlot,
    uint assemblyTransformIndex)
{
    // Procedural-wind transient skeletons are created only for skinned
    // assembly placements. Keep ordinary rigid/skinned instances entirely
    // off the descriptor-heavy resolution path.
    if (assemblyTransformIndex == CLOD_ASSEMBLY_TRANSFORM_SENTINEL ||
        !IsValidSkinningInstanceSlot(sourceSlot))
    {
        return sourceSlot;
    }
    return ClodHostResolveSkinningSlot(drawRecordIndex, sourceSlot);
}

#endif // CLOD_HOST_DEFORMATION_HLSLI
