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
#if defined(LIGHTING_SLAB_SURFACES)
#include "include/slab/slabLighting.hlsli"
// The surface type the light loop takes, with LIGHTING_FORM_SURFACES: a FormSurface (formSurface.hlsli), a stored pixel of
// storage layout 7 (the deferred, specular IBL and stochastic passes) or a tree in registers (a program's forward bucket, ray
// hits). It has LightingSurfaceFacesLight, LightingSurfaceEvaluate, LightingSurfaceIBL and LightingSurfaceEmission.
#if defined(LIGHTING_FORM_SURFACES)
#include "include/slab/formSurface.hlsli"
#define LIGHTING_SURFACE FormSurface
#endif
#endif

// The analytic lights' loop (options, occlusion, the per-light walk) for every pass that lights from them, and, in passes
// compiled with LIGHTING_FORM_SURFACES (which declare Materials::Slab::*), the lighting of a FormSurface through the shared
// closure API (slab/formSurface.hlsli, docs/material/Slab_Implementation_Plan.md P4.1): its direct light, image-based light
// and emission. Every surface is a slab (P5b.4): the OpenPBR layered BSDF this file used to evaluate is gone; OpenPBR stays
// as the material's input description (MaterialDescription::openPBR, the material library's orgm_openpbr_surface).

// One light's unshadowed contribution, split by lobe (stochastic lighting's estimator and guide).
struct DirectLightContribution
{
    float3 total;
    float3 diffuse;
    float3 specular;
};

struct LightingOutput { // Lighting + debug info
    float3 lighting;
    float3 diffuse; // the diffuse lobes' share of lighting, image-based and direct (OP10.8: the screen-space subsurface split)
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
    // The caller ran LightingSunShadowFirst: sunOcclusion is all of the sun's, the shadow map's included, and the loop makes no
    // directional lookup. Set on every path, so the loop's copy of the lookup compiles out.
    bool sunShadowKnown;
    uint sunShadowLookup; // what that lookup left for DirectLightingResult
    uint2 sunShadowDebugPayload;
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
    options.sunShadowKnown = false;
    options.sunShadowLookup = 0u;
    options.sunShadowDebugPayload = uint2(DEBUG_SENTINEL, DEBUG_SENTINEL);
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
    // Packed where the lookup is made: the whole VsmReceiverDebugInfo here kept some 20 registers live through the light loop.
    uint shadowLookup; // SHADOW_LOOKUP_*, 0 before one
    uint2 shadowDebugPayload; // the debug view's, DEBUG_SENTINEL without one
    uint clusterIndex; // PSO_CLUSTERED_LIGHTING: the fragment's cluster Z slice and its light count.
    uint clusterLightCount;
};

// The VSM debug view (kVsmDebugView*, vsmReceiver.hlsli) an output type shows, kVsmDebugViewNone for any other output.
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

// The outcome of a shadow lookup, as bits (DirectLightingResult::shadowLookup).
#define SHADOW_LOOKUP_TAKEN 1u
#define SHADOW_LOOKUP_MISSING 2u // no clipmap had the page
#define SHADOW_LOOKUP_COARSER 4u // a coarser clipmap than the preferred one answered
#define SHADOW_LOOKUP_CLEARED 8u // the sampled texel holds no caster

uint ShadowLookupOutcome(VsmReceiverDebugInfo info)
{
    const bool missing = info.sampledClipmapIndex == 0xFFFFFFFFu;
    return SHADOW_LOOKUP_TAKEN | (missing ? SHADOW_LOOKUP_MISSING : 0u) |
        (!missing && info.sampledClipmapIndex != info.preferredClipmapIndex ? SHADOW_LOOKUP_COARSER : 0u) |
        ((info.flags & kVsmReceiverDebugFlagSampledTexelCleared) != 0u ? SHADOW_LOOKUP_CLEARED : 0u);
}

// The VSM debug views' payload for a lookup, or DEBUG_SENTINEL when the view is not a VSM one.
uint2 VirtualShadowDebugPayload(VsmReceiverDebugInfo info, uint outputType)
{
    const uint view = BrVsmDebugView(outputType);
    if (view == kVsmDebugViewNone)
    {
        return uint2(DEBUG_SENTINEL, DEBUG_SENTINEL);
    }
    if (view == kVsmDebugViewPhysicalPage)
    {
        return PackDebugUint(VsmReceiverDebugPhysicalPageId(info));
    }
    return PackDebugFloat3(VsmReceiverDebugColor(view, info));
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
            const bool collectDebug = lightIndex == localPerFrame.vsmDebugLightIndex && result.shadowLookup == 0u &&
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
                result.shadowLookup = ShadowLookupOutcome(localDebugInfo);
                result.shadowDebugPayload = VirtualShadowDebugPayload(localDebugInfo, localPerFrame.outputType);
            }
            return localOcclusion;
        }
#endif
        return 0.0f;
    }

    float occlusion = 0.0f;
