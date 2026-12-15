#ifndef BR_EXAMPLE_CONTRIBUTOR_VIEW_HLSLI
#define BR_EXAMPLE_CONTRIBUTOR_VIEW_HLSLI

// BasicRenderer's example.contributor.view (Plugins/ExampleContributor/shaders/exampleContributorView.hlsli): the main camera
// from the camera buffer and the per-frame constants, the linear depth map's mip 0 as the scene depth, and the depth in the three
// forms the frame holds it (PerViewPrimaryDepthCopyCS), as hair writes it (hairSurfaceWrite.hlsli). Resources
// (src/Integrations/ExampleContributor/BrExampleContributor.cpp): Builtin::PerFrameBuffer, Builtin::CameraBuffer, mip 0 of
// Builtin::PrimaryCamera::LinearDepthMap, Builtin::PrimaryCamera::ProjectedDepthTexture, Builtin::Surface::DeviceDepth, and
// the slab tables the program's kernel reads.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"

Camera BrExampleContributorCamera()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    return cameras[perFrame.mainCameraIndex];
}

uint2 ExampleContributorViewExtent()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return uint2(perFrame.screenResX, perFrame.screenResY);
}

float3 ExampleContributorViewOrigin()
{
    return BrExampleContributorCamera().positionWorldSpace.xyz;
}

// As MaterialsHostSurfaceView reconstructs it (materials_surface.hlsli), away from the viewer.
float3 ExampleContributorViewRay(uint2 pixel)
{
    const Camera camera = BrExampleContributorCamera();
    const uint2 extent = ExampleContributorViewExtent();
    float2 uv = (float2(pixel) + 0.5f) / float2(extent);
    uv.y = 1.0f - uv.y;
    const float2 ndc = uv * 2.0f - 1.0f;
    const float3 directionVS = normalize(float3(ndc.x * camera.projectionInverse[0][0], ndc.y * camera.projectionInverse[1][1], -1.0f));
    return normalize(mul(float4(directionVS, 0.0f), camera.viewInverse).xyz);
}

// The visibility key's depth: the view-space distance along the camera's forward axis (-z).
float ExampleContributorViewLinearDepth(float3 positionWS)
{
    return -mul(float4(positionWS, 1.0f), BrExampleContributorCamera().view).z;
}

float ExampleContributorViewSceneDepth(uint2 pixel)
{
    RWTexture2D<float> linearDepth = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::LinearDepthMap)];
    return linearDepth[pixel];
}

void ExampleContributorViewWriteDepth(uint2 pixel, float3 positionWS)
{
    const Camera camera = BrExampleContributorCamera();
    const float depth = ExampleContributorViewLinearDepth(positionWS);
    // Device depth for the unjittered projection (PerViewPrimaryDepthCopyCS).
    const float deviceDepth = -camera.unjitteredProjection[2][2] + camera.unjitteredProjection[3][2] / depth;
    RWTexture2D<float> linearDepthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::LinearDepthMap)];
    RWTexture2D<float> projectedDepthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::ProjectedDepthTexture)];
    RWTexture2D<float> deviceDepthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::DeviceDepth)];
    linearDepthTexture[pixel] = depth;
    projectedDepthTexture[pixel] = deviceDepth;
    deviceDepthTexture[pixel] = deviceDepth;
}

// A static point: current minus previous unjittered NDC (as hair's composite writes it).
float2 ExampleContributorViewMotion(float3 positionWS)
{
    const Camera camera = BrExampleContributorCamera();
    const float4 clip = mul(mul(float4(positionWS, 1.0f), camera.view), camera.unjitteredProjection);
    const float4 previousClip = mul(mul(float4(positionWS, 1.0f), camera.prevView), camera.prevUnjitteredProjection);
    return clip.xy / clip.w - previousClip.xy / previousClip.w;
}

#endif // BR_EXAMPLE_CONTRIBUTOR_VIEW_HLSLI
