#ifndef HOST_OIT_VIEW_HLSLI
#define HOST_OIT_VIEW_HLSLI

// The transparency module's host view interface (oit.view.v1): the view the transparency passes composite for, and the
// host shader ABI they compile against. The transparency module's screen-space passes (shaders/oit/) and its fragment
// helpers (OitShaders/include/avboitCommon.hlsli, oit.fragment.v1) read the frame and camera only through these names. The host
// supplies them (as functions or macros); BasicRenderer's implementation is include/oit/brOitView.hlsli.
//
// Types:
//   OitViewConstants        the host's per-frame view constants (BR: PerFrameBuffer). A geometry provider may pass its
//                           own frame constants where a helper takes OitViewConstants: CLod passes ClodFrameConstants
//                           (host/clod_scene.hlsli), so a host implementing both makes them the same type
//   OitCamera               a camera (BR: Camera); the same type as oit.shading.v1's OitCamera
//
// Accessors:
//   ConstantBuffer<OitViewConstants> OitHostViewConstants()       this frame's view constants
//   uint OitViewScreenResX(OitViewConstants v), OitViewScreenResY(v)
//                                                                 the render resolution the transparency targets match
//   uint OitViewMainCameraIndex(OitViewConstants v)               the main camera's index in OitHostCameras()
//   StructuredBuffer<OitCamera> OitHostCameras()                  the host's cameras
//   float OitCameraZNear(OitCamera c), OitCameraZFar(OitCamera c) the camera's clip planes (view-space distances)
//   float3 OitCameraPosition(OitCamera c)                         the camera's world-space position
//   float4x4 OitCameraView(OitCamera c), OitCameraViewProjection(c) world to view, world to clip; row vectors
//                                                                 (mul(float4(p, 1), m)); view space looks down -z, so a
//                                                                 point's linear depth is -mul(float4(p, 1), view).z
//
// Shader ABI (what every transparency shader may use without naming it here): the host's root constants UintRootConstant0..N
// (the per-pass root-constant headers in shaders/oit/rootConstants alias them), the linear clamp sampler g_linearClamp, and
// ResourceDescriptorHeap/ResourceDescriptorIndex for named slots (OitIn:: logical names, bound by the host).

#include "include/oit/brOitView.hlsli"

#endif // HOST_OIT_VIEW_HLSLI
