#ifndef CLOD_HOST_SCENE_HLSLI
#define CLOD_HOST_SCENE_HLSLI

// BasicRenderer's implementation of host/clod_scene.hlsli: CLod's scene types are BasicRenderer's GPU structs behind
// typedefs, its tables are BasicRenderer's scene buffers, and its draw record reads are instanceDrawRecordHelpers.hlsli's
// helpers, so the loads and the arithmetic are exactly BasicRenderer's. The functions are macros (clodHostSceneMacros.hlsli)
// naming the helpers and heap reads themselves: a wrapper function adds an inlining level, after which DXC's optimizer can
// order code differently.
//
// instanceDrawRecordHelpers.hlsli also includes CLod's assembly code (clod/clodAssembly.hlsli's parts) at the points that
// code has always had in the preprocessed output; the parts define CLod's transitional ClodHost* assembly aliases.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/clodHostSceneMacros.hlsli"
#include "include/instanceDrawRecordHelpers.hlsli"

typedef InstanceDrawRecordBuffer ClodDrawRecord;
typedef PerMeshInstanceBuffer ClodMeshTemplate;
typedef PerObjectBuffer ClodInstanceTransform;
typedef SingleMatrix ClodNormalMatrix;
typedef Camera ClodCamera;
typedef CullingCameraInfo ClodCullingCamera;
typedef PerFrameBuffer ClodFrameConstants;
typedef BoundingSphere ClodBoundingSphere;

#endif // CLOD_HOST_SCENE_HLSLI
