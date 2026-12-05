#ifndef CLOD_HOST_SCENE_HLSLI
#define CLOD_HOST_SCENE_HLSLI

// BasicRenderer's implementation of host/clod_scene.hlsli: CLod's scene types are BasicRenderer's GPU structs behind
// typedefs, its tables are BasicRenderer's scene buffers, and its draw record reads are instanceDrawRecordHelpers.hlsli's
// helpers, so the loads and the arithmetic are exactly BasicRenderer's. The functions are macros naming the helpers and heap
// reads themselves: a wrapper function adds an inlining level, after which DXC's optimizer can order code differently.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/instanceDrawRecordHelpers.hlsli"

typedef InstanceDrawRecordBuffer ClodDrawRecord;
typedef PerMeshInstanceBuffer ClodMeshTemplate;
typedef PerMeshBuffer ClodMeshRecord;
typedef PerObjectBuffer ClodInstanceTransform;
typedef SingleMatrix ClodNormalMatrix;
typedef Camera ClodCamera;
typedef CullingCameraInfo ClodCullingCamera;
typedef PerFrameBuffer ClodFrameConstants;
typedef BoundingSphere ClodBoundingSphere;

#define ClodHostCameras() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)]

#define ClodHostCullingCameras() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CullingCameraBuffer)]

// A macro rather than a function: CLod initializes a ConstantBuffer<ClodFrameConstants> from it, exactly as it did from the
// heap, and nothing in BasicRenderer returns a ConstantBuffer from a function yet.
#define ClodHostFrameConstants() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)]

#define ClodHostMeshRecords() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMeshBuffer)]

#define ClodHostMeshTemplates() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMeshInstanceBuffer)]

#define ClodHostInstanceTransforms() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerInstanceTransformBuffer)]

#define ClodHostObjectTransforms() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerObjectBuffer)]

#define ClodHostNormalMatrices() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::NormalMatrixBuffer)]

#define ClodHostLoadDrawRecord LoadInstanceDrawRecord

#define ClodHostLoadMeshTemplate LoadMeshTemplateForDrawRecord

#define ClodHostLoadMeshTemplateForDraw LoadMeshTemplateForDraw

#define ClodHostLoadCoarseCullBounds LoadCoarseCullBoundsForDrawRecord

#define ClodHostLoadInstanceTransform LoadInstanceTransformForDrawRecord

#define ClodHostLoadInstanceTransformForDraw LoadInstanceTransformForDraw

#define ClodHostLoadAssemblyInstanceTransform LoadInstanceTransformForDrawRecordWithAssemblyTransform

#define ClodHostLoadAssemblyInstanceTransformForDraw LoadInstanceTransformForDrawWithAssemblyTransform

#define ClodHostLoadRasterTransform LoadClodRasterTransformForDrawRecord

#define ClodHostComposeAssemblyModel ComposeAssemblyModel

#define ClodHostComposeAssemblyPrevModel ComposeAssemblyPrevModel

#define ClodHostAssemblyPrevWorldPosition AssemblyPrevWorldPosition

#endif // CLOD_HOST_SCENE_HLSLI
