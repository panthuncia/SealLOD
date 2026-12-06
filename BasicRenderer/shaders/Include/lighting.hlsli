#ifndef __LIGHTING_HLSLI__
#define __LIGHTING_HLSLI__

#include "include/vertex.hlsli"
#include "include/structs.hlsli"
#include "Common/defines.h"
#include "include/lightModel.hlsli"
#include "include/lightGrid.hlsli"
#include "include/materialFlags.hlsli"
#include "include/parallax.hlsli"
#include "include/cbuffers.hlsli"
#include "include/PBR.hlsli"
#include "include/gammaCorrection.hlsli"
#include "include/shadows.hlsli"
#include "include/constants.hlsli"
#include "include/IBL.hlsli"
#include "include/outputTypes.hlsli"
#include "include/debugPayload.hlsli"


struct LightingParameters {
    float3 fragPos;
    float3 viewDir;
    float3 normal;
    float3 weightedBaseColor;
    float3 diffuseColor;
    float baseDiffuseRoughness;
    float specularAlpha;
    float weightedSpecularIor;
    float dielectricSpecularWeight;
    float3 dielectricSpecularF0;
    float metalSpecularWeight;
    float3 metalAverageFresnel;
    float3 metalSpecularF0;
    float metallic;
    float roughness;
    float3 F0;
    float3 coatF0;
    float coatWeight;
    float3 coatColor;
    float coatIor;
    float coatDarkening;
    float coatRoughness;
    float3 fuzzColor;
    float fuzzWeight;
    float fuzzRoughness;
    uint glintEnabled;
    float4 glintParameters;
};

LightingParameters MakeLightingParameters(FragmentInfo fragmentInfo)
{
    LightingParameters lightingParameters;
    lightingParameters.fragPos = fragmentInfo.fragPosWorldSpace.xyz;
    lightingParameters.viewDir = fragmentInfo.viewWS;
    lightingParameters.normal = fragmentInfo.normalWS;
    lightingParameters.weightedBaseColor = fragmentInfo.albedo;
    lightingParameters.diffuseColor = fragmentInfo.diffuseColor;
    lightingParameters.baseDiffuseRoughness = fragmentInfo.baseDiffuseRoughness;
    lightingParameters.specularAlpha = fragmentInfo.specularAlpha;
    lightingParameters.weightedSpecularIor = fragmentInfo.weightedSpecularIor;
    lightingParameters.dielectricSpecularWeight = fragmentInfo.dielectricSpecularWeight;
    lightingParameters.dielectricSpecularF0 = fragmentInfo.dielectricSpecularF0;
    lightingParameters.metalSpecularWeight = fragmentInfo.metalSpecularWeight;
    lightingParameters.metalAverageFresnel = fragmentInfo.metalAverageFresnel;
    lightingParameters.metalSpecularF0 = fragmentInfo.metalSpecularF0;
    lightingParameters.metallic = fragmentInfo.metallic;
    lightingParameters.roughness = fragmentInfo.roughness;
    lightingParameters.F0 = fragmentInfo.F0;
    lightingParameters.coatF0 = fragmentInfo.coatF0;
    lightingParameters.coatWeight = fragmentInfo.coatWeight;
    lightingParameters.coatColor = fragmentInfo.coatColor;
    lightingParameters.coatIor = fragmentInfo.coatIor;
    lightingParameters.coatDarkening = fragmentInfo.coatDarkening;
    lightingParameters.coatRoughness = fragmentInfo.coatRoughness;
    lightingParameters.fuzzColor = fragmentInfo.fuzzColor;
    lightingParameters.fuzzWeight = fragmentInfo.fuzzWeight;
    lightingParameters.fuzzRoughness = fragmentInfo.fuzzRoughness;
    lightingParameters.glintEnabled = fragmentInfo.glintEnabled;
    lightingParameters.glintParameters = fragmentInfo.glintParameters;
    return lightingParameters;
}

float GlintHash(float3 p)
{
    p = frac(p * 0.1031f);
    p += dot(p, p.yzx + 33.33f);
    return frac((p.x + p.y) * p.z);
}

