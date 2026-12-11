#ifndef BR_CLOD_HOST_SHADE_HLSLI
#define BR_CLOD_HOST_SHADE_HLSLI

// BasicRenderer's implementation of the CLod shade interface (CLodHost/clod_material_shade.hlsli). The surface is BR's resolve
// sample (ClodShadingSample, clodHostResolve.hlsli), the options BR's DirectLightingOptions, and the radiance BR's light loop
// (lightFragmentSurface) over the fragment FillFragmentInfoDirect makes of the surface, lit as a transparent surface without
// screen-space AO.
//
// Both paths answer with oit.fragment.v3's two values (Plugins/Transparency oitFragment.hlsli; Materials_Cutover.md stage 6b): the
// throughput Q per channel (ClodHostSurfaceThrough) and the radiance premultiplied by coverage (ClodHostShadeSurface).
//
// The fixed path (docs/material/Slab_Implementation_Plan.md P4.6) lights a surface built in registers from the material
// (BuildSlabMaterialSurface): the radiance L of the covered part. Its coverage C passes light untinted: a glTF BLEND alpha and
// OpenPBR's geometry_opacity are coverage (glTF 2.0 "Alpha Coverage", composited with Porter-Duff over; OpenPBR 1.1
// "Geometry"), and the covered part is opaque (the lowering ignores transmission), so Q = 1 - C and the radiance is C L.
//
// A blended program's forward bucket (BR_MATERIALS_FORWARD_PROGRAM; Materials_Cutover.md stage 6) has the program's fitted
// tree instead (clodHostProgramSurface.hlsli), lit as the deferred passes light a stored tree: a FormSurface
// (LIGHTING_FORM_SURFACES; slab/formSurface.hlsli's FormSurfaceFromTree). Its Q is the tree's (1 - C) + U, U = C T the occupied
// transmittance (MaterialsTreeThroughput). The tree's closure weights carry C (a blended program), so its lighting is already
// C L. Every tree is lit through the general class: lighting a one-closure tree as the simple class saved 1.6% of the shading
// pass (stage 6), and the pass's cost is the kernel's.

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
#include "include/materials/oldPathCounters.hlsli"

typedef DirectLightingOptions ClodHostShadingOptions;

ClodHostShadingOptions ClodHostMakeShadingOptions(bool shadowMap, bool punctualLights)
{
    return MakeDirectLightingOptions(punctualLights, shadowMap ? SHADOWING_MODE_VIRTUAL_SHADOW_MAPS : SHADOWING_MODE_NONE);
}

#if defined(BR_MATERIALS_FORWARD_PROGRAM)
float3 ClodHostSurfaceThrough(ClodHostSurface surface)
{
    return MaterialsTreeThroughput(surface.tree);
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
    return lightFragmentSurface(fragment, lit, camera, perFrame.activeEnvironmentIndex, options).lighting;
}
#else

// Coverage blocks what it covers (above): Q = 1 - C.
float3 ClodHostSurfaceThrough(ClodHostSurface surface)
{
    return (1.0f - saturate(surface.materialInputs.opacity)).xxx;
}

float3 ClodHostShadeSurface(ClodHostSurface surface, Camera camera, uint2 pixel, bool isFrontFace, ClodHostShadingOptions options)
{
    // Stage 14a's counters: AVBOIT includes this under the OIT fragment contract, the deep visibility resolve without it.
#if defined(OIT_FRAGMENT_EXPECTED_VERSION)
    BrCountOldPath(BR_OLD_PATH_FORWARD);
#else
    BrCountOldPath(BR_OLD_PATH_DEEP_VISIBILITY);
#endif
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
    return saturate(surface.materialInputs.opacity) * lightFragmentSurface(fragment, lit, camera, perFrame.activeEnvironmentIndex, options).lighting;
}
#endif

#endif // BR_CLOD_HOST_SHADE_HLSLI
