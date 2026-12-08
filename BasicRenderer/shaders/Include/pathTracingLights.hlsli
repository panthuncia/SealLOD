#ifndef __PATH_TRACING_LIGHTS_HLSLI__
#define __PATH_TRACING_LIGHTS_HLSLI__

#include "include/lighting.hlsli"
#include "include/pathTracingRandom.hlsli"
#include "include/environmentBright.hlsli"

// The narrow light interface of the reference path tracer. A stochastic light system replaces what
// is behind it; callers only rely on the two functions below. Lights are evaluated by lightModel.hlsli,
// the same model raster's light loop uses.

// Shadow ray TMax for directional lights.
#define PATH_LIGHT_SUN_DISTANCE 1.0e30f

// Radiance of the environment along a ray that left the scene, from the raw HDR cube. The
// prefiltered map is 8-bit and would clip the sun and sky.
float3 PathSampleSky(float3 direction)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<EnvironmentInfo> environments = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::InfoBuffer)];
    TextureCube<float4> sky = ResourceDescriptorHeap[environments[perFrame.activeEnvironmentIndex].cubeMapDescriptorIndex];
    return sky.SampleLevel(g_linearClamp, direction, 0.0f).rgb;
}

// The part of the environment's radiance above ENVIRONMENT_BRIGHT_LUMINANCE (a sun disc in the image), with its colour. It is
// sampled as a light as well as found by BSDF rays, under multiple importance sampling; the rest only by BSDF rays.
float3 PathSkyBrightPart(float3 radiance)
{
    const float luminance = dot(radiance, float3(0.2126f, 0.7152f, 0.0722f));
    return luminance > ENVIRONMENT_BRIGHT_LUMINANCE ? radiance * (1.0f - ENVIRONMENT_BRIGHT_LUMINANCE / luminance) : 0.0f.xxx;
}

// The cone that bounds the environment's bright part (EnvironmentSH::brightCone): xyz its axis, w 1 - cos of its half-angle,
// 0 when there is none or the SH pass has not run yet.
float4 PathSkyBrightCone()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<EnvironmentSH> environments = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::IrradianceSHBuffer)];
    return environments[perFrame.activeEnvironmentIndex].brightCone;
}

uint PathActiveEnvironmentIndex()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return perFrame.activeEnvironmentIndex;
}

// The solid-angle density with which PathSampleOneLight draws `direction` once it has picked the bright part.
float PathSkyBrightPdf(float3 direction)
{
    StructuredBuffer<EnvironmentSH> environments = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::IrradianceSHBuffer)];
    return EnvironmentBrightPdf(environments, PathActiveEnvironmentIndex(), direction);
}

// Solid angle of a cone from 1 - cos of its half-angle.
float PathConeSolidAngle(float oneMinusCos)
{
    return 2.0f * PI * oneMinusCos;
}

// 1 - cos(theta) of a directional light's cone, through the half-angle identity (precision, see LightSampleConeDirection).
float PathLightConeOneMinusCos(LightInfo light)
{
    const float sinHalf = sin(0.5f * LightSourceHalfAngleRadians(light));
    return 2.0f * sinHalf * sinHalf;
}

// How PathSampleOneLight picks: up to three groups, the sun (PerFrameCB::sunLightSlot), the environment's bright part, and the
// remaining active lights, each non-empty group with an equal share, a light within the last one uniformly. The sun is what
// lights most of an exterior and a uniform draw over many local lights gives each a small chance, so neither should starve.
// Further directional lights stay in the uniform group, so every light has a nonzero probability and the estimate is unbiased.
struct PathLightSelection
{
    uint lightCount;
    uint sunSlot; // lightCount when there is no sun.
    float sunProbability;
    float brightProbability;
    float otherProbability; // Of the group; each light in it has otherProbability / (lightCount - has sun).
    float4 brightCone;
};

