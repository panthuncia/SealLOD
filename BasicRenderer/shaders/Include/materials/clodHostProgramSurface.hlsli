#ifndef BR_CLOD_HOST_PROGRAM_SURFACE_HLSLI
#define BR_CLOD_HOST_PROGRAM_SURFACE_HLSLI

// BasicRenderer's resolve for a blended program's forward bucket (docs/material/Materials_Cutover.md stage 6, C6). The bucket's
// AVBOIT pipelines are compiled with one program (MATERIAL_PROGRAM_FILE and MATERIAL_PROGRAM: BrMaterialProgramForwardDefines).
// The surface is that program's fitted tree at the fragment, in registers: the kernel the program's bin runs
// (materialKernel.hlsli, preset 0) on the triangle CLod fetched for the fragment (CLOD_AVBOIT_SURFACE_FETCH), through the
// program host's sample (materials_program_host.hlsli) and the row's binding (Materials::Programs::Bindings). The tree carries
// the coverage C and the occupied transmittance U; the shade host (clodHostShade.hlsli) gives AVBOIT its throughput
// (MaterialsTreeThroughput) and lights the tree as a FormSurface.
//
// The two-sided flip is the bin's (materials_program_pixel.hlsli): a two-sided program seen from behind shades the side facing
// the viewer. CLod fetched a back face with corners 1 and 2 swapped, which turns the derivatives' winding too, so the face
// the camera sees is the swap's and the winding's disagreement.

#include "MaterialsShaders/include/surfaceTargets.hlsli"
#include "MaterialsShaders/include/slabTableLoads.hlsli"
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIAL_PROGRAM_FILE
#include "MaterialsShaders/include/materialKernel.hlsli"

struct ClodProgramSurface
{
    MaterialsTree tree;   // the fitted tree (preset 0), normals as the program made them; C and U = C T at normal incidence
    float linearDepth;
    float3 positionWS;
    float3 positionVS;
    float3 normalWS;      // the shading normal, toward the viewer
    float3 viewWS;        // unit, toward the viewer
};

typedef ClodProgramSurface ClodHostSurface;

bool ClodHostEvaluateSurface(inout ClodGeometrySample geo, ClodCamera cam, out ClodHostSurface surface)
{
    surface = (ClodHostSurface)0;
    float3 p0, p1, p2;
    ClodFetchSurfaceCorners(geo, p0, p1, p2);
    ClodFetchSurface(geo, cam, p0, p1, p2, true, false);

    StructuredBuffer<uint4> bindings = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Bindings)];
    StructuredBuffer<MaterialsInstanceRow> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Rows)];
    const uint4 binding = bindings[ClodHostMaterialDataIndex(geo.materialSlot)];
    // A row held in this bucket is not live on the program yet (clodHostMaterial.hlsli): it draws nothing.
    if (binding.x == 0u || ClodHostForwardHeld(geo.materialSlot))
    {
        return false;
    }
    MaterialsHostKernelInput input = (MaterialsHostKernelInput)0;
    input.geo = geo;
    input.instanceRow = binding.x - 1u;
    if (MATERIAL_PROGRAM::kTwoSided != 0u && geo.isBackface != geo.derivativesBackFacing)
    {
        input.geo.normalWS = -input.geo.normalWS;
        input.geo.normalOS = -input.geo.normalOS;
    }
    const float3 v = normalize(cam.positionWorldSpace.xyz - geo.positionWS);
    const MaterialsForm form = MaterialsEvaluateFittedKernel(input, rows[input.instanceRow], v, 0u);
    surface.tree = MaterialsTreeFromForm(form);
    surface.linearDepth = geo.linearDepth;
    surface.positionWS = geo.positionWS;
    surface.positionVS = geo.positionVS;
    surface.normalWS = dot(input.geo.normalWS, v) < 0.0f ? -input.geo.normalWS : input.geo.normalWS;
    surface.viewWS = v;
    return true;
}

#define ClodHostSurfaceLinearDepth(s) ((s).linearDepth)

#endif // BR_CLOD_HOST_PROGRAM_SURFACE_HLSLI