float3 EvaluateGlintContribution(LightFragmentData light, LightingParameters lightingParameters)
{
    if (lightingParameters.glintEnabled == 0u)
    {
        return 0.0f.xxx;
    }

    const float screenSpaceScale = max(lightingParameters.glintParameters.x, 0.001f);
    const float logDensity = clamp(40.0f - lightingParameters.glintParameters.y, 0.0f, 64.0f);
    const float microfacetRoughness = clamp(lightingParameters.glintParameters.z, 0.001f, 0.25f);
    const float densityRandomization = max(lightingParameters.glintParameters.w, 0.0f);
    const float3 halfVector = normalize(light.lightToFrag + lightingParameters.viewDir);
    const float ndotl = saturate(dot(lightingParameters.normal, light.lightToFrag));
    const float ndoth = saturate(dot(lightingParameters.normal, halfVector));
    const float sparkleDensity = exp2(clamp(logDensity - 36.0f, -12.0f, 12.0f));
    const float3 cell = floor(lightingParameters.fragPos * screenSpaceScale * sparkleDensity);
    const float noise = GlintHash(cell + floor(halfVector * 127.0f));
    const float randomThreshold = saturate(0.985f - 0.01f * densityRandomization);
    const float microMask = smoothstep(randomThreshold, 1.0f, noise);
    const float exponent = max(2.0f, 2.0f / max(microfacetRoughness * microfacetRoughness, 1.0e-4f));
    const float glintLobe = pow(ndoth, exponent) * microMask * ndotl;
    const float3 glintF0 = saturate(lerp(lightingParameters.dielectricSpecularF0, lightingParameters.weightedBaseColor, lightingParameters.metallic));
    return glintLobe * glintF0 * light.lightColor.rgb * light.intensity * light.attenuation * light.spotAttenuation;
}

struct LightingOutput { // Lighting + debug info
    float3 lighting;
    uint2 shadowDebugPayload;
#if defined(PSO_IMAGE_BASED_LIGHTING)
    float3 diffuseIBL;
    float3 specularIBL;
#endif // IMAGE_BASED_LIGHTING
#if defined(PSO_CLUSTERED_LIGHTING)
    uint clusterIndex;
    uint clusterLightCount;
#endif
};

// What EvaluateOpenPBRSurfaceBrdf builds from the surface and view alone that is costly to build per light: the base
// layer's view terms (five of its nine table samples and its analytic directional albedo). A loop over many lights at one
// surface builds it once (MakeOpenPBRSurfaceBrdfFrame) and calls EvaluateOpenPBRSurfaceBrdfFrame per light;
// EvaluateOpenPBRSurfaceBrdf builds it per call, the same arithmetic. The coat and fuzz layers' states stay per light: they
// return at once for a surface without the layer, and holding them across a loop costs ~25 registers.
struct OpenPBRSurfaceBrdfFrame
{
    OpenPBRBaseLayerViewTerms baseView;
};

OpenPBRSurfaceBrdfFrame MakeOpenPBRSurfaceBrdfFrame(LightingParameters lightingParameters, OpenPBRBaseLayerState baseState)
{
    OpenPBRSurfaceBrdfFrame frame;
    frame.baseView = MakeOpenPBRBaseLayerViewTerms(baseState, lightingParameters.normal, lightingParameters.viewDir);
    return frame;
}