PathLightSelection PathMakeLightSelection(bool environmentLit)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    PathLightSelection selection;
    selection.lightCount = perFrame.numLights;
    selection.sunSlot = perFrame.sunLightSlot < selection.lightCount ? perFrame.sunLightSlot : selection.lightCount;
    selection.brightCone = environmentLit ? PathSkyBrightCone() : 0.0f.xxxx;
    const bool hasSun = selection.sunSlot < selection.lightCount;
    const bool hasBright = selection.brightCone.w > 0.0f;
    const bool hasOthers = selection.lightCount > (hasSun ? 1u : 0u);
    const float groups = float(uint(hasSun) + uint(hasBright) + uint(hasOthers));
    const float share = groups > 0.0f ? 1.0f / groups : 0.0f;
    selection.sunProbability = hasSun ? share : 0.0f;
    selection.brightProbability = hasBright ? share : 0.0f;
    selection.otherProbability = hasOthers ? share : 0.0f;
    return selection;
}

// The sun's directional light, its radiance spread evenly over its cone (irradiance over the cone's solid angle), and that cone.
bool PathSunLight(PathLightSelection selection, out float3 axis, out float oneMinusCos, out float3 radiance)
{
    axis = 0.0f.xxx;
    oneMinusCos = 0.0f;
    radiance = 0.0f.xxx;
    if (!(selection.sunProbability > 0.0f)) return false;
    StructuredBuffer<unsigned int> activeLightIndices = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::ActiveLightIndices)];
    StructuredBuffer<LightInfo> lights = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::InfoBuffer)];
    const LightInfo light = lights[activeLightIndices[selection.sunSlot]];
    if (light.type != LIGHT_TYPE_DIRECTIONAL) return false;
    const LightFragmentData fragmentLight = EvaluateLightAtPoint(light, 0.0f.xxx);
    axis = fragmentLight.lightToFrag;
    oneMinusCos = PathLightConeOneMinusCos(light);
    radiance = LightIncidentRadiance(fragmentLight) / PathConeSolidAngle(oneMinusCos);
    return true;
}

// What a BSDF ray that left the scene in direction carries, after weighting against light sampling (the balance heuristic):
// the environment (bright part weighted), plus the sun's disc when the ray lands in it. bsdfPdf is the solid-angle density the
// ray was sampled with; 0 for a ray no light sample competes with (a camera ray), which takes everything at full weight.
float3 PathMissRadiance(float3 direction, float bsdfPdf, bool environmentLit)
{
    float3 result = 0.0f.xxx;
    const PathLightSelection selection = PathMakeLightSelection(environmentLit);
    if (environmentLit) {
        const float3 sky = PathSampleSky(direction);
        const float3 bright = PathSkyBrightPart(sky);
        float weight = 1.0f;
        if (bsdfPdf > 0.0f && selection.brightProbability > 0.0f && any(bright > 0.0f)) {
            const float lightPdf = selection.brightProbability * PathSkyBrightPdf(direction);
            weight = bsdfPdf / (bsdfPdf + lightPdf);
        }
        result = sky - bright + bright * weight;
    }
    float3 sunAxis;
    float sunOneMinusCos;
    float3 sunRadiance;
    // A camera ray does not see the directional light: the environment's image is what the sky looks like.
    if (bsdfPdf > 0.0f && PathSunLight(selection, sunAxis, sunOneMinusCos, sunRadiance) && 1.0f - dot(direction, sunAxis) <= sunOneMinusCos) {
        const float lightPdf = selection.sunProbability / PathConeSolidAngle(sunOneMinusCos);
        result += sunRadiance * (bsdfPdf / (bsdfPdf + lightPdf));
    }
    return result;
}

// Estimates direct light with one shadow ray:
//     PathBsdfEval(..., sample.direction) * sample.radiance * visibility / sample.pdf * misWeight
//
// radiance has the units of raster's light loop: color * intensity * attenuation * spot. pdf is the
// discrete selection probability only. A directional light's direction is drawn uniformly from its
// cone, and that uniform density cancels against spreading the light's irradiance over the same
// cone, so the two never need to appear: the estimate converges to raster's value averaged over the cone.
// The environment's bright part is drawn from its cone in proportion to its radiance (environmentBright.hlsli); its radiance
// carries the division by that direction density, so pdf stays the selection probability.
//
// lightPdf is the solid-angle density of the sample for the sun and the bright part, which BSDF rays can also find
// (PathMissRadiance), and 0 for the lights they cannot: the caller weights the sample by lightPdf / (lightPdf + bsdfPdf).
struct PathLightSample
{
    float3 direction; // From the surface toward the light.
    float distance; // Shadow ray TMax.
    float3 radiance;
    float pdf;
    float lightPdf;
    bool valid; // False means no contribution and no shadow ray is needed.
};

