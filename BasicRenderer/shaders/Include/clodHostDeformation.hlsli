#ifndef CLOD_HOST_DEFORMATION_HLSLI
#define CLOD_HOST_DEFORMATION_HLSLI

// BasicRenderer's implementation of CLodHost/clod_deformation.hlsli: which skinning instance CLod reads for a draw record,
// and how CLod reads that instance's skinning data. An object has a run of rows, one for each of its skeletons. Procedural
// wind writes an object's rows at SKINNING_TRANSIENT_SLOT_BASE plus the object's first placement record; the rows of every
// other object start at its own slot. Of an object with skeletons of both kinds, those that the wind does not move are posed by
// the row that their placement record names.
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

#define ClodHostIsValidSkinningSlot(slot) IsValidSkinningInstanceSlot(slot)
#define ClodHostLoadSkinningInfo(slot) LoadSkinningInstanceInfo(slot)
// Field accessors expand without parentheses so the expanded text matches the field reads they replace; pass a
// name or a call, not an arbitrary expression.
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

float ClodHostSkinReach(SkinningInstanceGPUInfo info)
{
    return (info.flags & SkinningInstanceFlag_ProceduralWindType) != 0u ? asfloat(info.pad0) : 3.0e38f; // IWindPaletteService::SetWindReach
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

uint ClodHostFirstSkinningRow(uint drawRecordIndex, uint sourceSlot)
{
    if (!IsValidSkinningInstanceSlot(sourceSlot)) return sourceSlot;
    StructuredBuffer<InstanceDrawRecordBuffer> drawRecords =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::InstanceDrawRecordBuffer)];
	uint drawRecordCount = 0u;
	uint drawRecordStride = 0u;
	drawRecords.GetDimensions(drawRecordCount, drawRecordStride);
	if (drawRecordIndex >= drawRecordCount) return 0xFFFFFFFFu;
	// Only an object with a skeleton that the wind moves has placement records.
	const uint placementIndex = drawRecords[drawRecordIndex].skinnedAssemblyPlacementIndex;
	return placementIndex < 0xFFFFFFFFu - SKINNING_TRANSIENT_SLOT_BASE ? SKINNING_TRANSIENT_SLOT_BASE + placementIndex : sourceSlot;
}

uint ClodHostSkinningRow(uint firstRow, uint skeletonSlot)
{
    if (!IsValidSkinningInstanceSlot(firstRow)) return firstRow;
    const uint row = firstRow + skeletonSlot;
    StructuredBuffer<SkinningInstanceGPUInfo> infos =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkeletonResources::SkinningInstanceInfo)];
	uint infoCount = 0u;
	uint infoStride = 0u;
	infos.GetDimensions(infoCount, infoStride);
	if (row < SKINNING_TRANSIENT_SLOT_BASE) return row < infoCount ? row : 0xFFFFFFFFu;
	if (row < infoCount && infos[row].boneCount != 0u) return row;
	// The wind writes no row for a skeleton that it does not move, though another one of the object is its. That one's own row poses it.
    StructuredBuffer<SkinnedAssemblyPlacementBuffer> placements =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::SkinnedAssemblyPlacements)];
	uint placementCount = 0u;
	uint placementStride = 0u;
	placements.GetDimensions(placementCount, placementStride);
	const uint placementIndex = row - SKINNING_TRANSIENT_SLOT_BASE;
	if (placementIndex >= placementCount) return 0xFFFFFFFFu;
	const uint ownRow = placements[placementIndex].skinningTypeSlot;
	return ownRow < infoCount && (infos[ownRow].flags & SkinningInstanceFlag_ProceduralWindType) == 0u ? ownRow : 0xFFFFFFFFu;
}

// Whether the row's pose is one that rays, which hold the stored positions, would draw in the wrong place: any but the wind's.
bool ClodHostSkinningRowLeavesRest(uint row)
{
    return IsValidSkinningInstanceSlot(row) && row < SKINNING_TRANSIENT_SLOT_BASE &&
        (LoadSkinningInstanceInfo(row).flags & SkinningInstanceFlag_ProceduralWindType) == 0u;
}

// Rows that procedural wind writes; the index is that of the tables it keeps by row.
bool ClodHostSkinningRowIsDynamicWind(uint row)
{
    return IsValidSkinningInstanceSlot(row) && row >= SKINNING_TRANSIENT_SLOT_BASE;
}

uint ClodHostDynamicWindRowIndex(uint row)
{
    return row - SKINNING_TRANSIENT_SLOT_BASE;
}

#endif // CLOD_HOST_DEFORMATION_HLSLI
