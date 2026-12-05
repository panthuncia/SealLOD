#ifndef BR_HAIR_VIEW_V1_HLSLI
#define BR_HAIR_VIEW_V1_HLSLI

// BasicRenderer's hair.view.v1 (Plugins/Hair/shaders/interfaces/hairView.v1.hlsli): the frame's main camera from the
// camera buffer, and the per-frame constants. Resources: Builtin::CameraBuffer, Builtin::PerFrameBuffer
// (BrHairShaderInterfaces.cpp).

#include "HairHost/brHairHostCommon.hlsli"

OrgCamera HairLoadCamera()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<OrgCamera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    return cameras[perFrame.mainCameraIndex];
}

uint HairViewScreenHeight()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return perFrame.screenResY;
}

#endif // BR_HAIR_VIEW_V1_HLSLI
