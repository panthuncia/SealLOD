#ifndef BR_CLOD_PROGRAM_DISPLACEMENT_ENTRY_HLSLI
#define BR_CLOD_PROGRAM_DISPLACEMENT_ENTRY_HLSLI

// A material row's program displacement as the program table publishes it (the row record's displacement entry;
// clodProgramDisplacement.hlsli, Materials_Overhaul_Plan.md OP6.4): whether the row displaces through its program, its instance,
// the UV set the program's displacement slice reads and the bound of what it returns. The
// raster-time displacement check (clodHostRasterMaterial.hlsli ClodHostHasMeaningfulDisplacement) and the dicing read it;
// neither reads the material row. Light: the row records and the frame constants only.

#include "include/cbuffers.hlsli"
#include "include/materials/materialRowRecord.hlsli"

// A material row's program displacement (the row record's displacement entry).
struct ClodProgramDisplacement
{
    uint caseId;      // the dispatch case; 0: the row does not displace
    uint instanceRow; // the program table's instance row
    uint uvSet;       // the UV set the displacement slice reads (GeneratedProgram::displacementUvSet; CLOD_NO_UV_SET when it reads none)
    float bound;      // the largest displacement, object units: the slice's range, a renderer scale it reads included
};

ClodProgramDisplacement ClodLoadProgramDisplacement(uint materialRow)
{
    const uint4 entry = BrLoadMaterialRowRecord(materialRow).displacement;
    ClodProgramDisplacement d;
    d.caseId = entry.x;
    d.instanceRow = entry.y;
    d.uvSet = entry.z;
    d.bound = asfloat(entry.w);
    return d;
}

// The largest object-space offset of the row's program displacement; 0 when it does not displace.
float ClodProgramDisplacementMagnitude(ClodProgramDisplacement d)
{
    return d.caseId != 0u ? d.bound : 0.0f;
}

#endif // BR_CLOD_PROGRAM_DISPLACEMENT_ENTRY_HLSLI
