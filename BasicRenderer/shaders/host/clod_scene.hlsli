#ifndef HOST_CLOD_SCENE_HLSLI
#define HOST_CLOD_SCENE_HLSLI

// The CLod host scene interface: everything CLod's shaders read from the host's scene and views goes through these names.
// The host supplies the types and functions behind them (as functions or macros); BasicRenderer's implementation is include/clodHostScene.hlsli,
// whose types are BasicRenderer's own GPU structs behind typedefs, so the layouts are the host's and nothing is copied. The
// C++ side of the types is BasicRenderer/Extensions/VirtualGeometry/CLodSceneLayouts.h.
//
// Types (the fields CLod reads are the host's; BasicRenderer's are listed in structs.hlsli):
//   ClodDrawRecord          one drawn instance: meshTemplateIndex, instanceTransformIndex, clodOffsetIndex,
//                           skinnedAssemblyPlacementIndex, skinningTypeSlot (BR: InstanceDrawRecordBuffer)
//   ClodMeshTemplate        a draw's mesh template: its material slots (materialSlotBase, materialSlotCount), bounds,
//                           skinning slot and CLod identity checks (BR: PerMeshInstanceBuffer)
//   ClodInstanceTransform   model, prevModel, modelInverse, normal matrix row, objectFlags, stable scene id (BR: PerObjectBuffer)
//   ClodNormalMatrix        a normal matrix row, .value (BR: SingleMatrix)
//   ClodCamera              a camera buffer row (BR: Camera; the layout of OMS OrgCamera)
//   ClodCullingCamera       a culling camera buffer row (BR: CullingCameraInfo)
//   ClodFrameConstants      the frame's constants: mainCameraIndex, frameIndex, screen size, the host's frame settings CLod
//                           reads (BR: PerFrameBuffer)
//   ClodBoundingSphere      .sphere: centre xyz, radius w (BR: BoundingSphere)
//
// Tables, each the host's whole buffer (index them as the host's own code does):
//   StructuredBuffer<ClodCamera> ClodHostCameras()                         views by camera buffer index
//   StructuredBuffer<ClodCullingCamera> ClodHostCullingCameras()           culling views by camera buffer index
//   ConstantBuffer<ClodFrameConstants> ClodHostFrameConstants()            this frame's constants; CLod only initializes a
//                                                                          ConstantBuffer<ClodFrameConstants> from it, so a
//                                                                          host may define it as a macro (BR does)
//   uint ClodHostDirectionalClipmapCount(ClodFrameConstants f)             the frame's active directional shadow clipmap count
//                                                                          (BR: f.numDirectionalClipmaps)
//   StructuredBuffer<ClodMeshTemplate> ClodHostMeshTemplates()             by ClodDrawRecord.meshTemplateIndex
//   StructuredBuffer<ClodInstanceTransform> ClodHostInstanceTransforms()   by ClodDrawRecord.instanceTransformIndex
//   StructuredBuffer<ClodInstanceTransform> ClodHostObjectTransforms()     by ClodMeshTemplate.perObjectBufferIndex
//   StructuredBuffer<ClodNormalMatrix> ClodHostNormalMatrices()            by ClodInstanceTransform.normalMatrixBufferIndex
//
// Draw records and their transforms:
//   ClodDrawRecord ClodHostLoadDrawRecord(uint drawRecordIndex)
//   ClodMeshTemplate ClodHostLoadMeshTemplate(ClodDrawRecord record)
//   ClodMeshTemplate ClodHostLoadMeshTemplateForDraw(uint drawRecordIndex)
//   ClodBoundingSphere ClodHostLoadCoarseCullBounds(ClodDrawRecord record, ClodMeshTemplate meshTemplate, out float boundsScale)
//       the sphere coarse (instance) culling tests, in object space, and the scale skinning allows it (at least 1)
//   ClodInstanceTransform ClodHostLoadInstanceTransform(ClodDrawRecord record)
//   ClodInstanceTransform ClodHostLoadInstanceTransformForDraw(uint drawRecordIndex)
//
// CLod's assembly code calls ClodHostLoadDrawRecord, ClodHostLoadInstanceTransform and ClodHostInstanceTransforms(), and the
// host's implementation includes its parts, so a host defines those three before it reaches them.
//
// Not host interface: assembly transforms (CLod::AssemblyTransforms), their composition onto instance transforms
// and material palettes are CLod's own, in include/clod/clodAssembly.hlsli. Transitionally, that code also defines the
// host-style names CLod call sites still use for it: ClodHostLoadAssemblyInstanceTransform(ForDraw),
// ClodHostLoadRasterTransform, ClodHostComposeAssemblyModel, ClodHostComposeAssemblyPrevModel and
// ClodHostAssemblyPrevWorldPosition. A host implements none of them.

#include "include/clodHostScene.hlsli"

#endif // HOST_CLOD_SCENE_HLSLI
