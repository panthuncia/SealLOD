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

#include "MaterialsShaders/include/materialEvaluation.hlsli"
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
    MaterialEvaluatePixel(MaterialPixelRefPixel(ref), MaterialPixelRefVisibility(ref));
}
