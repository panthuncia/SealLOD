#ifndef CLOD_HOST_DEFORMATION_HLSLI
#define CLOD_HOST_DEFORMATION_HLSLI

// BasicRenderer's implementation of CLodHost/clod_deformation.hlsli: which skinning instance CLod reads for a draw record,
// and how CLod reads that instance's skinning data. Procedural wind gives some skinned instances a transient skeleton at
// SKINNING_TRANSIENT_SLOT_BASE plus the instance's transform index; every other instance keeps its own slot.
//
// The accessors are macros over the raw loads below (SkinningInstanceInfo, BoneTransforms, InverseSkinMatrices). The
// raw loads call IdentitySkinMatrix, which CLod skinning (clod/clodSkinningBlend.hlsli) defines.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"

typedef row_major float4x4 SkinningMatrix;

bool IsValidSkinningInstanceSlot(uint skinningInstanceSlot)
{
    return skinningInstanceSlot != 0xFFFFFFFFu;
}

#define ClodSkinningInfo SkinningInstanceGPUInfo
#define ClodSkinMatrix SkinningMatrix

// Set on instances whose skeleton procedural wind animates into a transient slot.
#define CLOD_HOST_SKIN_FLAG_DYNAMIC_WIND 2u


#define ClodHostIsValidSkinningSlot(slot) IsValidSkinningInstanceSlot(slot)
#define ClodHostLoadSkinningInfo(slot) LoadSkinningInstanceInfo(slot)
// Field accessors expand without parentheses so the expanded text matches the field reads they replace; pass a
// name or a call, not an arbitrary expression.
#define ClodHostSkinFlags(info) info.flags
#define ClodHostSkinBoneCount(info) info.boneCount
#define ClodHostSkinSourceBoneCount(info) info.sourceBoneCount
#define ClodHostSkinMatrixOffset(info) info.transformOffsetMatrices
#define ClodHostSkinPrevMatrixOffset(info) info.previousTransformOffsetMatrices

// Source joint index to the index within the instance's bone matrices; 0xFFFFFFFF when the skeleton LOD drops it.
#define ClodHostSkinBoneIndex(info, jointIndex) ResolveSkeletonLodBoneIndex(info, jointIndex)
#define ClodHostLoadSkinMatrix(info, jointIndex) LoadBoneSkinMatrixFromInfo(info, jointIndex)
#define ClodHostLoadPrevSkinMatrix(info, jointIndex) LoadPreviousBoneSkinMatrixFromInfo(info, jointIndex)
#define ClodHostSkinPosition(info, jointIndex, position) TransformPositionByBoneSkinMatrixFromInfo(info, jointIndex, position)
// Slot-based loads return the identity for an invalid slot.
#define ClodHostLoadSkinMatrixForSlot(slot, jointIndex) LoadBoneSkinMatrix(slot, jointIndex)
#define ClodHostLoadInverseSkinMatrix(slot, jointIndex) LoadBoneInverseSkinMatrix(slot, jointIndex)

#ifndef SKINNING_TRANSIENT_SLOT_BASE
#define SKINNING_TRANSIENT_SLOT_BASE 65536u
#endif

float4x4 IdentitySkinMatrix();

uint ClodHostSkinningInstanceCount()
{
    StructuredBuffer<SkinningInstanceGPUInfo> infos =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
    uint count = 0u;
    uint stride = 0u;
    infos.GetDimensions(count, stride);
    return count;
}

uint ClodHostBoneMatrixCount()
{
    StructuredBuffer<SkinningMatrix> matrices =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];
    uint count = 0u;
    uint stride = 0u;
    matrices.GetDimensions(count, stride);
    return count;
}

float4x4 ClodHostLoadBoneMatrix(uint matrixIndex)
{
    StructuredBuffer<SkinningMatrix> matrices =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];
    return matrices[matrixIndex];
}

SkinningInstanceGPUInfo LoadSkinningInstanceInfo(uint skinningInstanceSlot)
{
    StructuredBuffer<SkinningInstanceGPUInfo> skinningInstanceBuffer =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
    return skinningInstanceBuffer[skinningInstanceSlot];
}