float3 EvaluateOpenPBRSurfaceBrdfFrame(
    LightingParameters lightingParameters,
    OpenPBRBaseLayerState baseState,
    OpenPBRSurfaceBrdfFrame frame,
    float3 lightDir,
    float normDotView,
    float normDotLight,
    out float3 diffuse,
    out float3 specular)
{
#if !defined(CLOD_FORWARD_COAT) || CLOD_FORWARD_COAT
    const OpenPBRCoatLayerState coatState = MakeOpenPBRCoatLayerState(
        baseState,
        lightingParameters.coatColor,
        lightingParameters.coatWeight,
        lightingParameters.coatIor,
        lightingParameters.coatRoughness,
        lightingParameters.coatDarkening);
#endif
#if !defined(CLOD_FORWARD_FUZZ) || CLOD_FORWARD_FUZZ
    const OpenPBRFuzzLayerState fuzzState = MakeOpenPBRFuzzLayerState(
        lightingParameters.normal,
        lightingParameters.viewDir,
        lightingParameters.fuzzColor,
        lightingParameters.fuzzWeight,
        lightingParameters.fuzzRoughness);
#endif
    const OpenPBRBaseLayerEvaluation baseEvaluation =
        EvaluateOpenPBRBaseLayerDirectView(baseState, frame.baseView, lightingParameters.normal, lightingParameters.viewDir, lightDir);
#if !defined(CLOD_FORWARD_FUZZ) || CLOD_FORWARD_FUZZ
    const float fuzzLayerScale = OpenPBRFuzzBaseLayerScaleComplete(fuzzState, lightDir);
#else
    const float fuzzLayerScale = 1.0f;
#endif
#if !defined(CLOD_FORWARD_COAT) || CLOD_FORWARD_COAT
    const float3 baseLayerScale = OpenPBRCoatBaseLayerScaleComplete(coatState, normDotView, normDotLight);
#else
    const float3 baseLayerScale = 1.0f.xxx;
#endif

    float3 coatFr = 0.0f.xxx;
#if !defined(CLOD_FORWARD_COAT) || CLOD_FORWARD_COAT
    if (coatState.presence > 0.0f)
    {
        float3 halfwayDir = normalize(lightDir + lightingParameters.viewDir);
        float normDotHalf = saturate(dot(lightingParameters.normal, halfwayDir));
        float lightDotHalf = saturate(dot(lightDir, halfwayDir));
        coatFr = specularLobe(lightingParameters.coatRoughness, lightingParameters.coatF0, halfwayDir, normDotView, normDotLight, normDotHalf, lightDotHalf);
        coatFr *= mx_ggx_energy_compensation(normDotView, lightingParameters.coatRoughness, lightingParameters.coatF0) * coatState.presence;
    }
#endif

#if !defined(CLOD_FORWARD_FUZZ) || CLOD_FORWARD_FUZZ
    float3 fuzzFr = OpenPBRFuzzSheenBRDF(fuzzState, lightDir);
#else
    float3 fuzzFr = 0.0f.xxx;
#endif
    float3 baseAttenuation = fuzzLayerScale.xxx * baseLayerScale;
    diffuse = baseEvaluation.diffuse * baseAttenuation;
    specular = baseEvaluation.specular * baseAttenuation + coatFr * fuzzLayerScale.xxx + fuzzFr;
    return (baseEvaluation.diffuse + baseEvaluation.specular) * baseAttenuation + coatFr * fuzzLayerScale.xxx + fuzzFr;
}

// Direct-lighting BRDF for any light direction, shared by raster and the path tracer. Callers
// must have rejected NdotL <= 0 and NdotV <= 0. Excludes glint, which is not a physical lobe.
// The return value is the sum of diffuse and specular, computed separately so raster's
// floating-point results do not change; diffuse and specular are for callers that need the split.
float3 EvaluateOpenPBRSurfaceBrdf(
    LightingParameters lightingParameters,
    OpenPBRBaseLayerState baseState,
    float3 lightDir,
    float normDotView,
    float normDotLight,
    out float3 diffuse,
    out float3 specular)
{
    return EvaluateOpenPBRSurfaceBrdfFrame(lightingParameters, baseState, MakeOpenPBRSurfaceBrdfFrame(lightingParameters, baseState),
        lightDir, normDotView, normDotLight, diffuse, specular);
}

// One light's unshadowed contribution. total is what raster accumulates, computed exactly as it always has been;
// diffuse and specular split it by lobe (glint counts as specular) for passes that need them apart.
struct DirectLightContribution
{
    float3 total;
    float3 diffuse;
    float3 specular;
};

// EvaluateDirectLightContribution with the surface's per-view BRDF state built once (MakeOpenPBRSurfaceBrdfFrame), for loops
// over many lights at one surface (stochastic lighting's guide).
DirectLightContribution EvaluateDirectLightContributionFrame(
    LightFragmentData light,
    LightingParameters lightingParameters,
    OpenPBRBaseLayerState baseState,
    OpenPBRSurfaceBrdfFrame frame)
{
    DirectLightContribution result = (DirectLightContribution)0;
    float normDotView = saturate(dot(lightingParameters.normal, lightingParameters.viewDir));
    float normDotLight = saturate(dot(lightingParameters.normal, light.lightToFrag));
    // A light at or below the geometric shading horizon has no direct surface
    // contribution. Besides avoiding needless BRDF work, returning here keeps
    // the GGX horizon singularity from becoming Inf * 0 when NoL is zero.
    if (normDotLight <= 0.0f || normDotView <= 0.0f)
    {
        return result;
    }
    float3 diffuse;
    float3 specular;
    float3 BRDF = EvaluateOpenPBRSurfaceBrdfFrame(lightingParameters, baseState, frame, light.lightToFrag, normDotView, normDotLight, diffuse, specular);

    result.total = BRDF * light.lightColor.rgb * light.intensity * light.attenuation * light.spotAttenuation * normDotLight;
    const float3 irradiance = LightIncidentRadiance(light) * normDotLight;
    result.diffuse = diffuse * irradiance;
    result.specular = specular * irradiance;
#if !defined(CLOD_FORWARD_GLINT) || CLOD_FORWARD_GLINT
    const float3 glint = EvaluateGlintContribution(light, lightingParameters);
    result.total += glint;
    result.specular += glint;
#endif
    return result;
}

