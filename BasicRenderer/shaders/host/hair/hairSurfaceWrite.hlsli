#ifndef BR_HAIR_SURFACE_WRITE_HLSLI
#define BR_HAIR_SURFACE_WRITE_HLSLI

// BasicRenderer's hair.surface.write (Plugins/Hair/shaders/interfaces/hairSurfaceWrite.hlsli): the canonical surface
// through the material system's contributor interface (materials.surface.write, include/slab/surfaceContributor.hlsli) on
// its material path: the surface path's placeholder material (the groom's surface colour and roughness over a dielectric
// F0, hairResolve.hlsl) is one slab, header Single, lit by the generic lighting like any slab (P5b.3); semantic family
// SARP_SURFACE_HAIR, no material row. The fibre BSDF lights the layered path, which writes no surface. And the depth in the three forms the frame
// holds it (PerViewPrimaryDepthCopyCS). Resources: materials.surface.write's, mip 0 of Builtin::PrimaryCamera::LinearDepthMap,
// Builtin::PrimaryCamera::ProjectedDepthTexture and Builtin::Surface::DeviceDepth, all written (BrHairShaderInterfaces.cpp).

#include "HairHost/brHairHostCommon.hlsli"
#include "include/slab/surfaceContributor.hlsli"

// SARP_SURFACE_HAIR (include/SARP/RenderModule/Surface.h).
#define BR_HAIR_SURFACE_SEMANTIC_FAMILY 9u

void HairSurfaceWrite(uint2 pixel, HairSurfaceSample surface)
{
    ContributorSurfaceInputs inputs = MakeContributorSurfaceInputs(SURFACE_CONTRIBUTOR_PATH_SLAB);
    inputs.objectId = surface.objectId;
    inputs.materialId = surface.materialId;
    inputs.semanticFamily = BR_HAIR_SURFACE_SEMANTIC_FAMILY;
    inputs.normal = surface.normal;
    inputs.diffuseAlbedo = surface.baseColor;
    inputs.opacity = surface.opacity;
    inputs.f0 = surface.specularColor;
    inputs.perceptualRoughness = surface.roughness;
    inputs.ambientOcclusion = surface.ambientOcclusion;
    inputs.emissive = surface.emissive;
    inputs.motion = surface.motion;
    // The record index is the pixel's own (surface.recordIndex is y * width + x, as ContributorSurfaceRecordIndex).
    MaterialsWriteSurface(pixel, inputs);
}

// Linear view depth, and device depth for the unjittered projection twice: the projected depth the passes after this one
// read, and the canonical surface's own.
void HairSurfaceWriteDepth(uint2 pixel, float linearDepth, float deviceDepth)
{
    RWTexture2D<float> linearDepthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::LinearDepthMap)];
    RWTexture2D<float> projectedDepthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::ProjectedDepthTexture)];
    RWTexture2D<float> deviceDepthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::DeviceDepth)];
    linearDepthTexture[pixel] = linearDepth;
    projectedDepthTexture[pixel] = deviceDepth;
    deviceDepthTexture[pixel] = deviceDepth;
}

#endif // BR_HAIR_SURFACE_WRITE_HLSLI
