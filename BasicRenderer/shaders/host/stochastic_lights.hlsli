#ifndef HOST_STOCHASTIC_LIGHTS_HLSLI
#define HOST_STOCHASTIC_LIGHTS_HLSLI

// BasicRenderer's stochastic.lights.v1: what the stochastic lighting module (Plugins/StochasticLighting) reads of the host's
// lights. Its kernels include it from StochasticShaders/include/stochasticCommon.hlsli (STOCHASTIC_USES_LIGHTS), after the
// module's own definitions (StochasticLightShape, StochasticCandidates, StochasticLuminance).
//
//   StochasticHostLight                                   a light record (LightInfo)
//   StochasticHostLight StochasticHostLoadLight(uint index)
//   uint StochasticHostLightKey(light)                    changes when the slot is given to another light (generation)
//   bool StochasticHostLightIsDirectional(light)
//   bool StochasticHostLightCastsShadow(light)
//   StochasticLightShape StochasticHostLightShape(light)  a sphere (point, spot) or a disc of directions (directional)
//   float3 StochasticHostIncidentRadiance(light, float3 position)    before the BRDF and N.L; 0 out of range
//   void StochasticHostLightFalloff(light, float3 unitToLight, float distanceSquared, out float3 intensity, out float falloff,
//       out float falloffDerivative)                      a point or spot light's incident radiance is intensity * falloff,
//       and falloffDerivative is d falloff / d distanceSquared (the guide's far field, stochasticGuide.hlsl)
//   StochasticCandidates StochasticHostCandidates(uint2 pixel, float viewZ)   the light grid froxel's run, keyed by the froxel
//   uint StochasticHostCandidateLight(uint position)      a run's entry: a light index
//   uint StochasticHostDirectionalScanCount()             directional lights are in every froxel; the module takes them from
//   bool StochasticHostDirectionalScan(uint i, out uint index)   this scan instead (the sun, or the active lights filtered)
//
// The resources it reads are declared by BrStochastic's declareLights (src/Integrations/Stochastic/BrStochastic.cpp).

#ifndef LIGHTING_NO_VIRTUAL_SHADOW_MAPS
#define LIGHTING_NO_VIRTUAL_SHADOW_MAPS 1
#endif

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/lightModel.hlsli"
#include "include/lightGrid.hlsli"

#define StochasticHostLight LightInfo

LightInfo StochasticHostLoadLight(uint lightIndex)
{
    StructuredBuffer<LightInfo> lights = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::InfoBuffer)];
    return lights[lightIndex];
}

uint StochasticHostLightKey(LightInfo light)
{
    return light.generation;
}

bool StochasticHostLightIsDirectional(LightInfo light)
{
    return light.type == LIGHT_TYPE_DIRECTIONAL;
}

bool StochasticHostLightCastsShadow(LightInfo light)
{
    return light.shadowCaster != 0u;
}

StochasticLightShape StochasticHostLightShape(LightInfo light)
{
    StochasticLightShape shape = (StochasticLightShape)0;
    shape.kind = light.type == LIGHT_TYPE_DIRECTIONAL ? STOCHASTIC_LIGHT_DIRECTIONAL : STOCHASTIC_LIGHT_POINT;
    shape.position = light.posWorldSpace.xyz;
    shape.direction = normalize(-light.dirWorldSpace.xyz);
    shape.sourceRadius = light.sourceRadius;
    shape.halfAngle = LightSourceHalfAngleRadians(light);
    return shape;
}

float3 StochasticHostIncidentRadiance(LightInfo light, float3 position)
{
    const LightFragmentData data = EvaluateLightAtPoint(light, position);
    return LightInRange(light, data) ? LightIncidentRadiance(data) : 0.0f;
}

// lightModel.hlsli's falloff (LightDistanceFalloff) and its derivative in the squared distance s.
void StochasticHostLightFalloff(LightInfo light, float3 unitToLight, float distanceSquared, out float3 intensity, out float falloff,
    out float falloffDerivative)
{
    const float s = distanceSquared;
    const float minimumSquared = max(light.sourceRadius * light.sourceRadius, LIGHT_MIN_DISTANCE_SQUARED);
    const float rangeSquared = max(light.range * light.range, 1.0e-8f);
    const float q = s / rangeSquared;
    const float window = saturate(1.0f - q * q);
    intensity = max(light.color.rgb, 0.0f) * max(light.color.w, 0.0f);
    if (light.type == LIGHT_TYPE_SPOT)
    {
        intensity *= LightSpotFalloff(unitToLight, light.dirWorldSpace.xyz, light.outerConeCos, light.innerConeCos);
    }
    const float inverse = 1.0f / max(s, minimumSquared);
    falloff = window * window * inverse;
    const float dInverse = s > minimumSquared ? -inverse * inverse : 0.0f;
    const float dWindow = q < 1.0f ? -2.0f * q / rangeSquared : 0.0f;
    falloffDerivative = window * window * dInverse + inverse * 2.0f * window * dWindow;
}

StochasticCandidates StochasticHostCandidates(uint2 pixel, float viewZ)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    const Camera camera = cameras[perFrame.mainCameraIndex];
    const LightGridRange range = LightGridLoadRange(float2(pixel), viewZ, perFrame, camera);
    StochasticCandidates candidates;
    candidates.first = range.first;
    candidates.count = range.count;
    candidates.key = LightGridCellIndex(LightGridCell(float2(pixel), viewZ, perFrame, camera), perFrame);
    return candidates;
}

uint StochasticHostCandidateLight(uint position)
{
    StructuredBuffer<uint> indices = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::GridIndices)];
    return indices[position];
}

// The frame's sun index when it is the only directional light, or the active lights filtered to directional ones.
uint StochasticHostDirectionalScanCount()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (perFrame.numDirectionalLights == 1u && perFrame.sunLightIndex != LIGHT_INDEX_NONE)
    {
        return 1u;
    }
    return perFrame.numDirectionalLights > 1u ? perFrame.numLights : 0u;
}

bool StochasticHostDirectionalScan(uint i, out uint lightIndex)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (perFrame.numDirectionalLights == 1u)
    {
        lightIndex = perFrame.sunLightIndex;
        return true;
    }
    StructuredBuffer<uint> activeLights = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::ActiveLightIndices)];
    lightIndex = activeLights[i];
    return StochasticHostLoadLight(lightIndex).type == LIGHT_TYPE_DIRECTIONAL;
}

#endif // HOST_STOCHASTIC_LIGHTS_HLSLI