DirectLightContribution EvaluateDirectLightContribution(
    LightFragmentData light,
    LightingParameters lightingParameters,
    OpenPBRBaseLayerState baseState)
{
    DirectLightContribution result = (DirectLightContribution)0;
    float normDotView = saturate(dot(lightingParameters.normal, lightingParameters.viewDir));
    float normDotLight = saturate(dot(lightingParameters.normal, light.lightToFrag));
    // A light at or below the geometric shading horizon has no direct surface
    // contribution. Besides avoiding needless BRDF work, returning here keeps
    // the GGX horizon singularity from becoming Inf * 0 when NoL is zero.
    if (normDotLight <= 0.0f || normDotView <= 0.0f)
    {
        return result;
    }
    float3 diffuse;
    float3 specular;
    float3 BRDF = EvaluateOpenPBRSurfaceBrdf(lightingParameters, baseState, light.lightToFrag, normDotView, normDotLight, diffuse, specular);

    result.total = BRDF * light.lightColor.rgb * light.intensity * light.attenuation * light.spotAttenuation * normDotLight;
    const float3 irradiance = LightIncidentRadiance(light) * normDotLight;
    result.diffuse = diffuse * irradiance;
    result.specular = specular * irradiance;
#if !defined(CLOD_FORWARD_GLINT) || CLOD_FORWARD_GLINT
    const float3 glint = EvaluateGlintContribution(light, lightingParameters);
    result.total += glint;
    result.specular += glint;
#endif
    return result;
}

// ---------------------------------------------------------------------------------------------------------------------
// The direct-light loop. Every raster and ray-hit shading path runs this one loop over the analytic lights; what differs
// between them is only how visibility is known, which the caller states in DirectLightingOptions. Nothing below reads
// root constants, so a pass that does not set the lighting switches (MiscShadowingMode and the rest) builds its options
// explicitly instead of inheriting whatever its own root constants hold in those slots.
//
// Shadowing (ShadowingMode, SHADOWING_MODE_* in Common/defines.h):
//   NONE                 no occlusion.
//   VIRTUAL_SHADOW_MAPS  the sun's occlusion from the virtual shadow map, combined by max with options.sunOcclusion
//                        (the ray traced sun mask, where it runs). Spot and point lights with faces from theirs.
//   STOCHASTIC           every analytic light is skipped, the sun included: stochastic lighting samples, traces and
//                        shades them in its own passes, and the caller adds their result (deferred.hlsl). No shadow map
//                        exists in this mode.
// Defining LIGHTING_NO_VIRTUAL_SHADOW_MAPS compiles the shadow map lookup out, for passes that never bind its resources
// (ray hits: the shadow map only has pages for what the camera sees).

struct DirectLightingOptions
{
    bool punctualLights; // False skips every analytic light.
    bool virtualShadowMaps; // The sun's occlusion from the virtual shadow map; its resources must be bound.
    float sunOcclusion; // The sun's occlusion known before the loop (a traced ray or mask), combined by max.
    uint sunLightIndex; // Which light sunOcclusion belongs to: PerFrameCB::sunLightIndex.
    bool stochasticLights; // Every analytic light is left to stochastic lighting.
};

DirectLightingOptions MakeDirectLightingOptions(bool punctualLights, uint shadowingMode)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    DirectLightingOptions options;
    options.punctualLights = punctualLights;
    options.virtualShadowMaps = shadowingMode == SHADOWING_MODE_VIRTUAL_SHADOW_MAPS;
    options.sunOcclusion = 0.0f;
    options.sunLightIndex = perFrame.sunLightIndex;
    options.stochasticLights = shadowingMode == SHADOWING_MODE_STOCHASTIC;
    return options;
}

