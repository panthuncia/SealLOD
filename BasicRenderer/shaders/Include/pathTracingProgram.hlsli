#ifndef PATH_TRACING_PROGRAM_HLSLI
#define PATH_TRACING_PROGRAM_HLSLI

// A material program at a path tracer hit (OP5 stage 9; docs/material/Materials_Cutover.md): pathTrace.lib.hlsl compiled with
// PATH_TRACE_PROGRAM and one program's defines (MATERIAL_PROGRAM_FILE, MATERIAL_PROGRAM). The hit is fetched with ray-cone
// derivatives (clodFetchPathHit.hlsli), then the program's fitted kernel runs at preset 0, as the
// program's bin and its ray hit variant run it (materials_program_pixel.hlsli). The form stays in registers.
//
// The instance: the row's binding (its row record's binding), or with PATH_TRACE_PROGRAM_PROXY the row's proxy instance
// (its row record's proxyRow), which ray generation selects the proxy's hit group for while the row's own program has no
// hit group in the state object.
//
// A two-sided program's back face shades the side facing the ray (MaterialsHostTwoSidedFlip), as in the ray hit variant.

#ifndef MATERIAL_PROGRAM_FILE
#error "pathTracingProgram.hlsli: define MATERIAL_PROGRAM_FILE as the generated program's include path"
#endif

#include "MaterialsShaders/include/slabTableLoads.hlsli"
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIAL_PROGRAM_FILE
#include "MaterialsShaders/include/materialKernel.hlsli"

struct PathTraceProgramHit
{
    MaterialsTree tree;        // the fitted tree, normals as the program made them
    float3 geometricNormalWS;  // on the interpolated normal's side
    float2 motionVector;       // primary hits only
    uint materialSlot;         // the hit's material slot and its material table row, for the pixel watch
    uint materialRow;
};

// False when the hit does not resolve, or its row has no instance for this program.
bool PathTraceEvaluateProgram(uint instanceID, uint instanceIndex, uint clasSlot, uint primitive, float2 barycentrics, bool frontFace,
    float3 worldPosition, float3 rayDirection, float coneWidth, bool isPrimary, out PathTraceProgramHit hit)
{
    hit = (PathTraceProgramHit)0;
    g_clodPathHitIsPrimary = isPrimary;
    g_materialsHostRayDirection = rayDirection; // the program's view direction (Vworld)
    MaterialsHostKernelInput input = (MaterialsHostKernelInput)0;
    if (!ClodFetchPathHitCluster(instanceID, instanceIndex, clasSlot, primitive, frontFace, CLOD_PATH_HIT_CLAS_INFO_SRV, input.geo))
    {
        return false;
    }
    const uint materialRow = ClodHostMaterialDataIndex(input.geo.materialSlot);
    hit.materialSlot = input.geo.materialSlot;
    hit.materialRow = materialRow;
#if defined(PATH_TRACE_PROGRAM_PROXY)
    // Ray generation takes the proxy's group only for a row with a proxy instance (PathTraceProgramGroup).
    const uint instance = MaterialsHostProgramProxyInstance(materialRow);
#else
    const uint instance = MaterialsHostProgramInstance(materialRow);
#endif
    if (instance == 0u)
    {
        return false;
    }
    input.instanceRow = instance - 1u;
    input.geo.pixel = DispatchRaysIndex().xy;
    input.geo.instanceTransformIndex = ClodHostLoadDrawRecord(input.geo.md.drawcallAndMeshlet.x).instanceTransformIndex; // ClodFetchStableSceneId
    input.geo.linearDepth = RayTCurrent();
    ClodFetchPathHitSurface(input.geo, barycentrics, rayDirection, coneWidth, true);
    hit.geometricNormalWS = input.geo.geometricNormalWS;
    if (isPrimary)
    {
        hit.motionVector = ClodFetchPathHitMotionVector(input.geo);
    }
    input.geo.positionWS = worldPosition; // the ray's
    // A ray meets a single-sided material's back face only from inside its object (outside, back faces are culled; D144): its normal
    // turns to the ray as a two-sided material's does, or the view-facing turn leaves it at grazing.
    MaterialsHostTwoSidedFlip(input.geo, 1u, input.geo.isBackface);
    StructuredBuffer<MaterialsInstanceRow> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Rows)];
    // The best preset, whatever the material's quality tier: the path tracer is the reference the tiers are compared with.
    const MaterialsForm form = MaterialsEvaluateFittedKernel(input, rows[input.instanceRow], -rayDirection, 0u);
    hit.tree = MaterialsTreeFromForm(form);
    // A ray passes a blended hit with the probability of its uncovered share (PathTraceHitIsTransparent), so a hit shades the covered one.
    MaterialsTreeTakeCoveredShare(hit.tree);
    return true;
}

#endif // PATH_TRACING_PROGRAM_HLSLI
