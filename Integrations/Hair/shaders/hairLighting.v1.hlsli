#ifndef BR_HAIR_LIGHTING_V1_HLSLI
#define BR_HAIR_LIGHTING_V1_HLSLI

// BasicRenderer's hair.lighting.v1 (Plugins/Hair/shaders/interfaces/hairLighting.v1.hlsli), made of the renderer's own
// pieces: the light model (EvaluateLightAtPoint, LightIncidentRadiance), the occlusion lookup (EvaluateLightOcclusion: the
// virtual shadow map for the sun and for spot and point lights with faces), the light grid's forward runs and the active
// light list, and the environment's spherical harmonics. The resources are those lighting.hlsli reads for these functions
// (BrHairShaderInterfaces.cpp); the virtual shadow map's are declared only when it is built.

// A hair vertex can lie anywhere in front of the opaque surface: read the light grid's forward runs.
#ifndef LIGHT_GRID_FORWARD
#define LIGHT_GRID_FORWARD 1
#endif

#include "HairHost/brHairHostCommon.hlsli"
#include "include/lighting.hlsli"

typedef LightInfo HairLight;
typedef LightFragmentData HairLightSample;
typedef DirectLightingOptions HairLightingOptions;
typedef DirectLightingResult HairLightingLookups;
typedef LightGridRange HairLightGridRange;

// The lighting switches as a lighting pass's root constants give them (MiscShadowingMode, MiscEnablePunctualLights).
// Stochastic lighting has no entry for a receiver that is not a surface, and no shadow map: hair is then lit by every
// light, unshadowed.
HairLightingOptions HairLightingLoadOptions()
{
    return DirectLightingOptionsFromRoot();
}

bool HairLightingPunctualLightsEnabled(HairLightingOptions options)
{
    return options.punctualLights;
}

bool HairLightingShadowMapsEnabled(HairLightingOptions options)
{
    return options.virtualShadowMaps;
}

HairLightingLookups HairLightingInitLookups()
{
    DirectLightingResult lookups = (DirectLightingResult)0;
    lookups.hasShadowDebug = false;
    lookups.shadowDebug = CLodVirtualShadowInitDebugInfo(0xFFFFFFFFu);
    return lookups;
}

// The shadow lookup the renderer reports is that of the light its shadow map debug views show: the sun, unless the user
// picked another.
void HairLightingLookupOutcome(HairLightingLookups lookups, out bool lookedUp, out bool missing, out bool coarser, out bool cleared)
{
    lookedUp = lookups.hasShadowDebug;
    missing = lookedUp && lookups.shadowDebug.sampledClipmapIndex == 0xFFFFFFFFu;
    coarser = lookedUp && !missing && lookups.shadowDebug.sampledClipmapIndex != lookups.shadowDebug.preferredClipmapIndex;
    cleared = lookedUp && (lookups.shadowDebug.flags & kCLodVirtualShadowDebugFlagSampledTexelCleared) != 0u;
}

HairLightGridRange HairLightingLoadGridRange(float2 pixel, float viewDepthZ, OrgCamera camera)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return LightGridLoadRange(pixel, viewDepthZ, perFrame, BrHairCamera(camera));
}

uint HairLightGridCount(HairLightGridRange range)
{
    return range.count;
}

uint HairLightGridLight(HairLightGridRange range, uint i)
{
    return LightGridLight(range, i);
}

uint HairLightingActiveLightCount()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return perFrame.numLights;
}

uint HairLightingActiveLight(uint i)
{
    StructuredBuffer<uint> activeLightIndices = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::ActiveLightIndices)];
    return activeLightIndices[i];
}

HairLight HairLightingLoadLight(uint lightIndex)
{
    StructuredBuffer<LightInfo> lights = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::InfoBuffer)];
    return lights[lightIndex];
}

bool HairLightIsDirectional(HairLight light)
{
    return light.type == LIGHT_TYPE_DIRECTIONAL;
}

bool HairLightingIsSun(uint lightIndex)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return lightIndex == perFrame.sunLightIndex;
}

HairLightSample HairLightingEvaluate(HairLight light, float3 position)
{
    return EvaluateLightAtPoint(light, position);
}

bool HairLightingInRange(HairLight light, HairLightSample lightSample)
{
    return LightInRange(light, lightSample);
}

float3 HairLightingRadiance(HairLightSample lightSample)
{
    return LightIncidentRadiance(lightSample);
}

float3 HairLightSampleDirection(HairLightSample lightSample)
{
    return lightSample.lightToFrag;
}

float HairLightSampleDistance(HairLightSample lightSample)
{
    return lightSample.distance;
}

