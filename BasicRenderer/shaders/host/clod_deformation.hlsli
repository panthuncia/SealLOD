#ifndef HOST_CLOD_DEFORMATION_HLSLI
#define HOST_CLOD_DEFORMATION_HLSLI

// The CLod host deformation interface. The host maps a draw record's skinning slot to the slot CLod reads bones from:
//   uint ClodHostResolveSkinningSlot(uint drawRecordIndex, uint sourceSlot);
//   uint ClodHostResolveAssemblySkinningSlot(uint drawRecordIndex, uint sourceSlot, uint assemblyTransformIndex);
// Both return sourceSlot when the host does not redirect it, and 0xFFFFFFFF when the redirected slot is not ready.
//
// It also gives CLod read access to a skinning instance and its bone matrices (row-vector skin matrices):
//   ClodSkinningInfo, ClodSkinMatrix                      host skinning instance record and bone matrix types
//   ClodHostSkinningInfos()                               StructuredBuffer<ClodSkinningInfo> of all instances
//   ClodHostBoneMatrices()                                StructuredBuffer<ClodSkinMatrix> the matrix offsets index
//   bool ClodHostIsValidSkinningSlot(uint slot)
//   ClodSkinningInfo ClodHostLoadSkinningInfo(uint slot)
//   uint ClodHostSkinFlags(info), CLOD_HOST_SKIN_FLAG_DYNAMIC_WIND
//   uint ClodHostSkinBoneCount(info)                      matrices the instance holds (0 when not ready)
//   uint ClodHostSkinSourceBoneCount(info)                joints the source skeleton defines
//   uint ClodHostSkinMatrixOffset(info), ClodHostSkinPrevMatrixOffset(info)
//                                                         current and previous pose offsets into ClodHostBoneMatrices()
//   uint ClodHostSkinBoneIndex(info, uint jointIndex)     joint to matrix index, 0xFFFFFFFF when dropped
//   float4x4 ClodHostLoadSkinMatrix(info, uint jointIndex), ClodHostLoadPrevSkinMatrix(info, uint jointIndex)
//   float3 ClodHostSkinPosition(info, uint jointIndex, float3 position)
//   float4x4 ClodHostLoadSkinMatrixForSlot(uint slot, uint jointIndex)
//   float4x4 ClodHostLoadInverseSkinMatrix(uint slot, uint jointIndex)
// Matrix loads return the identity (positions pass through) for a dropped joint or an invalid slot. An implementation
// may provide any of these as macros. CLod's skinning math on top of them is Include/clod/clodSkinning.hlsli.

#include "include/clodHostDeformation.hlsli"

#endif // HOST_CLOD_DEFORMATION_HLSLI