uint ResolveSkeletonLodBoneIndex(SkinningInstanceGPUInfo skinningInfo, uint jointIndex)
{
	if (skinningInfo.boneRemapDescriptor == 0xFFFFFFFFu) return jointIndex;
	if (jointIndex >= skinningInfo.sourceBoneCount) return 0xFFFFFFFFu;
	StructuredBuffer<uint> remap = ResourceDescriptorHeap[skinningInfo.boneRemapDescriptor];
	const uint compact = remap[skinningInfo.boneRemapOffset + jointIndex];
	return compact < skinningInfo.boneCount ? compact : 0xFFFFFFFFu;
}

float4x4 LoadBoneSkinMatrixFromInfo(SkinningInstanceGPUInfo skinningInfo, uint jointIndex)
{
    StructuredBuffer<SkinningMatrix> boneSkinMatricesBuffer =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];

	jointIndex = ResolveSkeletonLodBoneIndex(skinningInfo, jointIndex);
	if (jointIndex == 0xFFFFFFFFu) return IdentitySkinMatrix();
    SkinningMatrix skin = boneSkinMatricesBuffer[skinningInfo.transformOffsetMatrices + jointIndex];
    // CPU uploads and GPU writers both encode shader-native row-vector matrices.
    // Keep orientation conversion at the upload boundary, not in every consumer.
    return skin;
}

float3 TransformPositionByBoneSkinMatrixFromInfo(SkinningInstanceGPUInfo skinningInfo, uint jointIndex, float3 position)
{
    StructuredBuffer<SkinningMatrix> boneSkinMatricesBuffer =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];

	jointIndex = ResolveSkeletonLodBoneIndex(skinningInfo, jointIndex);
	if (jointIndex == 0xFFFFFFFFu) return position;
    SkinningMatrix skin = boneSkinMatricesBuffer[skinningInfo.transformOffsetMatrices + jointIndex];
    return mul(float4(position, 1.0f), skin).xyz;
}

float4x4 LoadBoneSkinMatrix(uint skinningInstanceSlot, uint jointIndex)
{
    if (!IsValidSkinningInstanceSlot(skinningInstanceSlot))
    {
        return IdentitySkinMatrix();
    }

    return LoadBoneSkinMatrixFromInfo(LoadSkinningInstanceInfo(skinningInstanceSlot), jointIndex);
}

float4x4 LoadBoneInverseSkinMatrix(uint skinningInstanceSlot, uint jointIndex)
{
    if (!IsValidSkinningInstanceSlot(skinningInstanceSlot))
    {
        return IdentitySkinMatrix();
    }

    StructuredBuffer<SkinningInstanceGPUInfo> skinningInstanceBuffer =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
    StructuredBuffer<SkinningMatrix> inverseSkinMatricesBuffer =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::InverseSkinMatrices)];

    SkinningInstanceGPUInfo skinningInfo = skinningInstanceBuffer[skinningInstanceSlot];
	jointIndex = ResolveSkeletonLodBoneIndex(skinningInfo, jointIndex);
	if (jointIndex == 0xFFFFFFFFu) return IdentitySkinMatrix();
    SkinningMatrix inverseSkin = inverseSkinMatricesBuffer[skinningInfo.inverseSkinOffsetMatrices + jointIndex];
    return inverseSkin;
}

float4x4 LoadPreviousBoneSkinMatrixFromInfo(SkinningInstanceGPUInfo skinningInfo, uint jointIndex)
{
    StructuredBuffer<SkinningMatrix> boneSkinMatricesBuffer =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::BoneTransforms)];
	jointIndex = ResolveSkeletonLodBoneIndex(skinningInfo, jointIndex);
	return jointIndex == 0xFFFFFFFFu ? IdentitySkinMatrix() : boneSkinMatricesBuffer[skinningInfo.previousTransformOffsetMatrices + jointIndex];
}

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