// Selection ignores position and normal: a choice that lands out of range is an invalid, zero-contribution sample, and one
// behind the surface gets a zero BSDF value.
PathLightSample PathSampleOneLight(float3 position, bool environmentLit, inout PathRng rng)
{
    PathLightSample result = (PathLightSample)0;
    const PathLightSelection selection = PathMakeLightSelection(environmentLit);
    const float pick = PathRngNext1(rng);
    if (pick < selection.brightProbability) {
        // Drawn in proportion to the bright part's radiance (environmentBright.hlsli): the radiance over its solid-angle density
        // here, the selection probability in pdf, as the other lights carry theirs.
        StructuredBuffer<EnvironmentSH> environments = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::IrradianceSHBuffer)];
        const uint environmentIndex = PathActiveEnvironmentIndex();
        result.direction = EnvironmentBrightSample(environments, environmentIndex, PathRngNext1(rng), PathRngNext2(rng));
        const float directionPdf = EnvironmentBrightPdf(environments, environmentIndex, result.direction);
        result.radiance = directionPdf > 0.0f ? PathSkyBrightPart(PathSampleSky(result.direction)) / directionPdf : 0.0f.xxx;
        result.pdf = selection.brightProbability;
        result.lightPdf = selection.brightProbability * directionPdf;
        result.distance = PATH_LIGHT_SUN_DISTANCE;
        result.valid = any(result.radiance > 0.0f);
        return result;
    }
    if (selection.otherProbability + selection.sunProbability <= 0.0f) {
        return result;
    }

    StructuredBuffer<unsigned int> activeLightIndices = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::ActiveLightIndices)];
    StructuredBuffer<LightInfo> lights = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::InfoBuffer)];
    const uint otherCount = selection.sunSlot < selection.lightCount ? selection.lightCount - 1u : selection.lightCount;
    uint selectedSlot = selection.sunSlot;
    if (pick < selection.brightProbability + selection.sunProbability) {
        result.pdf = selection.sunProbability;
    }
    else {
        selectedSlot = min(uint(PathRngNext1(rng) * float(otherCount)), otherCount - 1u);
        if (selectedSlot >= selection.sunSlot) {
            ++selectedSlot; // Skips the sun. When there is none, sunSlot == lightCount and this never runs.
        }
        result.pdf = selection.otherProbability / float(otherCount);
    }

    const LightInfo light = lights[activeLightIndices[selectedSlot]];
    const LightFragmentData fragmentLight = EvaluateLightAtPoint(light, position);
    result.radiance = LightIncidentRadiance(fragmentLight);
    if (light.type == LIGHT_TYPE_DIRECTIONAL) {
        result.direction = LightSampleConeDirection(fragmentLight.lightToFrag, LightSourceHalfAngleRadians(light), PathRngNext2(rng));
        result.distance = PATH_LIGHT_SUN_DISTANCE;
        // Only the sun is in PathMissRadiance: other directional lights are reached by light sampling alone.
        if (selectedSlot == selection.sunSlot) {
            result.lightPdf = selection.sunProbability / PathConeSolidAngle(PathLightConeOneMinusCos(light));
        }
    }
    else {
        if (!LightInRange(light, fragmentLight) || fragmentLight.distance <= 0.0f) {
            return result;
        }
        result.direction = fragmentLight.lightToFrag;
        result.distance = fragmentLight.distance;
    }

    result.valid = any(result.radiance > 0.0f);
    return result;
}

#endif // __PATH_TRACING_LIGHTS_HLSLI__
