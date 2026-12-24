#ifndef BR_HAIR_SURFACE_WRITE_HLSLI
#define BR_HAIR_SURFACE_WRITE_HLSLI

// BasicRenderer's hair.surface.write (Plugins/Hair/shaders/interfaces/hairSurfaceWrite.hlsli): the canonical surface
// through the material system's contributor interface (materials.surface.write, MaterialsShaders/include/materialSurfaceWrite.hlsli) on
// its material path: the surface path's material is one slab, header Single, lit by the generic lighting like any slab
// (P5b.3); semantic family SARP_SURFACE_HAIR, no material row. The slab's values come from a material program's kernel
// (OP5 stage 12, below): the groom's surface colour and roughness over a dielectric F0, as hairResolve.hlsl's placeholder.
// The fibre BSDF lights the layered path, which writes no surface. And the depth in the three forms the frame holds it
// (PerViewPrimaryDepthCopyCS). Resources: materials.surface.write's, the program's slab tables, mip 0 of
// Builtin::PrimaryCamera::LinearDepthMap, Builtin::PrimaryCamera::ProjectedDepthTexture and Builtin::Surface::DeviceDepth
// (BrHairShaderInterfaces.cpp).

#include "HairHost/brHairHostCommon.hlsli"
#include "MaterialsShaders/include/materialSurfaceWrite.hlsli"

// The material program (Materials_Cutover.md stage 12): BrHairShaderInterfaces.cpp registers it and adds its defines to the
// resolve, so the surface comes from the program's kernel at the pixel, called with hair's fetch (hairProgramHost.hlsli). A
// pipeline without them (the probe, which includes this file but writes nothing) and BR_HAIR_MATERIAL_PROGRAM=0 keep the
// sample's values as they are.
#if defined(BR_HAIR_MATERIAL_PROGRAM)
#include "MaterialsShaders/include/slabTableLoads.hlsli"
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIAL_PROGRAM_FILE
#include "MaterialsShaders/include/materialKernel.hlsli"
#endif

// SARP_SURFACE_HAIR (include/SARP/RenderModule/Surface.h).
#define BR_HAIR_SURFACE_SEMANTIC_FAMILY 9u

void HairSurfaceWrite(uint2 pixel, HairSurfaceSample surface)
{
    ContributorSurfaceInputs inputs = MakeContributorSurfaceInputs(SURFACE_CONTRIBUTOR_PATH_SLAB);
    inputs.objectId = surface.objectId;
    inputs.materialId = surface.materialId;
    inputs.semanticFamily = BR_HAIR_SURFACE_SEMANTIC_FAMILY;
#if defined(BR_HAIR_MATERIAL_PROGRAM)
    // The kernel at the pixel. The frame around the shading normal has its tangent along the strand (any direction when the
    // strand is seen end on).
    const float3 cameraPosition = HairLoadMainCamera().positionWorldSpace.xyz;
    float3 tangent = surface.tangent - surface.normal * dot(surface.tangent, surface.normal);
    tangent = dot(tangent, tangent) > 1.0e-8f ? normalize(tangent) :
        normalize(abs(surface.normal.y) < 0.99f ? cross(float3(0.0f, 1.0f, 0.0f), surface.normal) : cross(float3(1.0f, 0.0f, 0.0f), surface.normal));
    MaterialsHostKernelInput programInput = (MaterialsHostKernelInput)0;
    programInput.sample.positionWS = surface.position;
    programInput.sample.normalWS = surface.normal;
    programInput.sample.tangentWS = tangent;
    programInput.sample.bitangentWS = cross(surface.normal, tangent);
    programInput.sample.cameraPosition = cameraPosition;
    programInput.sample.surface = surface;
    MaterialsInstanceRow programRow = (MaterialsInstanceRow)0;
    const MaterialsForm programForm = MaterialsEvaluateFittedKernel(programInput, programRow, normalize(cameraPosition - surface.position),
        MATERIAL_PROGRAM::kFitSurfacePreset);
    const MaterialsTree programTree = MaterialsTreeFromForm(programForm);
    // One slab: the guide closure is the surface (a contributor's pixel is simple).
    const MaterialsClosure programClosure = programTree.closures[max(MaterialsTreeGuideClosure(programTree), 0)];
    inputs.normal = programClosure.normal;
    inputs.diffuseAlbedo = programClosure.diffuseAlbedo;
    inputs.opacity = programTree.coverage;
    inputs.f0 = programClosure.f0;
    inputs.perceptualRoughness = programClosure.roughness;
    inputs.ambientOcclusion = programTree.occlusion;
    inputs.emissive = programTree.emission;
#else
    inputs.normal = surface.normal;
    inputs.diffuseAlbedo = surface.baseColor;
    inputs.opacity = surface.opacity;
    inputs.f0 = surface.specularColor;
    inputs.perceptualRoughness = surface.roughness;
    inputs.ambientOcclusion = surface.ambientOcclusion;
    inputs.emissive = surface.emissive;
#endif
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
