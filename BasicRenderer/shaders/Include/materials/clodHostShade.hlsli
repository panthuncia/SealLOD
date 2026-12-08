#ifndef BR_CLOD_HOST_SHADE_HLSLI
#define BR_CLOD_HOST_SHADE_HLSLI

// BasicRenderer's implementation of the CLod shade interface (CLodHost/clod_material_shade.hlsli). The surface is BR's resolve
// sample (ClodShadingSample, clodHostResolve.hlsli), the options BR's DirectLightingOptions, and the radiance BR's light loop
// (lightFragmentSurface) over the fragment FillFragmentInfoDirect makes of the surface, lit as a transparent surface without
// screen-space AO.
//
// The surface (docs/material/Slab_Implementation_Plan.md P4.6) is lit through the shared closure API, its surface built in
// registers from the material (BuildSlabMaterialSurface): the radiance of the covered part, which AVBOIT weights by the
// opacity. Its coverage C passes light untinted: a glTF BLEND alpha and OpenPBR's geometry_opacity are coverage (glTF 2.0
// "Alpha Coverage", composited with Porter-Duff over; OpenPBR 1.1 "Geometry"), and the covered part is opaque (the
// lowering ignores transmission), so its through-transmission is Q = (1 - C) + C T with T = 0, grey: opacity C and a white
// tint represent it exactly. (OIT's chromatic extinction can also carry any per-channel Q: opacity 1 - exp(mean ln Q) and
// tint Q give optical depth -ln Q per channel, so a thin absorbing slab with T > 0 needs no new fragment interface.)

#define LIGHTING_SLAB_SURFACES 1
#define SLAB_LIGHTING_NO_STORAGE 1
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

// White: opacity is coverage (above).
float3 ClodHostSurfaceTransmissionTint(ClodHostSurface surface)
{
    return 1.0f.xxx;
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
    SlabSurface lit;
    BuildSlabMaterialSurface(fragment, surface.materialInputs, lit);
    return lightFragmentSurface(fragment, lit, camera, perFrame.activeEnvironmentIndex, options).lighting;
}

#endif // BR_CLOD_HOST_SHADE_HLSLI
