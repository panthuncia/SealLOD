#ifndef CLOD_HOST_SCENE_TYPES_HLSLI
#define CLOD_HOST_SCENE_TYPES_HLSLI

// The types of host/clod_scene.hlsli in BasicRenderer's implementation: its own GPU structs (structs.hlsli). structs.hlsli
// includes this, so CLod's headers that BasicRenderer's own code reaches before clodHostScene.hlsli see the names too.

typedef InstanceDrawRecordBuffer ClodDrawRecord;
typedef PerMeshInstanceBuffer ClodMeshTemplate;
typedef PerObjectBuffer ClodInstanceTransform;
typedef SingleMatrix ClodNormalMatrix;
typedef Camera ClodCamera;
typedef CullingCameraInfo ClodCullingCamera;
typedef PerFrameBuffer ClodFrameConstants;
typedef BoundingSphere ClodBoundingSphere;

#endif // CLOD_HOST_SCENE_TYPES_HLSLI