// The options a lighting pass's root constants describe (MiscEnablePunctualLights, MiscShadowingMode).
DirectLightingOptions DirectLightingOptionsFromRoot()
{
    return MakeDirectLightingOptions(GetRootEnablePunctualLights(), GetRootShadowingMode());
}

struct DirectLightingResult
{
    float3 lighting; // Every light's contribution, as raster writes it.
    float3 diffuse; // lighting split by lobe.
    float3 specular;
    // The lookup of the light the VSM debug views show (PerFrameBuffer::vsmDebugLightIndex), sun or local.
    bool hasShadowDebug;
    VsmReceiverDebugInfo shadowDebug;
    uint clusterIndex; // PSO_CLUSTERED_LIGHTING: the fragment's cluster Z slice and its light count.
    uint clusterLightCount;
};

// The VSM debug view (kVsmDebugView*, vsmReceiver.v1.hlsli) an output type shows, kVsmDebugViewNone for any other output.
uint BrVsmDebugView(uint outputType)
{
    switch (outputType)
    {
    case OUTPUT_VSM_PREFERRED_CLIPMAP: return kVsmDebugViewPreferredClipmap;
    case OUTPUT_VSM_SAMPLED_CLIPMAP: return kVsmDebugViewSampledClipmap;
    case OUTPUT_VSM_PAGE_STATE: return kVsmDebugViewPageState;
    case OUTPUT_VSM_PHYSICAL_PAGE: return kVsmDebugViewPhysicalPage;
    case OUTPUT_VSM_RERENDERED_THIS_FRAME: return kVsmDebugViewRerenderedThisFrame;
    case OUTPUT_VSM_CACHED_BASIS_CORRECTION: return kVsmDebugViewCachedBasisCorrection;
    case OUTPUT_VSM_PAGE_LOCAL_TEXEL: return kVsmDebugViewPageLocalTexel;
    case OUTPUT_VSM_DEPTH_MARGIN: return kVsmDebugViewDepthMargin;
    case OUTPUT_VSM_CLIP_COMPARISON: return kVsmDebugViewClipComparison;
    case OUTPUT_VSM_CLIP_GRID_OFFSET: return kVsmDebugViewClipGridOffset;
    case OUTPUT_VSM_TRACE_FOOTPRINT: return kVsmDebugViewTraceFootprint;
    default: return kVsmDebugViewNone;
    }
}

// One light's occlusion at the fragment: 0 lit, 1 fully shadowed.
float EvaluateLightOcclusion(
    LightInfo light,
    uint lightIndex,
    FragmentInfo fragmentInfo,
    Camera mainCamera,
    DirectLightingOptions options,
    inout DirectLightingResult result)
{
    if (light.type != LIGHT_TYPE_DIRECTIONAL)
    {
#if !defined(LIGHTING_NO_VIRTUAL_SHADOW_MAPS)
        // A spot or point light the virtual shadow map selected has faces from shadowViewInfoIndex on.
        if (options.virtualShadowMaps && light.shadowViewInfoIndex >= 0)
        {
            ConstantBuffer<PerFrameBuffer> localPerFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
            // The receiver pixel's width in the world: view depth times the pixel's angular size.
            const float pixelWorldSize = abs(fragmentInfo.fragPosViewSpace.z) * 2.0f /
                max(abs(mainCamera.projection[1][1]) * (float)max(localPerFrame.screenResY, 1u), 1.0e-6f);
            const bool collectDebug = lightIndex == localPerFrame.vsmDebugLightIndex && !result.hasShadowDebug &&
                BrVsmDebugView(localPerFrame.outputType) != kVsmDebugViewNone;
            VsmReceiverDebugInfo localDebugInfo = VsmReceiverInitDebugInfo(0xFFFFFFFFu);
            const float localOcclusion = VsmLocalOcclusion(
                (uint)light.shadowViewInfoIndex,
                fragmentInfo.fragPosWorldSpace.xyz,
                fragmentInfo.normalWS,
                pixelWorldSize,
                collectDebug,
                localDebugInfo);
            if (collectDebug)
            {
                result.hasShadowDebug = true;
                result.shadowDebug = localDebugInfo;
            }
            return localOcclusion;
        }
#endif
        return 0.0f;
    }

    float occlusion = 0.0f;
    bool shadowMapped = false;
    VsmReceiverDebugInfo shadowDebugInfo = VsmReceiverInitDebugInfo(0xFFFFFFFFu);
#if !defined(LIGHTING_NO_VIRTUAL_SHADOW_MAPS)
    if (options.virtualShadowMaps && light.shadowViewInfoIndex >= 0)
    {
        ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
        Texture2D<float4> blueNoise = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Noise::BlueNoise2D)];
        VsmReceiverInput receiver;
        receiver.pixel = fragmentInfo.pixelCoords;
        receiver.positionWS = fragmentInfo.fragPosWorldSpace;
        receiver.viewDepth = -fragmentInfo.fragPosViewSpace.z;
        receiver.normalWS = fragmentInfo.normalWS;
        occlusion = VsmDirectionalOcclusion(
            receiver,
            light.dirWorldSpace.xyz,
            light.sourceHalfAngleDegrees,
            blueNoise,
            VsmDebugViewNeedsClipComparison(BrVsmDebugView(perFrame.outputType)),
            shadowDebugInfo);
        shadowMapped = true;
    }
