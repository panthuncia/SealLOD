#ifndef BR_OIT_VIEW_HLSLI
#define BR_OIT_VIEW_HLSLI

// BasicRenderer's implementation of the transparency host view interface (host/oit_view.hlsli). It includes the shader ABI
// headers the transparency shaders used to include themselves (cbuffers.hlsli, structs.hlsli, in that order), so their text
// and slot order are unchanged; every name is a macro over BasicRenderer's own frame and camera data.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"

#define OitViewConstants PerFrameBuffer
#ifndef OitCamera
#define OitCamera Camera
#endif

#define OitHostViewConstants() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)]
#define OitViewScreenResX(v) ((v).screenResX)
#define OitViewScreenResY(v) ((v).screenResY)
#define OitViewMainCameraIndex(v) ((v).mainCameraIndex)
#define OitHostCameras() ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)]
#define OitCameraZNear(c) ((c).zNear)
#define OitCameraZFar(c) ((c).zFar)
#define OitCameraPosition(c) ((c).positionWorldSpace.xyz)
#define OitCameraView(c) ((c).view)
#define OitCameraViewProjection(c) ((c).viewProjection)

#endif // BR_OIT_VIEW_HLSLI
