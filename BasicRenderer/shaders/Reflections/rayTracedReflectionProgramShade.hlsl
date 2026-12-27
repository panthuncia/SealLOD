// Reflections, the program hits' shade (docs/material/Materials_Cutover.md stage 7): a hit whose material is live on a program
// was classified into its program's bin and evaluated with ray-cone derivatives into the hit surface (layout 7, the surface
// targets under their hit names, RayTracedReflectionsPass.h). This lights it from there, as the deferred pass lights a pixel:
// FormSurfaceLoad, then the shared light loop. A hit with no bin (its row's ray hit variant is not live yet) is not shaded.
// The pass names the hit surface's planes under the surface's names, so the surface loads read them.
#define LIGHTING_SLAB_SURFACES 1
#define LIGHTING_FORM_SURFACES 1
// The general class with the format's 4 closures, so a hit needs no class split.
#define MATERIALS_FORM_MAX_CLOSURES 4
// The shadow map only has pages for what the camera sees; the sun is shadowed by a ray instead.
#define LIGHTING_NO_VIRTUAL_SHADOW_MAPS 1
// A reflection ray passes a thin sheet alone with the share that crosses it unscattered (CLodRtThroughPasses): a taken hit's lobe
// leaves that light out.
#define SLAB_SURFACE_STRAIGHT_THROUGH_APART 1
// The ray traced subsurface pass adds nothing to a hit: it shades its subsurface's local fallback.
#define FORM_SURFACE_SUBSURFACE_LOCAL 1

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/utilities.hlsli"
#include "include/lighting.hlsli"
#include "CLodShaders/CLod/RootConstants/clodRayTracingSetupRootConstants.h"
#include "include/clodRayTracingScene.hlsli"
#include "include/reflections/rayTracedReflectionHit.hlsli"

// RAYQUERY_FLAG_ALLOW_CLUSTERED_GEOMETRY. See clodRayTracingHits.hlsli.
#define CLOD_RT_RAYQUERY_FLAGS 2

[numthreads(8, 8, 1)]
void CLodRtReflectionProgramShadeCS(uint3 id : SV_DispatchThreadID)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (id.x >= perFrame.screenResX || id.y >= perFrame.screenResY) {
        return;
    }
    RWStructuredBuffer<CLodRtReflectionHit> hits = ResourceDescriptorHeap[CLOD_RT_SEC_HITS_UAV];
    const CLodRtReflectionHit hit = hits[id.y * perFrame.screenResX + id.x];
    if (hit.drawRecord == CLOD_RT_REFLECTION_NO_HIT || CLodRtReflectionHitBin(hit) == 0xFFFFFFFFu) {
        return;
    }

    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    const Camera camera = cameras[perFrame.mainCameraIndex];
    const float3 position = hit.origin + hit.direction * hit.t;
    const float3 positionVS = mul(float4(position, 1.0f), camera.view).xyz;
    FragmentInfo fragment;
    GetFragmentInfoCanonicalSurface(id.xy, -hit.direction, positionVS, position, SCREEN_SPACE_AO_MODE_OFF, fragment);

    const uint header = FormSurfaceHeader(id.xy);
    // This pass sets none of the lighting root switches, so it states its options: every light, and the sun's visibility by
    // ray.
    DirectLightingOptions lightingOptions = MakeDirectLightingOptions(true, SHADOWING_MODE_NONE);
    if (HasSunLight(perFrame)) {
        StructuredBuffer<LightInfo> lights = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::InfoBuffer)];
        const LightInfo sun = lights[perFrame.sunLightIndex];
        if (sun.shadowCaster != 0u) {
            RaytracingAccelerationStructure scene = ResourceDescriptorHeap[CLOD_RT_SEC_TLAS_SRV];
            RayDesc ray;
            ray.Direction = normalize(-sun.dirWorldSpace.xyz);
            // A surface that transmits the sun from behind (MATERIALS_HEADER_TRANSMISSION) starts its ray on the far side, as in
            // rayTracedShadows.hlsl, or it would shadow itself. That can be inside its own object, so back faces are culled then.
            const bool backLit = (header & MATERIALS_HEADER_TRANSMISSION) != 0u && dot(fragment.normalWS, ray.Direction) <= 0.0f;
            ray.Origin = position + (backLit ? -fragment.normalWS : fragment.normalWS) * max(0.05f, hit.coneWidth);
            ray.TMin = 0.0f;
            ray.TMax = 100000.0f;
            RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES, CLOD_RT_RAYQUERY_FLAGS> query;
            query.TraceRayInline(scene, backLit ? RAY_FLAG_CULL_BACK_FACING_TRIANGLES : RAY_FLAG_NONE, 0xFFu, ray);
            query.Proceed();
            lightingOptions.sunOcclusion = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 1.0f : 0.0f;
        }
    }

    FormSurface surface;
    float3 lit = fragment.emissive;
    if (FormSurfaceLoad(fragment, header, surface)) {
        lit = lightFragmentSurface(fragment, surface, camera, perFrame.activeEnvironmentIndex, lightingOptions).lighting;
    }
    RWTexture2D<float4> output = ResourceDescriptorHeap[CLOD_RT_SEC_OUTPUT_UAV];
    output[id.xy] = float4(lit * hit.surfaceWeight, 1.0f);
}