#endif
    if (lightIndex == options.sunLightIndex)
    {
        occlusion = max(occlusion, options.sunOcclusion);
    }

    if (shadowMapped)
    {
#if defined(VSM_RECEIVER_TELEMETRY)
        VsmReceiverRecordTelemetry(
            shadowDebugInfo,
            occlusion,
            (uint2)fragmentInfo.pixelCoords,
            fragmentInfo.fragPosWorldSpace,
            -fragmentInfo.fragPosViewSpace.z);
#endif
        ConstantBuffer<PerFrameBuffer> debugPerFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
        if (!result.hasShadowDebug && lightIndex == debugPerFrame.vsmDebugLightIndex)
        {
            result.hasShadowDebug = true;
            result.shadowDebug = shadowDebugInfo;
        }
    }
    return occlusion;
}

// The base layer's per-fragment state for EvaluateDirectLightContribution, built once per fragment.
OpenPBRBaseLayerState MakeOpenPBRBaseLayerStateForLighting(LightingParameters lightingParameters)
{
    return MakeOpenPBRBaseLayerState(
        lightingParameters.weightedBaseColor,
        lightingParameters.diffuseColor,
        lightingParameters.baseDiffuseRoughness,
        lightingParameters.specularAlpha,
        lightingParameters.weightedSpecularIor,
        lightingParameters.dielectricSpecularF0,
        lightingParameters.dielectricSpecularWeight,
        lightingParameters.metalAverageFresnel,
        lightingParameters.metalSpecularF0,
        lightingParameters.metalSpecularWeight);
}

void AccumulateDirectLight(
    uint lightIndex,
    FragmentInfo fragmentInfo,
    Camera mainCamera,
    LightingParameters lightingParameters,
    OpenPBRBaseLayerState baseState,
    DirectLightingOptions options,
    inout DirectLightingResult result)
{
    StructuredBuffer<LightInfo> lights = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::InfoBuffer)];
    const LightInfo light = lights[lightIndex];
    if (options.stochasticLights)
    {
        return;
    }
    const LightFragmentData lightData = EvaluateLightAtPoint(light, fragmentInfo.fragPosWorldSpace.xyz);
    if (!LightInRange(light, lightData))
    {
        return;
    }
    // Facing away from the light or the viewer, the contribution is exactly zero (EvaluateDirectLightContribution), so
    // the shadow lookup is skipped: for the sun that is several virtual shadow map samples. VSM debug views still take it.
    ConstantBuffer<PerFrameBuffer> facingPerFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if ((dot(lightingParameters.normal, lightData.lightToFrag) <= 0.0f || dot(lightingParameters.normal, lightingParameters.viewDir) <= 0.0f)
        && BrVsmDebugView(facingPerFrame.outputType) == kVsmDebugViewNone)
    {
        return;
    }
    const float occlusion = EvaluateLightOcclusion(light, lightIndex, fragmentInfo, mainCamera, options, result);
    // Full occlusion makes every direct-light term exactly zero.
    if (occlusion >= 1.0f)
    {
        return;
    }
    const DirectLightContribution contribution = EvaluateDirectLightContribution(lightData, lightingParameters, baseState);
    const float visibility = 1.0f - occlusion;
    result.lighting += visibility * contribution.total;
    result.diffuse += visibility * contribution.diffuse;
    result.specular += visibility * contribution.specular;
}

