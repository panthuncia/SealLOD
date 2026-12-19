// Sun shadows by ray. Writes occlusion (1 = shadowed) for the deferred pass, which combines it with the shadow maps that
// still cover whatever the BVH leaves out.
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "CLodShaders/include/clodScene.hlsli"
#include "include/materialFlags.hlsli"
#include "include/clodStructs.hlsli"
#include "include/clodPageAccess.hlsli"
#include "include/visibleClusterPacking.hlsli"
#include "include/visibilityPacking.hlsli"
#include "CLodShaders/CLod/RootConstants/clodRayTracingSetupRootConstants.h"
#include "include/clodRayTracingHits.hlsli"
#include "include/lightModel.hlsli"
#include "MaterialsShaders/include/surfaceHeader.hlsli"

#define CLOD_RT_SHADOW_MAX_DISTANCE 100000.0f

uint CLodRtPcgHash(uint value)
{
    const uint state = value * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

[numthreads(8, 8, 1)]
void CLodRtShadowTraceCS(uint3 id : SV_DispatchThreadID)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (id.x >= perFrame.screenResX || id.y >= perFrame.screenResY) {
        return;
    }
    RWTexture2D<unorm float> output = ResourceDescriptorHeap[CLOD_RT_SEC_OUTPUT_UAV];
    Texture2D<uint64_t> visibility = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::VisibilityTexture)];
    const uint64_t key = visibility[id.xy];
    StructuredBuffer<LightInfo> lights = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::InfoBuffer)];
    const LightInfo sunLight = lights[HasSunLight(perFrame) ? perFrame.sunLightIndex : 0u];
    const bool hasSun = HasSunLight(perFrame) && sunLight.shadowCaster != 0u;
    const float3 sun = hasSun ? normalize(-sunLight.dirWorldSpace.xyz) : 0.0f.xxx;
    if (key == 0xFFFFFFFFFFFFFFFFull || !hasSun) {
        output[id.xy] = 0.0f;
        return;
    }

    StructuredBuffer<ClodCamera> cameras = ClodHostCameras();
    const ClodCamera camera = cameras[perFrame.mainCameraIndex];
    const RayDesc primary = CLodRtCameraRay(camera, id.xy, float2(perFrame.screenResX, perFrame.screenResY));
    const float3 forward = -camera.viewInverse[2].xyz;
    const float distance = UnpackVisKeyDepth(key) / max(dot(primary.Direction, forward), 1e-3f);
    const float3 position = primary.Origin + primary.Direction * distance;

    Texture2D<float4> normals = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::NormalRoughness)];
    const float3 normal = normalize(normals[id.xy].xyz);
    float3 shadingNormal = all(isfinite(normal)) ? normal : sun;
    if (dot(shadingNormal, sun) <= 0.0f) {
        // Facing away: dark regardless, and tracing it would only add acne; unless the pixel transmits the sun (OP10.5: a
        // closure with an Interior extension, MATERIALS_HEADER_INTERIOR, e.g. diffuse transmission), whose ray starts on the far side.
        Texture2D<uint> headers = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SlabHeader)];
        if ((headers[id.xy] & MATERIALS_HEADER_INTERIOR) == 0u) {
            output[id.xy] = 1.0f;
            return;
        }
        shadingNormal = -shadingNormal;
    }

    // A direction in the sun's disc (the light's sourceHalfAngleDegrees), different for each pixel and frame. Temporal
    // accumulation downstream smooths it further.
    const uint seed = CLodRtPcgHash(id.x + id.y * 65521u + CLOD_RT_SEC_FRAME * 2039u);
    const float2 u = float2(float(seed & 0xFFFFu), float(seed >> 16u)) / 65536.0f;

    RayDesc ray;
    // Offset by the size of a pixel at this distance: the BVH can be at a coarser LOD than the surface it starts from.
    const float offset = max(0.05f, distance * 2e-3f);
    ray.Origin = position + shadingNormal * offset;
    ray.Direction = LightSampleConeDirection(sun, LightSourceHalfAngleRadians(sunLight), u);
    ray.TMin = 0.0f;
    ray.TMax = CLOD_RT_SHADOW_MAX_DISTANCE;

    RaytracingAccelerationStructure scene = ResourceDescriptorHeap[CLOD_RT_SEC_TLAS_SRV];
    StructuredBuffer<CLodRtClasInfo> clasInfo = ResourceDescriptorHeap[CLOD_RT_SEC_CLAS_INFO_SRV];
    // Blended and transmitting surfaces let part of the sun through (D168): the occlusion is one less the luminance of the ray's
    // transmittance (the mask has one channel, so a tinted shadow is grey, W244).
    const float3 transmittance = CLodRtTraceTransmittance(scene, clasInfo, ray,
        RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_BACK_FACING_TRIANGLES, 0xFFu,
        CLodRtPixelConeSpread(camera, float(perFrame.screenResY)));
    output[id.xy] = saturate(1.0f - CLodRtLuminance(transmittance));
}

// One pass of depth-aware blur, enough to remove single-pixel noise in the penumbra without smearing across edges.
[numthreads(8, 8, 1)]
void CLodRtShadowFilterCS(uint3 id : SV_DispatchThreadID)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (id.x >= perFrame.screenResX || id.y >= perFrame.screenResY) {
        return;
    }
    Texture2D<float> input = ResourceDescriptorHeap[CLOD_RT_SEC_INPUT_SRV];
    RWTexture2D<unorm float> output = ResourceDescriptorHeap[CLOD_RT_SEC_OUTPUT_UAV];
    Texture2D<uint64_t> visibility = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::VisibilityTexture)];
    const float centerDepth = UnpackVisKeyDepth(visibility[id.xy]);
    float sum = 0.0f;
    float weights = 0.0f;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const int2 sample = clamp(int2(id.xy) + int2(x, y), int2(0, 0), int2(perFrame.screenResX - 1u, perFrame.screenResY - 1u));
            const float depth = UnpackVisKeyDepth(visibility[sample]);
            const float weight = abs(depth - centerDepth) <= 0.02f * max(centerDepth, 1.0f) ? 1.0f : 0.0f;
            sum += input[sample] * weight;
            weights += weight;
        }
    }
    output[id.xy] = weights > 0.0f ? sum / weights : input[id.xy];
}
