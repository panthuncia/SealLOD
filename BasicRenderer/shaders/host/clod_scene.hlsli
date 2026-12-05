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
//   ClodMeshTemplate        a draw's mesh template: perMeshBufferIndex, bounds, skinning slot, CLod identity checks and the
//                           material palette range (BR: PerMeshInstanceBuffer)
//   ClodMeshRecord          a mesh record: material bindings, vertex layout, bounds, CLod buffer offsets (BR: PerMeshBuffer)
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
//   StructuredBuffer<ClodMeshRecord> ClodHostMeshRecords()                 by ClodMeshTemplate.perMeshBufferIndex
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
//   ClodInstanceTransform ClodHostLoadAssemblyInstanceTransform(ClodDrawRecord record, uint assemblyTransformIndex)
//   ClodInstanceTransform ClodHostLoadAssemblyInstanceTransformForDraw(uint drawRecordIndex, uint assemblyTransformIndex)
//       the instance transform with a part's assembly transform composed in (model, prevModel, modelInverse);
//       CLOD_ASSEMBLY_TRANSFORM_SENTINEL: the instance transform as it is
//   void ClodHostLoadRasterTransform(ClodDrawRecord record, uint assemblyTransformIndex,
//                                    out row_major float4x4 model, out uint objectFlags)
//       raster's model and object flags; a mirroring assembly placement flips OBJECT_FLAG_REVERSE_WINDING
//   row_major float4x4 ClodHostComposeAssemblyModel(uint instanceTransformIndex, uint assemblyTransformIndex)
//   row_major float4x4 ClodHostComposeAssemblyPrevModel(uint instanceTransformIndex, uint assemblyTransformIndex)
//       one matrix of the composed transform at a time, from the instance transform's index
//   float3 ClodHostAssemblyPrevWorldPosition(uint instanceTransformIndex, ClusterLODAssemblyTransform assembly,
//                                            float3 positionLocal)
//       last frame's world position of a point in a part's space (assembly first, then the previous model)
//
// The assembly transforms themselves (Builtin::CLod::AssemblyTransforms, LoadAssemblyTransformOrIdentity) are CLod's own.

#include "include/clodHostScene.hlsli"

#endif // HOST_CLOD_SCENE_HLSLI
