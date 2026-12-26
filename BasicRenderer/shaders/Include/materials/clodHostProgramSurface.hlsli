#ifndef BR_CLOD_HOST_PROGRAM_SURFACE_HLSLI
#define BR_CLOD_HOST_PROGRAM_SURFACE_HLSLI

// BasicRenderer's resolve for a blended program's forward bucket (docs/material/Materials_Cutover.md stage 6, C6). The bucket's
// AVBOIT pipelines are compiled with one program (MATERIAL_PROGRAM_FILE and MATERIAL_PROGRAM: BrMaterialProgramForwardDefines).
// The surface is that program's fitted tree at the fragment, in registers: the kernel the program's bin runs
// (materialKernel.hlsli, its quality tier's preset) on the triangle CLod fetched for the fragment (CLOD_AVBOIT_SURFACE_FETCH), through the
// program host's sample (materials_program_host.hlsli) and the row's binding (its row record's binding). The tree carries
// the coverage C and the occupied transmittance U; the shade host (clodHostShade.hlsli) gives AVBOIT its throughput
// (MaterialsTreeThroughput) and lights the tree as a FormSurface. The occupancy and capture rasters need only the throughput:
// ClodHostEvaluateThroughput runs the program's throughput-only kernel (MaterialsEvaluateThroughputKernel), C and U without
// footprint feedback, and without the form or the fit in a program that has no specular transmission.
//
// The two-sided flip is the program host's (MaterialsHostTwoSidedFlip): a two-sided program seen from behind shades the side
// facing the viewer. CLod fetched a back face with corners 1 and 2 swapped, which turns the derivatives' winding too, so the
// face the camera sees is the swap's and the winding's disagreement.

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
    float3x3 objectAxesWS; // the object's axes in world space (the model matrix' rows): a material's lengths scale by theirs
};

typedef ClodProgramSurface ClodHostSurface;

// The fragment's kernel input: the fetch finished, the row's instance, the two-sided flip. false: the row draws nothing here.
bool ClodHostProgramKernelInput(inout ClodGeometrySample geo, ClodCamera cam, out MaterialsHostKernelInput input)
{
    input = (MaterialsHostKernelInput)0;
    float3 p0, p1, p2;
    ClodFetchSurfaceCorners(geo, p0, p1, p2);
    ClodFetchSurface(geo, cam, p0, p1, p2, true, false);
    const uint instance = MaterialsHostProgramInstance(ClodHostMaterialDataIndex(geo.materialSlot));
    // A row held in this bucket is not live on the program yet (clodHostMaterial.hlsli): it draws nothing.
    if (instance == 0u || ClodHostForwardHeld(geo.materialSlot))
    {
        return false;
    }
    input.geo = geo;
    input.instanceRow = instance - 1u;
    MaterialsHostTwoSidedFlip(input.geo, MATERIAL_PROGRAM::kTwoSided, geo.isBackface != geo.derivativesBackFacing);
    return true;
}

// The throughput alone (AVBOIT's occupancy and capture): the program's throughput-only kernel, whose C
// and U are the fitted tree's, U with what its thin specular transmissions pass, so Q is what ClodHostSurfaceThrough gives for
// ClodHostEvaluateSurface's surface. C and U are kept, and Q made from them where the caller asks: Q made here crossed the caller's early return as a vector, which left
// DXC unable to see that a gray Q stays gray (AVBOITCapture kept its colored extinction path, +0.003 ms in the capture pass).
struct ClodProgramThroughput
{
    float coverage;  // C
    float3 occupied; // U = C T, and the thin specular transmission
};

typedef ClodProgramThroughput ClodHostThroughput;

bool ClodHostEvaluateThroughput(inout ClodGeometrySample geo, ClodCamera cam, out ClodHostThroughput throughput)
{
    throughput = (ClodHostThroughput)0;
    MaterialsHostKernelInput input;
    if (!ClodHostProgramKernelInput(geo, cam, input))
    {
        return false;
    }
    StructuredBuffer<MaterialsInstanceRow> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Rows)];
    const float3 v = normalize(cam.positionWorldSpace.xyz - geo.positionWS);
    const float4 occupiedCoverage = MaterialsEvaluateThroughputKernel(input, rows[input.instanceRow], v);
    throughput.coverage = occupiedCoverage.w;
    throughput.occupied = occupiedCoverage.xyz;
    return true;
}

float3 ClodHostThroughputThrough(ClodHostThroughput throughput)
{
    return MaterialsThroughput(throughput.coverage, throughput.occupied);
}

bool ClodHostEvaluateSurface(inout ClodGeometrySample geo, ClodCamera cam, out ClodHostSurface surface)
{
    surface = (ClodHostSurface)0;
    MaterialsHostKernelInput input;
    if (!ClodHostProgramKernelInput(geo, cam, input))
    {
        return false;
    }
    StructuredBuffer<MaterialsInstanceRow> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Rows)];
    const float3 v = normalize(cam.positionWorldSpace.xyz - geo.positionWS);
    const MaterialsForm form = MaterialsEvaluateFittedKernel(input, rows[input.instanceRow], v, MATERIAL_PROGRAM::kFitSurfacePreset);
    surface.tree = MaterialsTreeFromForm(form);
    surface.linearDepth = geo.linearDepth;
    surface.positionWS = geo.positionWS;
    surface.positionVS = geo.positionVS;
    surface.normalWS = dot(input.geo.normalWS, v) < 0.0f ? -input.geo.normalWS : input.geo.normalWS;
    surface.viewWS = v;
    surface.objectAxesWS = (float3x3)geo.obj.model;
    return true;
}

#define ClodHostSurfaceLinearDepth(s) ((s).linearDepth)

#endif // BR_CLOD_HOST_PROGRAM_SURFACE_HLSLI
