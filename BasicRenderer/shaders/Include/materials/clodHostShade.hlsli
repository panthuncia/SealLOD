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
//
// A blended program's forward bucket (BR_MATERIALS_FORWARD_PROGRAM; Materials_Cutover.md stage 6) has the program's fitted
// tree instead (clodHostProgramSurface.hlsli), lit as the deferred passes light a stored tree: a FormSurface
// (LIGHTING_FORM_SURFACES; slab/formSurface.hlsli's FormSurfaceFromTree). Its through-transmission is Q = (1 - C) + U per
// channel, U = C T the occupied transmittance: opacity 1 - exp(mean ln Q) and tint Q (chromatic extinction, above). The
// tree's closure weights already carry C, so its lighting is the fragment's C L; AVBOIT weights the radiance by the opacity,
// so the host returns C L / opacity. Without transmission (U = 0) that is opacity C, a grey tint (plain extinction) and L,
// as the fixed path. Every tree is lit through the general class: lighting a one-closure tree as the simple class saved 1.6%
// of the shading pass (stage 6), and the pass's cost is the kernel's.

#if defined(BR_MATERIALS_FORWARD_PROGRAM)
// The program's kernel first: it sizes the form and tree the lighting's FormSurface holds.
#include "include/materials/clodHostResolve.hlsli"
#define LIGHTING_FORM_SURFACES 1
#endif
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

#if defined(BR_MATERIALS_FORWARD_PROGRAM)
// Q, clamped as AVBOIT's chromatic extinction clamps a tint (avboitCommon.hlsli).
float3 ClodProgramSurfaceThrough(ClodHostSurface surface)
{
    return clamp((1.0f - saturate(surface.tree.coverage)).xxx + surface.occupied, 1.0e-3f, 1.0f);
}

float ClodHostSurfaceOpacity(ClodHostSurface surface)
{
    const float3 lnQ = log(ClodProgramSurfaceThrough(surface));
    return 1.0f - exp((lnQ.x + lnQ.y + lnQ.z) / 3.0f);
}

float3 ClodHostSurfaceTransmissionTint(ClodHostSurface surface)
{
    return ClodProgramSurfaceThrough(surface);
}

float3 ClodHostShadeSurface(ClodHostSurface surface, Camera camera, uint2 pixel, bool isFrontFace, ClodHostShadingOptions options)
{
    FragmentInfo fragment = (FragmentInfo)0;
    fragment.pixelCoords = float2(pixel);
    fragment.fragPosWorldSpace = surface.positionWS;
    fragment.fragPosViewSpace = surface.positionVS;
    fragment.normalWS = surface.normalWS;
    fragment.viewWS = surface.viewWS;
    fragment.bentNormalWS = surface.normalWS;
    fragment.diffuseAmbientOcclusion = surface.tree.occlusion;
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    const FormSurface lit = FormSurfaceFromTree(surface.tree, surface.viewWS);
    const float3 radiance = lightFragmentSurface(fragment, lit, camera, perFrame.activeEnvironmentIndex, options).lighting;
    const float opacity = ClodHostSurfaceOpacity(surface);
    return opacity > 0.0f ? radiance / opacity : 0.0f.xxx;
}
#else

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
#endif

#endif // BR_CLOD_HOST_SHADE_HLSLI
