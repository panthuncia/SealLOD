#ifndef BR_HAIR_SURFACE_READ_V1_HLSLI
#define BR_HAIR_SURFACE_READ_V1_HLSLI

// BasicRenderer's hair.surface.read.v1 (Plugins/Hair/shaders/interfaces/hairSurfaceRead.v1.hlsli): the targets
// hairSurfaceWrite.v1.hlsli writes, read. It reads hair's imports (HairIn::LinearDepth at mip 0, ProjectedDepth,
// DeviceDepth, SceneMotion, NormalRoughness) by the names BrHairBindings.cpp binds them to:
// Builtin::PrimaryCamera::LinearDepthMap, Builtin::PrimaryCamera::ProjectedDepthTexture, Builtin::Surface::DeviceDepth,
// Builtin::Surface::Motion and Builtin::Surface::NormalRoughness.

#include "HairHost/brHairHostCommon.hlsli"

float HairSurfaceReadLinearDepth(uint2 pixel)
{
    Texture2D<float> linearDepthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::LinearDepthMap)];
    return linearDepthTexture[pixel];
}

float HairSurfaceReadProjectedDepth(uint2 pixel)
{
    Texture2D<float> projectedDepthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::ProjectedDepthTexture)];
    return projectedDepthTexture[pixel];
}

float HairSurfaceReadDeviceDepth(uint2 pixel)
{
    Texture2D<float> deviceDepthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::DeviceDepth)];
    return deviceDepthTexture[pixel];
}

float2 HairSurfaceReadMotion(uint2 pixel)
{
    Texture2D<float2> motion = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Motion)];
    return motion[pixel];
}

float3 HairSurfaceReadNormal(uint2 pixel)
{
    Texture2D<float4> normalRoughness = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::NormalRoughness)];
    return normalRoughness[pixel].xyz;
}

float HairSurfaceReadRoughness(uint2 pixel)
{
    Texture2D<float4> normalRoughness = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::NormalRoughness)];
    return normalRoughness[pixel].w;
}

#endif // BR_HAIR_SURFACE_READ_V1_HLSLI
