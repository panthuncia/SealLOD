#ifndef CLOD_HOST_SCENE_MACROS_HLSLI
#define CLOD_HOST_SCENE_MACROS_HLSLI

// The macro half of include/clodHostScene.hlsli (BasicRenderer's implementation of host/clod_scene.hlsli): the table and
// load functions, each naming BasicRenderer's heap read or instanceDrawRecordHelpers.hlsli helper itself. A wrapper function
// adds an inlining level, after which DXC's optimizer can order code differently.
//
// Macros only, so including this adds no text to the preprocessed output. instanceDrawRecordHelpers.hlsli includes it ahead
// of CLod's assembly code, which calls these names, so shaders that include the helpers without clodHostScene.hlsli still
// compile that code. A macro expands where it is used, so the helpers it names need only be declared by then.

#define ClodHostCameras() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)]

#define ClodHostCullingCameras() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CullingCameraBuffer)]

// A macro rather than a function: CLod initializes a ConstantBuffer<ClodFrameConstants> from it, exactly as it did from the
// heap, and nothing in BasicRenderer returns a ConstantBuffer from a function yet.
#define ClodHostFrameConstants() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)]

#define ClodHostDirectionalClipmapCount(f) ((f).numDirectionalClipmaps)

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

#endif // CLOD_HOST_SCENE_MACROS_HLSLI
