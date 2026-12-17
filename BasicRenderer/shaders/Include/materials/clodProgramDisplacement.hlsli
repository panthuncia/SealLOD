#ifndef BR_CLOD_PROGRAM_DISPLACEMENT_HLSLI
#define BR_CLOD_PROGRAM_DISPLACEMENT_HLSLI

// Reyes displacement through a material program (docs/material/Materials_Cutover.md stage 4c2). A material row whose program has
// a displacement output displaces by the program's EvaluateDisplacement once the program table marks it live: the row record's
// displacement (materialRowRecord.hlsli) holds, per material row, the case, the instance row, the UV set the slice reads, the
// slice's bound (ClodProgramDisplacement); case 0: the row does not displace. The table marks a row only while
// its program is in the displacement dispatch CLod's displacing passes run with (MATERIALS_DISPLACEMENT_DISPATCH, a host
// displacement variant) and its Reyes fetch variant is live, so the dicing and the program fetch
// (MaterialsHost/materials_program_pixel.hlsli) read the same entry and displace alike. Whether a row displaces, by how much at
// most and through which UV set come from that entry, that is from the program's metadata and its binding, not from the
// material row (Materials_Overhaul_Plan.md OP6.4). Every displaced row displaces this way, terrain's too (OP7.3).
//
// The arithmetic: each micro-triangle corner moves along its interpolated normal by the program's value times the distance fade
// (CLodReyesDisplacementFade). The value is the offset in object units: a program whose displacement a renderer setting scales
// reads the scale itself (the host inputs br.displacement_scale and terrain.displacement_scale, W37). A vector displacement
// moves the corner by its normal component alone (MaterialsDisplacementAlongNormal). The program evaluates at the corner as a point (materials_program_host.hlsli, Points): the
// slice's UV set at the corner, zero gradients, so the base mip. A role with no texture displaces by 0 (the point host flags
// it). The three corners are evaluated as one point patch (ClodProgramBeginPatch), for host nodes that sample them together.
//
// The dicing passes include this through clodHostDisplacement.hlsli: with MATERIALS_DISPLACEMENT_DISPATCH, the host has only
// points (MATERIALS_HOST_POINT_ONLY), and the dispatch file defines
//   bool MaterialsDisplacementDispatch(uint caseId, MaterialsHostSample s, MaterialsInstanceRow row, out float4 displacement)
// over the programs of the variant. The program fetch includes it after its own program, which it evaluates directly.

// A corner displaced by a program value (before the fade), in the fixed path's order of operations.
float3 ClodProgramDisplaceCorner(float3 positionOS, float3 normalOS, float value, float fade)
{
    return positionOS + normalOS * value * fade;
}

#if defined(MATERIALS_DISPLACEMENT_DISPATCH)

// The dispatch's program files need the slab table loaders; displacement reads no closure tables.
#ifndef SLAB_TABLE_GGX
#define SLAB_TABLE_GGX(i) (0.0f).xx
#define SLAB_TABLE_FON(i) (0.0f)
#define SLAB_TABLE_AVERAGE(i) (0.0f).xx
#define SLAB_TABLE_FUZZ(i) (0.0f).xxxx
#endif

#define MATERIALS_HOST_POINT_ONLY 1
// The dicing passes run the dispatch's programs through BasicRenderer's program host (OD25). A program fetch that includes this
// after its own program has named it already.
#ifndef MATERIALS_PROGRAM_HOST_FILE
#define MATERIALS_PROGRAM_HOST_FILE "MaterialsHost/materials_program_host.hlsli"
#endif
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIALS_DISPLACEMENT_DISPATCH
#endif // MATERIALS_DISPLACEMENT_DISPATCH

#include "include/materials/clodProgramDisplacementEntry.hlsli"
#include "CLodShaders/include/clodReyesPatchCamera.hlsli"

// The program table's buffers are read only where a program is (the dicing with a dispatch, the program fetch).
#if defined(MATERIALS_MATERIAL_PROGRAM_HLSLI)

MaterialsInstanceRow ClodProgramDisplacementRow(uint instanceRow)
{
    StructuredBuffer<MaterialsInstanceRow> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Rows)];
    return rows[instanceRow];
}

// The point patch of a micro-triangle's corners (materials_program_host.hlsli, A point's patch), from their world positions.
// With footprint, each corner's stable footprint from the camera the patch is diced for; without (the view-independent form),
// none. The caller names each corner before it evaluates it (ClodProgramPatchCorner) and ends the patch after.
void ClodProgramBeginPatch(bool footprint, ClodCullingCamera camera, float3 position0WS, float3 position1WS, float3 position2WS)
{
    g_materialsHostPointPatchPosition[0] = position0WS;
    g_materialsHostPointPatchPosition[1] = position1WS;
    g_materialsHostPointPatchPosition[2] = position2WS;
    g_materialsHostPointPatchFootprint = footprint;
    if (footprint)
    {
        float3 dx;
        float3 dy;
        ReyesEstimateStableDerivatives(camera, position0WS, dx, dy);
        g_materialsHostPointPatchDx[0] = dx;
        g_materialsHostPointPatchDy[0] = dy;
        ReyesEstimateStableDerivatives(camera, position1WS, dx, dy);
        g_materialsHostPointPatchDx[1] = dx;
        g_materialsHostPointPatchDy[1] = dy;
        ReyesEstimateStableDerivatives(camera, position2WS, dx, dy);
        g_materialsHostPointPatchDx[2] = dx;
        g_materialsHostPointPatchDy[2] = dy;
    }
    g_materialsHostPointPatchCorner = 0u;
}

void ClodProgramPatchCorner(uint corner)
{
    g_materialsHostPointPatchCorner = corner;
}

void ClodProgramEndPatch()
{
    g_materialsHostPointPatchCorner = MATERIALS_HOST_NO_POINT_PATCH;
}
#endif

#if defined(MATERIALS_DISPLACEMENT_DISPATCH)

// The program value at a point of the case's program (false: the dispatch has no such case; a missing height texture reads 0).
float ClodProgramDisplacementValue(uint caseId, MaterialsHostSample s, MaterialsInstanceRow row)
{
    g_materialsHostPointMissingTexture = false;
    float4 displacement;
    if (!MaterialsDisplacementDispatch(caseId, s, row, displacement) || g_materialsHostPointMissingTexture)
    {
        return 0.0f;
    }
    return displacement.x;
}

#endif // MATERIALS_DISPLACEMENT_DISPATCH

#endif // BR_CLOD_PROGRAM_DISPLACEMENT_HLSLI
