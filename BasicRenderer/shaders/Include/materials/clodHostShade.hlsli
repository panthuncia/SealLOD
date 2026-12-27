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

// A thin sheet alone passes the background straight through, by its part of Q (ClodHostSurfaceThrough): its lobe leaves that light out.
#if !defined(SLAB_SURFACE_STRAIGHT_THROUGH_APART) || !SLAB_SURFACE_STRAIGHT_THROUGH_APART
#error "clodHostShade.hlsli: a forward program's defines set SLAB_SURFACE_STRAIGHT_THROUGH_APART (BrMaterialProgramForwardDefines)"
#endif
// The program's kernel first: it sizes the form and tree the lighting's FormSurface holds.
#include "include/materials/clodHostResolve.hlsli"
#define LIGHTING_FORM_SURFACES 1
#define LIGHTING_SLAB_SURFACES 1
// D160: a specular transmission's background comes from the screen here (thin: straight through in Q; thick: refracted), so the
// image-based light through its lobe is left out (formSurface.hlsli).
#define FORM_SURFACE_SPECULAR_THROUGH_SCREEN 1
#define SLAB_LIGHTING_NO_STORAGE 1
#include "include/lighting.hlsli"
#include "include/utilities.hlsli"
#if !defined(LIGHTING_NO_VIRTUAL_SHADOW_MAPS)
#include "VsmShaders/vsmReceiverRequests.hlsli"
#endif

// D160: specular transmission's background (straight through and refracted) only in programs whose closures can hold it
// (materialKernel.hlsli's MATERIALS_KERNEL_SPECULAR_THROUGH, as the capture phases' throughput kernel): the
// others' shade skips the code (+0.09 ms, 3.7%, on the `avboit` cost case's sheets without it). A shade without a fitted program keeps it.
#if SLAB_SURFACE_TRANSMISSION && SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT > 0
#if defined(MATERIALS_KERNEL_SPECULAR_THROUGH)
#define CLOD_HOST_SPECULAR_THROUGH MATERIALS_KERNEL_SPECULAR_THROUGH
#else
#define CLOD_HOST_SPECULAR_THROUGH 1
#endif
#else
#define CLOD_HOST_SPECULAR_THROUGH 0
#endif

#if SLAB_SURFACE_TRANSMISSION && SLAB_REGISTERED_THIN_SHEET_CLOSURE_KINDS != 0
#if defined(MATERIALS_KERNEL_THIN_SHEETS)
#define CLOD_HOST_THIN_SHEETS MATERIALS_KERNEL_THIN_SHEETS
#else
#define CLOD_HOST_THIN_SHEETS 1
#endif
#else
#define CLOD_HOST_THIN_SHEETS 0
#endif

typedef DirectLightingOptions ClodHostShadingOptions;

ClodHostShadingOptions ClodHostMakeShadingOptions(bool shadowMap, bool punctualLights)
{
    return MakeDirectLightingOptions(punctualLights, shadowMap ? SHADOWING_MODE_VIRTUAL_SHADOW_MAPS : SHADOWING_MODE_NONE);
}

float ClodHostSurfaceCoverage(ClodHostSurface surface) { return surface.tree.coverage; }

float3 ClodHostSurfaceThrough(ClodHostSurface surface)
{
    float3 through = MaterialsTreeThroughput(surface.tree);
#if CLOD_HOST_SPECULAR_THROUGH
    // OP10.9: a thin specular transmission passes the background straight through (surfaceLighting.hlsli
    // MaterialsTreeSpecularThrough); a thick one refracts it (ClodHostRefractedBackground).
    through += MaterialsTreeSpecularThrough(surface.tree, surface.viewWS);
#endif
#if CLOD_HOST_THIN_SHEETS
    through += MaterialsTreeSheetsThrough(surface.tree, surface.viewWS);
#endif
    return through;
}

#if CLOD_HOST_SPECULAR_THROUGH
// D160's thick specular transmission (Materials_Overhaul_Plan.md §11.7, OP10.9; KHR's sample viewer's screen-space refraction): the
// opaque background (Builtin::Color::TransmissionBackground, TransmissionBackgroundPass.h: the HDR image after deferred shading, a its
// linear depth) at the point the refracted ray reaches. The ray refracts once, through the front interface at the closure's IOR,
// and runs through the object's thickness (glTF's thicknessFactor, scaled by its node: ClodHostWorldThickness), at most to the opaque depth behind the pixel; without a
// thickness, to that depth, capped at CLOD_HOST_REFRACTION_MAX_PATH. Beer-Lambert along that path with the volume's sigma_a. The
// mip blurs a rough interface: log2(width) x roughness x clamp(2 ior - 2, 0, 1), at most the 11 mips the pass writes. With
// dispersion (Q7) three taps, one IOR per channel.
#define CLOD_HOST_REFRACTION_MAX_PATH 1.0f