DirectLightingResult EvaluateDirectLighting(FragmentInfo fragmentInfo, Camera mainCamera, DirectLightingOptions options)
{
    DirectLightingResult result = (DirectLightingResult)0;
    result.hasShadowDebug = false;
    result.shadowDebug = VsmReceiverInitDebugInfo(0xFFFFFFFFu);
    // Stochastic lighting shades every analytic light (docs/stochastic_lighting.md); the caller adds its result.
    if (!options.punctualLights || options.stochasticLights)
    {
        return result;
    }

    ConstantBuffer<PerFrameBuffer> perFrameBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    const LightingParameters lightingParameters = MakeLightingParameters(fragmentInfo);
    // This state depends only on the material/view inputs, so it is built once, outside the light loop.
    const OpenPBRBaseLayerState baseState = MakeOpenPBRBaseLayerStateForLighting(lightingParameters);

    // TODO: Parallax shadows will require a forward pass.

#if defined(PSO_CLUSTERED_LIGHTING)
    // The fragment's froxel in the light grid (lightGrid.hlsli): a contiguous run of light buffer indices. Forward passes
    // define LIGHT_GRID_FORWARD to read the run that covers the froxel in front of the opaque surface.
    const LightGridRange lightRange = LightGridLoadRange(fragmentInfo.pixelCoords, fragmentInfo.fragPosViewSpace.z, perFrameBuffer, mainCamera);
    result.clusterIndex = lightRange.slice;
    result.clusterLightCount = lightRange.count;
    for (uint i = 0; i < lightRange.count; i++)
    {
        AccumulateDirectLight(LightGridLight(lightRange, i), fragmentInfo, mainCamera, lightingParameters, baseState, options, result);
    }
#else
    StructuredBuffer<unsigned int> activeLightIndices = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::ActiveLightIndices)];
    for (uint i = 0; i < perFrameBuffer.numLights; i++)
    {
        AccumulateDirectLight(activeLightIndices[i], fragmentInfo, mainCamera, lightingParameters, baseState, options, result);
    }
#endif
    return result;
}

// The VSM debug views' payload for the debugged light's lookup, or DEBUG_SENTINEL when the view is not a VSM one or
// the light does not reach this pixel.
uint2 VirtualShadowDebugPayload(DirectLightingResult direct, uint outputType)
{
    if (!direct.hasShadowDebug)
    {
        return uint2(DEBUG_SENTINEL, DEBUG_SENTINEL);
    }
    const uint view = BrVsmDebugView(outputType);
    if (view == kVsmDebugViewNone)
    {
        return uint2(DEBUG_SENTINEL, DEBUG_SENTINEL);
    }
    if (view == kVsmDebugViewPhysicalPage)
    {
        return PackDebugUint(VsmReceiverDebugPhysicalPageId(direct.shadowDebug));
    }
    return PackDebugFloat3(VsmReceiverDebugColor(view, direct.shadowDebug));
}

// Emission, through the coat and fuzz layers above it where those are compiled in.
float3 EvaluateFragmentEmission(FragmentInfo fragmentInfo)
{
#if !defined(CLOD_FORWARD_EMISSION) || CLOD_FORWARD_EMISSION
    if (all(fragmentInfo.emissive == 0.0f.xxx))
    {
        return 0.0f.xxx;
    }
#if (!defined(CLOD_FORWARD_COAT) || CLOD_FORWARD_COAT) || (!defined(CLOD_FORWARD_FUZZ) || CLOD_FORWARD_FUZZ)
    const OpenPBRBaseLayerState emissiveBaseState = MakeOpenPBRBaseLayerState(
        fragmentInfo.albedo,
        fragmentInfo.diffuseColor,
        fragmentInfo.baseDiffuseRoughness,
        fragmentInfo.specularAlpha,
        fragmentInfo.weightedSpecularIor,
        fragmentInfo.dielectricSpecularF0,
        fragmentInfo.dielectricSpecularWeight,
        fragmentInfo.metalAverageFresnel,
        fragmentInfo.metalSpecularF0,
        fragmentInfo.metalSpecularWeight);
    const OpenPBRCoatLayerState emissiveCoatState = MakeOpenPBRCoatLayerState(
        emissiveBaseState,
        fragmentInfo.coatColor,
        fragmentInfo.coatWeight,
        fragmentInfo.coatIor,
        fragmentInfo.coatRoughness,
        fragmentInfo.coatDarkening);
    return EvaluateOpenPBREmissive(
        fragmentInfo.emissive,
        emissiveCoatState,
        fragmentInfo.fuzzWeight,
        fragmentInfo.fuzzRoughness,
        fragmentInfo.NdotV);
#else
    return fragmentInfo.emissive;
#endif
#else
    return 0.0f.xxx;
#endif
}