#if !defined(LIGHTING_NO_VIRTUAL_SHADOW_MAPS)
    if (options.virtualShadowMaps && !options.sunShadowKnown && light.shadowViewInfoIndex >= 0)
    {
        ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
        Texture2D<float4> blueNoise = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Noise::BlueNoise2D)];
        VsmReceiverInput receiver;
        receiver.pixel = fragmentInfo.pixelCoords;
        receiver.positionWS = fragmentInfo.fragPosWorldSpace;
        receiver.viewDepth = -fragmentInfo.fragPosViewSpace.z;
        receiver.normalWS = fragmentInfo.normalWS;
        VsmReceiverDebugInfo shadowDebugInfo;
        const VsmDirectionalReceiver lookup = VsmDirectionalLookup(receiver, VsmDebugViewNeedsClipComparison(BrVsmDebugView(perFrame.outputType)), shadowDebugInfo);
        // Packed before the soft shadow's rays, which would hold it in registers.
        if (result.shadowLookup == 0u && lightIndex == perFrame.vsmDebugLightIndex)
        {
            result.shadowLookup = ShadowLookupOutcome(shadowDebugInfo);
            result.shadowDebugPayload = VirtualShadowDebugPayload(shadowDebugInfo, perFrame.outputType);
        }
        occlusion = VsmDirectionalSoftOcclusion(receiver, light.sourceHalfAngleDegrees, blueNoise, lookup);
#if defined(VSM_RECEIVER_TELEMETRY)
        VsmReceiverRecordTelemetry(
            shadowDebugInfo,
            lightIndex == options.sunLightIndex ? max(occlusion, options.sunOcclusion) : occlusion,
            (uint2)fragmentInfo.pixelCoords,
            fragmentInfo.fragPosWorldSpace,
            -fragmentInfo.fragPosViewSpace.z);
#endif
    }
#endif
    if (lightIndex == options.sunLightIndex)
    {
        occlusion = max(occlusion, options.sunOcclusion);
    }
    return occlusion;
}

#if defined(LIGHTING_FORM_SURFACES)
// One visibility query per light, shared by every closure: they lie on the same geometric surface (TG 9.3). A light behind a
// surface that transmits it (OP10.5) is looked up from that side: the receiver's normal offset turned toward the light, so
// the surface does not shadow its own back. Its lookup is the sun's hard one, without the soft shadow's rays (SMRT): what
// passes through is a diffuse lobe that blurs a penumbra anyway, and the rays cost a whole lit surface's shadow (5 ms on a
// full-screen back-lit card) for content that, facing away, cost nothing before.
float EvaluateSurfaceLightOcclusion(
    LightInfo light,
    uint lightIndex,
    LightFragmentData lightData,
    FragmentInfo fragmentInfo,
    Camera mainCamera,
    LIGHTING_SURFACE surface,
    DirectLightingOptions options,
    inout DirectLightingResult result)
{
    if (LightingSurfaceBackLit(surface, lightData.lightToFrag))
    {
        fragmentInfo.normalWS = -fragmentInfo.normalWS;
        light.sourceHalfAngleDegrees = 0.0f;
    }
    return EvaluateLightOcclusion(light, lightIndex, fragmentInfo, mainCamera, options, result);
}

// The sun's shadow before the light loop, into options: the soft shadow's rays are the longest code of a lit pixel, and inside the
// loop the whole surface, its image-based light and the loop's sums stay in registers through them. The caller loads its surface
// again after this, at a pixel the compiler cannot see is the same one (deferred.hlsl), so here only the position is held.
void LightingSunShadowFirst(FragmentInfo fragmentInfo, LIGHTING_SURFACE surface, Camera mainCamera, inout DirectLightingOptions options)
{
#if !defined(LIGHTING_NO_VIRTUAL_SHADOW_MAPS)
    [branch]
    if (options.punctualLights && options.virtualShadowMaps && options.sunLightIndex != LIGHT_INDEX_NONE)
    {
        StructuredBuffer<LightInfo> lights = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::InfoBuffer)];
        ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
        const LightInfo sun = lights[options.sunLightIndex];
        const LightFragmentData lightData = EvaluateLightAtPoint(sun, fragmentInfo.fragPosWorldSpace.xyz);
        // Where the loop makes no lookup, this makes none (AccumulateDirectLight).
        if (LightingSurfaceFacesLight(surface, lightData.lightToFrag, fragmentInfo.viewWS) || BrVsmDebugView(perFrame.outputType) != kVsmDebugViewNone)
        {
            DirectLightingResult result = (DirectLightingResult)0;
            result.shadowDebugPayload = uint2(DEBUG_SENTINEL, DEBUG_SENTINEL);
            options.sunOcclusion = EvaluateSurfaceLightOcclusion(sun, options.sunLightIndex, lightData, fragmentInfo, mainCamera, surface, options, result);
            options.sunShadowLookup = result.shadowLookup;
            options.sunShadowDebugPayload = result.shadowDebugPayload;
        }
    }
#endif
}