// The receiver as the renderer's fragment: the position, its pixel and, as the normal, the receiver's direction. The rest
// of the fragment is zero, and the occlusion lookup does not read it.
float HairLightingOcclusion(HairLight light, uint lightIndex, HairLightReceiver receiver, OrgCamera camera, HairLightingOptions options,
    inout HairLightingLookups lookups)
{
    FragmentInfo fragment = (FragmentInfo)0;
    fragment.fragPosWorldSpace = receiver.position;
    fragment.fragPosViewSpace = receiver.viewPosition;
    fragment.pixelCoords = receiver.pixel;
    fragment.normalWS = receiver.direction;
    return EvaluateLightOcclusion(light, lightIndex, fragment, BrHairCamera(camera), options, lookups);
}

// An occluder between the point and the point `exitDistance` along `toLight`, in the virtual shadow map's cached pages.
// False where those do not answer: no page, no cached content, or a clipmap in which hair is drawn into the cached pages
// itself.
bool HairLightingOpaqueInsideBox(float3 position, float3 toLight, float exitDistance, float receiverBias, uint staticPages)
{
#if defined(LIGHTING_NO_VIRTUAL_SHADOW_MAPS)
    return false;
#else
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    const uint activeClipmapCount = min(perFrame.numDirectionalClipmaps, kCLodVirtualShadowClipmapCount);
    if (activeClipmapCount == 0u || staticPages == 0xFFFFFFFFu)
    {
        return false;
    }
    StructuredBuffer<CLodVirtualShadowClipmapInfo> clipmapInfos = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Shadows::CLodClipmapInfo)];
    StructuredBuffer<CLodVirtualShadowMainCameraInfo> compactMainCameraBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Shadows::CLodCompactMainCamera)];
    StructuredBuffer<CLodVirtualShadowCompactShadowCameraInfo> compactShadowCameraBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Shadows::CLodCompactShadowCameras)];
    StructuredBuffer<float4> directionalPageViewInfo = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Shadows::CLodDirectionalPageViewInfo)];
    Texture2DArray<uint> pageTable = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Shadows::CLodPageTable)];
    Texture2D<uint> staticPageAtlas = ResourceDescriptorHeap[staticPages];
    // The renderer's own single-texel lookup, given the cached pages in place of the frame's.
    CLodVirtualShadowDebugInfo info;
    const CLodVirtualShadowLookupResult lookup = CLodVirtualShadowLookupDirectionalOcclusion(position, toLight, activeClipmapCount,
        clipmapInfos, compactMainCameraBuffer, compactShadowCameraBuffer, directionalPageViewInfo, pageTable, staticPageAtlas,
        float2(0.0f, 0.0f), info);
    if (lookup.valid == 0u || lookup.depthAvailable == 0u || lookup.sampledClipmapIndex >= activeClipmapCount ||
        (lookup.clipmapInfo.flags & kCLodVirtualShadowClipmapDynamicSkinnedFlag) == 0u ||
        (info.sampledPageEntry & kCLodVirtualShadowContentValidMask) == 0u)
    {
        return false;
    }
    // A cached page's depths are along the light from where the clipmap's view was when the page was drawn.
    const CLodVirtualShadowCompactShadowCameraInfo lightCamera = compactShadowCameraBuffer[lookup.sampledClipmapIndex];
    const float occluderDepth = lookup.closestDepth + directionalPageViewInfo[lookup.sampledPhysicalPageIndex].z - lightCamera.view[3][2];
    const float occluderDistance = -mul(float4(position, 1.0f), lightCamera.view).z - occluderDepth;
    // The texel's depth is that of a surface that may slope across it: an occluder has to be clear of the point.
    return occluderDistance > receiverBias + 2.0f * lookup.clipmapInfo.texelWorldSize && occluderDistance <= exitDistance;
#endif
}

// The renderer keeps the spherical harmonics convolved with the cosine lobe (irradianceSH, IBL.hlsli), scaled to integers.
HairEnvironmentSH HairLightingLoadEnvironment()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<EnvironmentInfo> environments = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::InfoBuffer)];
    const EnvironmentInfo info = environments[perFrame.activeEnvironmentIndex];
    HairEnvironmentSH environment;
    for (uint i = 0u; i < 9u; ++i)
    {
        environment.coefficients[i] = float3(info.sphericalHarmonics[3u * i], info.sphericalHarmonics[3u * i + 1u],
            info.sphericalHarmonics[3u * i + 2u]) * (info.sphericalHarmonicsScale * SH_FLOAT_SCALE_INVERSE);
    }
    return environment;
}

#endif // BR_HAIR_LIGHTING_V1_HLSLI
