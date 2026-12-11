#ifndef BR_CLOD_PROGRAM_DISPLACEMENT_HLSLI
#define BR_CLOD_PROGRAM_DISPLACEMENT_HLSLI

// Reyes displacement through a material program (docs/material/Materials_Cutover.md stage 4c2). A material row whose program has
// a displacement output displaces by the program's EvaluateDisplacement (the description's min and max, the height map) once the
// program table marks it live: Materials::Programs::Displacement holds, per material row, uint2(case, instance row), case 0 the
// fixed row. The table marks a row only while its program is in the displacement dispatch CLod's displacing passes run with
// (MATERIALS_DISPLACEMENT_DISPATCH, a host displacement variant) and its Reyes fetch variant is live, so the dicing and the
// program fetch (MaterialsHost/materials_program_pixel.hlsli) read the same bit and displace alike.
//
// The arithmetic is the fixed path's (reyesPatchCommon.hlsli ReyesEvaluateDisplacedPatchTriangle, which since stage 14d displaces
// only terrain; the object height atlas path it replaced did the same): each micro-triangle corner moves along its interpolated
// normal by the program's value times the row's renderer scale (ReyesGeometricDisplacementGlobalScale) and the distance fade
// (CLodReyesDisplacementFade). The program evaluates at the corner as a point (materials_program_host.hlsli, Points): the
// height's UV set at the corner, zero gradients, so the base mip. A height role with no texture displaces by 0. A row whose
// height atlas is not resident (heightMapIndex 0) is not displaced: the atlas streams separately (HeightAtlasStreamer), and the
// row's bounds and the dicing must agree while it is absent.
//
// The dicing passes include this through clodHostDisplacement.hlsli: with MATERIALS_DISPLACEMENT_DISPATCH, the host has only
// points (MATERIALS_HOST_POINT_ONLY), and the dispatch file defines
//   bool MaterialsDisplacementDispatch(uint caseId, MaterialsHostSample s, MaterialsInstanceRow row, out float4 displacement)
// over the programs of the variant. The program fetch includes it after its own program, which it evaluates directly.

// A corner displaced by a program value (before scale and fade), in the fixed path's order of operations.
float3 ClodProgramDisplaceCorner(float3 positionOS, float3 normalOS, float value, float scale, float fade)
{
    return positionOS + normalOS * (value * scale) * fade;
}

#if defined(MATERIALS_DISPLACEMENT_DISPATCH)

// The dispatch's program files need the slab table loaders; displacement reads no closure tables.
#ifndef SLAB_TABLE_GGX
#define SLAB_TABLE_GGX(i) (0.0f).xx
#define SLAB_TABLE_FON(i) (0.0f)
#define SLAB_TABLE_AVERAGE(i) (0.0f).xxxx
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

// The program table's buffers are read only where a program is (the dicing with a dispatch, the program fetch).
#if defined(MATERIALS_MATERIAL_PROGRAM_HLSLI)
// The row's program displacement: x the dispatch case (0: the fixed row), y the instance row.
uint2 ClodProgramDisplacementBinding(uint materialRow)
{
    StructuredBuffer<uint2> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Displacement)];
    return table[materialRow];
}

MaterialsInstanceRow ClodProgramDisplacementRow(uint instanceRow)
{
    StructuredBuffer<MaterialsInstanceRow> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Rows)];
    return rows[instanceRow];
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