#if defined(PSO_IMAGE_BASED_LIGHTING)
void EvaluateFragmentIBL(
    FragmentInfo fragmentInfo,
    uint activeEnvironmentIndex,
    uint environmentBufferDescriptorIndex,
    inout float3 lighting,
    inout float3 diffuseIBL,
    inout float3 specularIBL)
{
    evaluateIBL(lighting,
                diffuseIBL,
                specularIBL,
                fragmentInfo.normalWS,
                fragmentInfo.bentNormalWS,
                fragmentInfo.albedo,
                fragmentInfo.diffuseColor,
                fragmentInfo.diffuseAmbientOcclusion,
                fragmentInfo.baseDiffuseRoughness,
                fragmentInfo.dielectricSpecularF0,
                fragmentInfo.dielectricSpecularWeight,
                fragmentInfo.weightedSpecularIor,
                fragmentInfo.metalAverageFresnel,
                fragmentInfo.metalSpecularF0,
                fragmentInfo.metalSpecularWeight,
                fragmentInfo.reflectedWS,
                fragmentInfo.roughness,
                fragmentInfo.perceptualRoughness,
                fragmentInfo.specularAlpha,
                fragmentInfo.coatColor,
                fragmentInfo.coatF0,
                fragmentInfo.coatWeight,
                fragmentInfo.coatIor,
                fragmentInfo.coatDarkening,
                fragmentInfo.coatRoughness,
                fragmentInfo.coatPerceptualRoughness,
                fragmentInfo.fuzzColor,
                fragmentInfo.fuzzWeight,
                fragmentInfo.fuzzRoughness,
                fragmentInfo.NdotV,
                activeEnvironmentIndex,
                environmentBufferDescriptorIndex);
}
#endif

// Image-based, direct and emitted light at a fragment.
float3 lightFragmentColor(FragmentInfo fragmentInfo, Camera mainCamera, uint activeEnvironmentIndex, uint environmentBufferDescriptorIndex, DirectLightingOptions options)
{
    float3 lighting = float3(0.0, 0.0, 0.0);
#if defined(PSO_IMAGE_BASED_LIGHTING)
    float3 unusedDiffuseIBL = 0.0f.xxx;
    float3 unusedSpecularIBL = 0.0f.xxx;
    EvaluateFragmentIBL(fragmentInfo, activeEnvironmentIndex, environmentBufferDescriptorIndex, lighting, unusedDiffuseIBL, unusedSpecularIBL);
#endif
    lighting += EvaluateDirectLighting(fragmentInfo, mainCamera, options).lighting;
    return lighting + EvaluateFragmentEmission(fragmentInfo);
}

// lightFragmentColor, plus what the debug views need.
LightingOutput lightFragment(FragmentInfo fragmentInfo, Camera mainCamera, uint activeEnvironmentIndex, uint environmentBufferDescriptorIndex, DirectLightingOptions options)
{
    ConstantBuffer<PerFrameBuffer> perFrameBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    LightingOutput output;
    float3 lighting = float3(0.0, 0.0, 0.0);
#if defined(PSO_IMAGE_BASED_LIGHTING)
    float3 debugDiffuse = float3(0, 0, 0);
    float3 debugSpecular = float3(0, 0, 0);
    EvaluateFragmentIBL(fragmentInfo, activeEnvironmentIndex, environmentBufferDescriptorIndex, lighting, debugDiffuse, debugSpecular);
    output.diffuseIBL = debugDiffuse;
    output.specularIBL = debugSpecular;
#endif

    const DirectLightingResult direct = EvaluateDirectLighting(fragmentInfo, mainCamera, options);
    lighting += direct.lighting;
    output.shadowDebugPayload = VirtualShadowDebugPayload(direct, perFrameBuffer.outputType);
#if defined(PSO_CLUSTERED_LIGHTING)
    output.clusterIndex = direct.clusterIndex;
    output.clusterLightCount = direct.clusterLightCount;
#endif

    output.lighting = lighting + EvaluateFragmentEmission(fragmentInfo);
    return output;
}

#endif // __LIGHTING_HLSLI__
