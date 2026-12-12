#ifndef HOST_MATERIALS_SURFACE_HLSLI
#define HOST_MATERIALS_SURFACE_HLSLI

// BasicRenderer's part of the module's surface write (MaterialsShaders/include/surfaceTargets.hlsli): the contributor write's
// targets by the Builtin::Surface names its graph registers the module's targets under (SurfaceContract.h's names, generated
// BuiltinResources.h), and the primary camera's view direction at a pixel. The module's own writes read the targets by the
// module's export names (Materials::Surface::*), which the graph aliases to these. A program's ray hit variant (PSO_CLOD_RAY_HIT)
// writes the hit surface, which its pass names under the module's names, and sees along the hit's ray.

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#if defined(PSO_CLOD_RAY_HIT)
#include "include/reflections/rayTracedReflectionHitRecord.hlsli"
// The hit buffer, MATERIALS_HOST_RAY_HITS_BUFFER.
#include "PerPassRootConstants/materialsHostRootConstants.h"
#endif

// The contributor write's targets (materials.surface.write: SurfaceContract.h WriteInterfaceResources), naming no other
// target: the pipeline's slot scan follows calls by name.
MaterialSurfaceWriteTargets MaterialsHostSurfaceWriteTargets()
{
    MaterialSurfaceWriteTargets targets;
    targets.baseColorOpacity = ResourceDescriptorIndex(Builtin::Surface::BaseColorOpacity);
    targets.normalRoughness = ResourceDescriptorIndex(Builtin::Surface::NormalRoughness);
    targets.specularAo = ResourceDescriptorIndex(Builtin::Surface::SpecularAo);
    targets.emissive = ResourceDescriptorIndex(Builtin::Surface::Emissive);
    targets.motion = ResourceDescriptorIndex(Builtin::Surface::Motion);
    targets.identity = ResourceDescriptorIndex(Builtin::Surface::Identity);
    targets.records = ResourceDescriptorIndex(Builtin::Surface::Records);
    targets.slabHeader = ResourceDescriptorIndex(Builtin::Surface::SlabHeader);
    return targets;
}

// The view direction through the pixel's centre, as the deferred pass reconstructs it (no depth needed: the camera's
// projection has no skew).
float3 MaterialsHostSurfaceView(uint2 pixel)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
#if defined(PSO_CLOD_RAY_HIT)
    // A program's ray hit variant (stage 7): the hit is seen along its ray.
    StructuredBuffer<CLodRtReflectionHit> hits = ResourceDescriptorHeap[MATERIALS_HOST_RAY_HITS_BUFFER];
    return -hits[pixel.y * perFrame.screenResX + pixel.x].direction;
#else
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    const Camera camera = cameras[perFrame.mainCameraIndex];
    float2 uv = (float2(pixel) + 0.5f) / float2(perFrame.screenResX, perFrame.screenResY);
    uv.y = 1.0f - uv.y;
    const float2 ndc = uv * 2.0f - 1.0f;
    const float3 towardViewerVS = -normalize(float3(ndc.x * camera.projectionInverse[0][0], ndc.y * camera.projectionInverse[1][1], -1.0f));
    return normalize(mul(float4(towardViewerVS, 0.0f), camera.viewInverse).xyz);
#endif
}

#endif // HOST_MATERIALS_SURFACE_HLSLI
