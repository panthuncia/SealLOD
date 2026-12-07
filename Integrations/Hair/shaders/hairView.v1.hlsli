#ifndef BR_HAIR_VIEW_V1_HLSLI
#define BR_HAIR_VIEW_V1_HLSLI

// BasicRenderer's hair.view.v1 (Plugins/Hair/shaders/interfaces/hairView.v1.hlsli): the frame's main camera from the
// camera buffer, and the per-frame constants. It reads hair's imports HairIn::Cameras and HairIn::Frame by the names
// BrHairBindings.cpp binds them to, Builtin::CameraBuffer and Builtin::PerFrameBuffer; hair's passes declare them.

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
