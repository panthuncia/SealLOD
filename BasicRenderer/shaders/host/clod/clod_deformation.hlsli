#ifndef HOST_CLOD_DEFORMATION_HLSLI
#define HOST_CLOD_DEFORMATION_HLSLI

// The CLod host deformation interface. The host maps a draw record's skinning slot to the rows CLod reads
// bones from, one for each skeleton of the object, consecutive:
//   uint ClodHostFirstSkinningRow(uint drawRecordIndex, uint sourceSlot);
//   uint ClodHostSkinningRow(uint firstRow, uint skeletonSlot);
// The first returns sourceSlot when the host does not redirect it. Both return 0xFFFFFFFF for a rigid object, and the second
// for a skeleton whose pose is not ready: its bones are at rest.
//
// It also gives CLod read access to a skinning instance and its bone matrices (row-vector skin matrices):
//   ClodSkinningInfo                                      the host's skinning instance record (opaque to CLod)
//   uint ClodHostBoneMatrixCount()                        matrix indices below this are in range
//   float4x4 ClodHostLoadBoneMatrix(uint matrixIndex)     a bone matrix by its index (a matrix offset plus a bone index)
//   bool ClodHostIsValidSkinningSlot(uint slot)
//   ClodSkinningInfo ClodHostLoadSkinningInfo(uint slot)
//   bool ClodHostSkinningRowIsDynamicWind(uint row)       procedural wind writes the row
//   uint ClodHostDynamicWindRowIndex(uint row)            such a row in the wind's visible membership table
//   bool ClodHostSkinningRowLeavesRest(uint row)          the pose is not one near the stored positions, as the wind's is; false for an invalid row
//   float ClodHostSkinReach(info)                         how far any pose of the row moves a point, in the draw's space; huge when unknown
//   uint ClodHostSkinBoneCount(info)                      matrices the instance holds (0 when not ready)
//   uint ClodHostSkinSourceBoneCount(info)                joints the source skeleton defines
//   uint ClodHostSkinMatrixOffset(info), ClodHostSkinPrevMatrixOffset(info)
//                                                         current and previous pose offsets into the bone matrices
//   uint ClodHostSkinBoneIndex(info, uint jointIndex)     joint to matrix index, 0xFFFFFFFF when dropped
//   float4x4 ClodHostLoadSkinMatrix(info, uint jointIndex), ClodHostLoadPrevSkinMatrix(info, uint jointIndex)
//   float3 ClodHostSkinPosition(info, uint jointIndex, float3 position)
//   float4x4 ClodHostLoadSkinMatrixForSlot(uint slot, uint jointIndex)
//   float4x4 ClodHostLoadInverseSkinMatrix(uint slot, uint jointIndex)
// Matrix loads return the identity (positions pass through) for a dropped joint or an invalid slot. An implementation
// may provide any of these as macros. CLod's skinning math on top of them is CLodShaders/include/clodSkinning.hlsli.
//
// The resources these read are CLod's imports CLodIn::Deformation (and CLodIn::Scene::DrawRecords), which CLod's passes that
// skin declare and the host binds to its own buffers (CLodResourceNames.h). The HLSL may name them either way.

#include "include/clodHostDeformation.hlsli"

#endif // HOST_CLOD_DEFORMATION_HLSLI
