#ifndef BR_CLOD_HOST_SHADE_HLSLI
#define BR_CLOD_HOST_SHADE_HLSLI

// The fragments this interface shades are transparent and lie anywhere in front of the opaque surface: they read the light
// grid's forward runs (lightGrid.hlsli). Set before anything here includes the grid; a shader that included it first, with the
// opaque runs, would light its fragments with the wrong lights.
#if defined(LIGHT_GRID_FORWARD) && !LIGHT_GRID_FORWARD
#error "clodHostShade.hlsli: lightGrid.hlsli was included before the CLod shade interface, with the opaque runs (LIGHT_GRID_FORWARD 0)"
#endif
#ifndef LIGHT_GRID_FORWARD
#define LIGHT_GRID_FORWARD 1
#endif

// BasicRenderer's implementation of the CLod shade interface (CLodHost/clod_material_shade.hlsli). Both functions answer with
// oit.fragment's two values (Plugins/Transparency oitFragment.hlsli; Materials_Cutover.md stage 6b): the throughput Q per
// channel (ClodHostSurfaceThrough) and the radiance premultiplied by coverage (ClodHostShadeSurface).
//
// Only a blended program's forward bucket shades (BR_MATERIALS_FORWARD_PROGRAM; Materials_Cutover.md stage 6). Its surface is the
// program's fitted tree (clodHostProgramSurface.hlsli), lit as the deferred passes light a stored tree: a FormSurface
// (LIGHTING_FORM_SURFACES; slab/formSurface.hlsli's FormSurfaceFromTree). Its Q is the tree's (1 - C) + U, U = C T the occupied
// transmittance (MaterialsTreeThroughput). The tree's closure weights carry C (a blended program), so its lighting is already
// C L. Every tree is lit through the general class: lighting a one-closure tree as the simple class saved 1.6% of the shading
// pass (stage 6), and the pass's cost is the kernel's.
//
// No other pipeline shades a surface (clodHostResolve.hlsli): a material's own bucket is skipped by the passes that shade
// (stage 14f), and the fixed forward path that lit a material's inputs here is gone (stage 14c).

// The program's kernel first: it sizes the form and tree the lighting's FormSurface holds.
#include "include/materials/clodHostResolve.hlsli"
#define LIGHTING_FORM_SURFACES 1
#define LIGHTING_SLAB_SURFACES 1
#define SLAB_LIGHTING_NO_STORAGE 1
#include "include/lighting.hlsli"
#include "include/utilities.hlsli"

typedef DirectLightingOptions ClodHostShadingOptions;

ClodHostShadingOptions ClodHostMakeShadingOptions(bool shadowMap, bool punctualLights)
{
    return MakeDirectLightingOptions(punctualLights, shadowMap ? SHADOWING_MODE_VIRTUAL_SHADOW_MAPS : SHADOWING_MODE_NONE);
}

float3 ClodHostSurfaceThrough(ClodHostSurface surface)
{
    float3 through = MaterialsTreeThroughput(surface.tree);
#if SLAB_SURFACE_TRANSMISSION && SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT > 0
    // OP10.9: specular transmission passes the background straight through (surfaceLighting.hlsli MaterialsTreeSpecularThrough).
    through += MaterialsTreeSpecularThrough(surface.tree, surface.viewWS);
#endif
    return through;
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

#endif // BR_CLOD_HOST_SHADE_HLSLI
