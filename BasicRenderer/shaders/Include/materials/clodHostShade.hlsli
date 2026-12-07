#ifndef BR_CLOD_HOST_SHADE_HLSLI
#define BR_CLOD_HOST_SHADE_HLSLI

// BasicRenderer's implementation of the CLod shade interface (CLodHost/clod_material_shade.hlsli). The surface is BR's resolve
// sample (ClodShadingSample, clodHostResolve.hlsli), the options BR's DirectLightingOptions, and the radiance BR's light loop
// (lightFragmentColor) over the fragment FillFragmentInfoDirect makes of the surface, lit as a transparent surface without
// screen-space AO.

#include "include/lighting.hlsli"
#include "include/utilities.hlsli"
#include "include/materials/clodHostResolve.hlsli"

typedef DirectLightingOptions ClodHostShadingOptions;

ClodHostShadingOptions ClodHostMakeShadingOptions(bool shadowMap, bool punctualLights)
{
    return MakeDirectLightingOptions(punctualLights, shadowMap ? SHADOWING_MODE_VIRTUAL_SHADOW_MAPS : SHADOWING_MODE_NONE);
}

float ClodHostSurfaceOpacity(ClodHostSurface surface)
{
    return surface.materialInputs.opacity;
}

// The base colour as the OpenPBR base lobe weights it: the fragment's albedo (PopulateFragmentInfoFromOpenPBR).
float3 ClodHostSurfaceTransmissionTint(ClodHostSurface surface)
{
    const OpenPBRMaterialInfo openPBRMaterialInfo = LoadOpenPBRMaterialInfo(surface.materialInputs.openPBRMaterialDataIndex);
    return saturate(surface.materialInputs.albedo * saturate(openPBRMaterialInfo.baseWeight));
}

float3 ClodHostShadeSurface(ClodHostSurface surface, Camera camera, uint2 pixel, bool isFrontFace, ClodHostShadingOptions options)
{
    FragmentInfo fragment = (FragmentInfo)0;
    fragment.pixelCoords = float2(pixel);
    fragment.fragPosWorldSpace = surface.positionWS;
    fragment.fragPosViewSpace = surface.positionVS;
    const float3 viewWS = normalize(camera.positionWorldSpace.xyz - surface.positionWS);
    FillFragmentInfoDirect(fragment, surface.materialInputs, viewWS, float2(pixel), SCREEN_SPACE_AO_MODE_OFF, true, isFrontFace,
        surface.materialFlags);
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return lightFragmentColor(fragment, camera, perFrame.activeEnvironmentIndex, ResourceDescriptorIndex(Builtin::Environment::InfoBuffer),
        options);
}

#endif // BR_CLOD_HOST_SHADE_HLSLI
