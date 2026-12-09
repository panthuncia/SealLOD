// Material evaluation (Materials_Module_Plan.md stage 8): one indirect dispatch per material bin, one thread per listed pixel
// (include/materialClassification.hlsli). Each bin's program is this shader compiled with the host's defines for the bin
// (materials::evaluation::ProgramPipelineDesc); the pixel's material is evaluated and the surface written by
// MaterialEvaluatePixel (include/materialEvaluation.hlsli).
//
// Root constants, from the command (MaterialEvaluationIndirectArgs):
//   IndirectCommandSignatureRootConstant1 = the bin's first pixel in the list
//   IndirectCommandSignatureRootConstant2 = its pixels
//   IndirectCommandSignatureRootConstant3 = threads in X
// The host's (UintRootConstant*) are its own: its pixel resolve reads them.

// A compiled program's bin (MATERIALS_EVALUATE_PROGRAM=1, docs/material/Materials_Program_Bins.md) evaluates the program's
// fitted kernel instead (include/materialProgramEvaluation.hlsli), its records at the bin's place in the pool:
//   IndirectCommandSignatureRootConstant0 = the bin

#if defined(MATERIALS_EVALUATE_PROGRAM) && MATERIALS_EVALUATE_PROGRAM
#include "MaterialsShaders/include/materialProgramEvaluation.hlsli"
#else
#include "MaterialsShaders/include/materialEvaluation.hlsli"
#endif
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
    StructuredBuffer<PixelRef> pixelList = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::PixelList)];
    const PixelRef ref = pixelList[IndirectCommandSignatureRootConstant1 + index];
#if defined(MATERIALS_EVALUATE_PROGRAM) && MATERIALS_EVALUATE_PROGRAM
    MaterialEvaluateProgramPixel(MaterialPixelRefPixel(ref), MaterialPixelRefVisibility(ref), IndirectCommandSignatureRootConstant0, index,
        IndirectCommandSignatureRootConstant2);
#else
    MaterialEvaluatePixel(MaterialPixelRefPixel(ref), MaterialPixelRefVisibility(ref));
#endif
}