// A thickness in the object's units, crossed along the unit world direction r, in world units: r is length(o) object units long, o its
// object-space vector (for orthogonal axes, r's dot product with each axis over the axis' squared length).
float ClodHostWorldThickness(ClodHostSurface surface, float3 r, float thickness)
{
    const float3 lengthSquared = float3(dot(surface.objectAxesWS[0], surface.objectAxesWS[0]), dot(surface.objectAxesWS[1], surface.objectAxesWS[1]),
        dot(surface.objectAxesWS[2], surface.objectAxesWS[2]));
    const float3 o = mul(surface.objectAxesWS, r) / max(lengthSquared, 1.0e-12f);
    return thickness / max(length(o), 1.0e-6f);
}

float3 ClodHostRefractionTap(ClodHostSurface surface, Camera camera, float3 n, float ior, float thickness, float behind, float lod,
    out float path)
{
    const float3 r0 = refract(-surface.viewWS, n, 1.0f / max(ior, 1.0f));
    const float3 r = dot(r0, r0) > 0.0f ? r0 : -surface.viewWS;
    // The camera's depth axis, signed so that the linear depth grows along it.
    const float3 forward = float3(camera.view._13, camera.view._23, camera.view._33) * (surface.positionVS.z < 0.0f ? -1.0f : 1.0f);
    path = min(behind / max(dot(r, forward), 0.25f), thickness > 0.0f ? ClodHostWorldThickness(surface, r, thickness) : CLOD_HOST_REFRACTION_MAX_PATH);
    const float4 clip = mul(float4(surface.positionWS + r * path, 1.0f), camera.viewProjection);
    const float2 ndc = clip.xy / max(clip.w, 1.0e-6f);
    const float2 uv = saturate(float2(0.5f + 0.5f * ndc.x, 0.5f - 0.5f * ndc.y));
    Texture2D<float4> background = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Color::TransmissionBackground)];
    return background.SampleLevel(g_linearClamp, uv, lod).rgb;
}

// lit: the surface's tree as it is lit (FormSurfaceFromTree).
float3 ClodHostRefractedBackground(ClodHostSurface surface, MaterialsLightingSurface lit, Camera camera, uint2 pixel)
{
    float3 sum = 0.0f.xxx;
    [unroll]
    for (uint f = 0; f < MATERIALS_LIGHTING_MAX_CLOSURES; ++f)
    {
        const MaterialsSpecularThrough s = MaterialsTreeClosureSpecularThrough(surface.tree, lit, f, surface.viewWS);
        [branch]
        if (s.thick && any(s.through > 0.0f))
        {
            Texture2D<float4> background = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Color::TransmissionBackground)];
            uint width;
            uint height;
            uint levels;
            background.GetDimensions(0u, width, height, levels);
            const float behind = max(background.Load(int3(min(pixel, uint2(width, height) - 1u), 0)).a - surface.linearDepth, 0.0f);
            const float lod = min(log2(float(width)) * s.roughness * saturate(2.0f * s.ior - 2.0f), float(min(levels, 11u) - 1u));
            float path;
            float3 seen;
            [branch]
            if (s.dispersion > 0.0f)
            {
                // Three taps, the IOR at each channel's wavelength (slabDielectric.hlsli SlabDispersionIor, the Abbe number's definition).
                float pathG;
                float pathB;
                seen.r = ClodHostRefractionTap(surface, camera, s.normal, SlabDispersionIor(s.ior, s.dispersion, 610.0f), s.thickness, behind,
                    lod, path).r;
                seen.g = ClodHostRefractionTap(surface, camera, s.normal, SlabDispersionIor(s.ior, s.dispersion, 550.0f), s.thickness, behind,
                    lod, pathG).g;
                seen.b = ClodHostRefractionTap(surface, camera, s.normal, SlabDispersionIor(s.ior, s.dispersion, 465.0f), s.thickness, behind,
                    lod, pathB).b;
                path = pathG;
            }
            else
            {
                seen = ClodHostRefractionTap(surface, camera, s.normal, s.ior, s.thickness, behind, lod, path);
            }
            sum += s.through * exp(-s.sigmaA * path) * seen;
        }
    }
    return sum;
}
#endif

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
#if !defined(LIGHTING_NO_VIRTUAL_SHADOW_MAPS)
    // Shadow pages are marked from the opaque depth, which does not hold this surface.
    if (options.virtualShadowMaps)
    {
        VsmRequestReceiverPages(pixel, -surface.positionVS.z);
    }
#endif
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    const FormSurface lit = FormSurfaceFromTree(surface.tree, surface.viewWS);
    float3 radiance = lightFragmentSurface(fragment, lit, camera, perFrame.activeEnvironmentIndex, options).lighting;
#if CLOD_HOST_SPECULAR_THROUGH
    radiance += ClodHostRefractedBackground(surface, lit.lit, camera, pixel);
#endif
    return radiance;
}

#endif // BR_CLOD_HOST_SHADE_HLSLI
