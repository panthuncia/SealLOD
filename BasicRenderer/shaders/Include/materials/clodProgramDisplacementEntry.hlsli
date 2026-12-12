#ifndef BR_CLOD_PROGRAM_DISPLACEMENT_ENTRY_HLSLI
#define BR_CLOD_PROGRAM_DISPLACEMENT_ENTRY_HLSLI

// A material row's program displacement as the program table publishes it (the row record's displacement entry;
// clodProgramDisplacement.hlsli, Materials_Overhaul_Plan.md OP6.4): whether the row displaces through its program, its instance,
// the UV set the program's displacement slice reads and the binding's bound. The raster-time displacement check
// (clodHostRasterMaterial.hlsli ClodHostHasMeaningfulDisplacement) and the dicing read it; neither reads the material row for a
// program's displacement. Light: the row records and the frame constants only.

#include "include/cbuffers.hlsli"
#include "include/materials/materialRowRecord.hlsli"

// A material row's program displacement (the row record's displacement entry).
struct ClodProgramDisplacement
{
    uint caseId;      // the dispatch case; 0: the row does not displace through a program (the fixed row)
    uint instanceRow; // the program table's instance row
    uint uvSet;       // the UV set the displacement slice reads (GeneratedProgram::displacementUvSet)
    float bound;      // the largest displacement, object units, before the renderer's scale (MaterialProgramBinding)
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

// The renderer's scale for a program's displacement: the object one (reyesPatchCommon.hlsli
// ReyesGeometricDisplacementGlobalScale for a row that is not terrain; a program row never is).
float ClodProgramDisplacementScale()
{
    ConstantBuffer<PerFrameBuffer> frame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return max(frame.objectReyesDisplacementScale, 0.0f);
}

// The largest object-space offset of the row's program displacement, the renderer's scale applied; 0 when it does not displace.
float ClodProgramDisplacementMagnitude(ClodProgramDisplacement d)
{
    return d.caseId != 0u ? d.bound * ClodProgramDisplacementScale() : 0.0f;
}

#endif // BR_CLOD_PROGRAM_DISPLACEMENT_ENTRY_HLSLI
