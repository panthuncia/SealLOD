// Material evaluation (Materials_Module_Plan.md stage 8): one indirect dispatch per material bin, one thread per listed pixel
// (include/materialClassification.hlsli). Every bin is a compiled program's (MATERIALS_EVALUATE_PROGRAM=1,
// docs/material/Materials_Program_Bins.md): this shader compiled with the host's defines for the bin
// (materials::evaluation::ProgramPipelineDesc, ProgramBinDefines) evaluates the program's fitted kernel
// (include/materialProgramEvaluation.hlsli), its records at the bin's place in the pool. The host-written evaluation (terrain's
// until OP7.2) is gone: terrain is a program too.
//
// Root constants, from the command (MaterialEvaluationIndirectArgs):
//   IndirectCommandSignatureRootConstant1 = the bin's first pixel in the list
//   IndirectCommandSignatureRootConstant2 = its pixels
//   IndirectCommandSignatureRootConstant3 = threads in X
// The host's (UintRootConstant*) are its own: its pixel resolve reads them.
//   IndirectCommandSignatureRootConstant0 = the bin

#if !defined(MATERIALS_EVALUATE_PROGRAM) || !MATERIALS_EVALUATE_PROGRAM
#error "materialEvaluate.hlsl evaluates compiled programs only: compile it with ProgramBinDefines (MATERIALS_EVALUATE_PROGRAM=1)"
#endif
#include "MaterialsShaders/include/materialProgramEvaluation.hlsli"
#include "MaterialsShaders/include/materialClassification.hlsli"

[shader("compute")]
[numthreads(MATERIAL_EXECUTION_GROUP_SIZE, 1, 1)]
void EvaluateMaterialGroupCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint index = dispatchThreadId.y * IndirectCommandSignatureRootConstant3 + dispatchThreadId.x;
    if (index >= IndirectCommandSignatureRootConstant2)
    {
        return;
    }
    StructuredBuffer<PixelRef> pixelList = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::PixelList)];
    const PixelRef ref = pixelList[IndirectCommandSignatureRootConstant1 + index];
    MaterialEvaluateProgramPixel(MaterialPixelRefPixel(ref), MaterialPixelRefVisibility(ref), IndirectCommandSignatureRootConstant0, index,
        IndirectCommandSignatureRootConstant2);
}
