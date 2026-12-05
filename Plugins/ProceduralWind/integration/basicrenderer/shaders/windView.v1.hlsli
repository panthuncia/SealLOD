#ifndef BR_WIND_VIEW_V1_HLSLI
#define BR_WIND_VIEW_V1_HLSLI

// BasicRenderer's wind.view.v1 (Plugins/ProceduralWind/shaders/interfaces/windView.v1.hlsli): the camera buffer's rows, and
// the main camera the per-frame constants name. Resources: Builtin::CameraBuffer, Builtin::PerFrameBuffer
// (BrWindShaderInterfaces.cpp).

#include "WindHost/brWindHostCommon.hlsli"

OrgCamera WindLoadCamera(uint index)
{
    // Camera's layout.
    StructuredBuffer<OrgCamera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    return cameras[index];
}

OrgCamera WindLoadMainCamera()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return WindLoadCamera(perFrame.mainCameraIndex);
}

#endif // BR_WIND_VIEW_V1_HLSLI