void AccumulateDirectLight(
    uint lightIndex,
    FragmentInfo fragmentInfo,
    Camera mainCamera,
    LIGHTING_SURFACE surface,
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
    // Facing away from the light or the viewer, the contribution is exactly zero, so the shadow lookup is skipped: for the
    // sun that is several virtual shadow map samples. VSM debug views still take it. The closures have their own normals;
    // the surface faces the light if any of them does.
    const bool facing = LightingSurfaceFacesLight(surface, lightData.lightToFrag, fragmentInfo.viewWS);
    ConstantBuffer<PerFrameBuffer> facingPerFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (!facing && BrVsmDebugView(facingPerFrame.outputType) == kVsmDebugViewNone)
    {
        return;
    }
    const float occlusion = EvaluateSurfaceLightOcclusion(light, lightIndex, lightData, fragmentInfo, mainCamera, surface, options, result);
    // Full occlusion makes every direct-light term exactly zero.
    if (occlusion >= 1.0f)
    {
        return;
    }
    // f cos per closure, cover transfer included (SlabSurfaceEvaluate), times the light's incident radiance.
    const SlabSurfaceResponse response = LightingSurfaceEvaluate(surface, lightData.lightToFrag, fragmentInfo.viewWS);
    const float3 radiance = (1.0f - occlusion) * LightIncidentRadiance(lightData);
    result.lighting += (response.diffuse + response.specular) * radiance;
    result.diffuse += response.diffuse * radiance;
    result.specular += response.specular * radiance;
}

DirectLightingResult EvaluateDirectLightingSurface(FragmentInfo fragmentInfo, LIGHTING_SURFACE surface, Camera mainCamera, DirectLightingOptions options)
{
    DirectLightingResult result = (DirectLightingResult)0;
    result.shadowLookup = options.sunShadowLookup;
    result.shadowDebugPayload = options.sunShadowDebugPayload;
    // Stochastic lighting shades every analytic light (docs/stochastic_lighting.md); the caller adds its result.
    if (!options.punctualLights || options.stochasticLights)
    {
        return result;
    }

    ConstantBuffer<PerFrameBuffer> perFrameBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
#if defined(PSO_CLUSTERED_LIGHTING)
    // The fragment's froxel in the light grid (lightGrid.hlsli): a contiguous run of light buffer indices. Forward passes
    // define LIGHT_GRID_FORWARD to read the run that covers the froxel in front of the opaque surface.
    const LightGridRange lightRange = LightGridLoadRange(fragmentInfo.pixelCoords, fragmentInfo.fragPosViewSpace.z, perFrameBuffer, mainCamera);
    result.clusterIndex = lightRange.slice;
    result.clusterLightCount = lightRange.count;
    for (uint i = 0; i < lightRange.count; i++)
    {
        AccumulateDirectLight(LightGridLight(lightRange, i), fragmentInfo, mainCamera, surface, options, result);
    }
#else
    StructuredBuffer<unsigned int> activeLightIndices = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::ActiveLightIndices)];
    for (uint i = 0; i < perFrameBuffer.numLights; i++)
    {
        AccumulateDirectLight(activeLightIndices[i], fragmentInfo, mainCamera, surface, options, result);
    }
#endif
    return result;
}

// Image-based, direct and emitted light at a surface, plus what the debug views need.
LightingOutput lightFragmentSurface(FragmentInfo fragmentInfo, LIGHTING_SURFACE surface, Camera mainCamera, uint activeEnvironmentIndex,
    DirectLightingOptions options)
{
    ConstantBuffer<PerFrameBuffer> perFrameBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    LightingOutput output;
    output.diffuse = 0.0f.xxx;
    float3 lighting = float3(0.0, 0.0, 0.0);
#if defined(PSO_IMAGE_BASED_LIGHTING)
    // Specular IBL here only when no reflection pass composites it (PSO_SPECULAR_IBL; specularIBL.hlsl otherwise).
#if defined(PSO_SPECULAR_IBL)
    const bool specularIBL = true;
#else
    const bool specularIBL = false;
#endif
    const SlabLightingResponse ibl = LightingSurfaceIBL(surface, fragmentInfo.viewWS, fragmentInfo.bentNormalWS,
        fragmentInfo.diffuseAmbientOcclusion, activeEnvironmentIndex, true, specularIBL, false, 0.0f.xxx);
    lighting += ibl.diffuse + ibl.specular;
    output.diffuse = ibl.diffuse;
    output.diffuseIBL = ibl.diffuse;
    output.specularIBL = ibl.specular;
#endif

    const DirectLightingResult direct = EvaluateDirectLightingSurface(fragmentInfo, surface, mainCamera, options);
    lighting += direct.lighting;
    output.diffuse += direct.diffuse;
    output.shadowDebugPayload = direct.shadowDebugPayload;
#if defined(PSO_CLUSTERED_LIGHTING)
    output.clusterIndex = direct.clusterIndex;
    output.clusterLightCount = direct.clusterLightCount;
#endif
    output.lighting = lighting + LightingSurfaceEmission(surface, fragmentInfo.viewWS);
    return output;
}
#endif // LIGHTING_FORM_SURFACES

#endif // __LIGHTING_HLSLI__
