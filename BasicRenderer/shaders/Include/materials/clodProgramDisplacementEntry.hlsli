#ifndef BR_CLOD_PROGRAM_DISPLACEMENT_ENTRY_HLSLI
#define BR_CLOD_PROGRAM_DISPLACEMENT_ENTRY_HLSLI

// A material row's program displacement as the program table publishes it (the row record's displacement entry;
// clodProgramDisplacement.hlsli, Materials_Overhaul_Plan.md OP6.4): whether the row displaces through its program, its instance,
// the UV set the program's displacement slice reads, the binding's bound and which of the renderer's scales applies. The
// raster-time displacement check (clodHostRasterMaterial.hlsli ClodHostHasMeaningfulDisplacement) and the dicing read it;
// neither reads the material row. Light: the row records and the frame constants only.

#include "include/cbuffers.hlsli"
#include "include/materials/materialRowRecord.hlsli"

// The entry's UV set word, bit 31: the binding's scale is the terrain one (BrMaterialPrograms.h kMaterialDisplacementTerrainScale).
#define CLOD_PROGRAM_DISPLACEMENT_TERRAIN_SCALE 0x80000000u

// A material row's program displacement (the row record's displacement entry).
struct ClodProgramDisplacement
{
    uint caseId;      // the dispatch case; 0: the row does not displace
    uint instanceRow; // the program table's instance row
    uint uvSet;       // the UV set the displacement slice reads (GeneratedProgram::displacementUvSet; 0 when it reads none)
    float bound;      // the largest displacement, object units, before the renderer's scale (MaterialProgramBinding)
    float scale;      // the renderer's scale for the row (MaterialProgramBinding::displacementScale)
};

// The renderer's scale for a program's displacement: the frame's object scale, or its terrain scale for a binding that names it.
float ClodProgramDisplacementScale(bool terrainScale)
{
    ConstantBuffer<PerFrameBuffer> frame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return max(terrainScale ? frame.terrainReyesDisplacementScale : frame.objectReyesDisplacementScale, 0.0f);
}

ClodProgramDisplacement ClodLoadProgramDisplacement(uint materialRow)
{
    const uint4 entry = BrLoadMaterialRowRecord(materialRow).displacement;
    ClodProgramDisplacement d;
    d.caseId = entry.x;
    d.instanceRow = entry.y;
    d.uvSet = entry.z & ~CLOD_PROGRAM_DISPLACEMENT_TERRAIN_SCALE;
    d.bound = asfloat(entry.w);
    d.scale = ClodProgramDisplacementScale((entry.z & CLOD_PROGRAM_DISPLACEMENT_TERRAIN_SCALE) != 0u);
    return d;
}

// The largest object-space offset of the row's program displacement, the renderer's scale applied; 0 when it does not displace.
float ClodProgramDisplacementMagnitude(ClodProgramDisplacement d)
{
    return d.caseId != 0u ? d.bound * d.scale : 0.0f;
}

#endif // BR_CLOD_PROGRAM_DISPLACEMENT_ENTRY_HLSLI
