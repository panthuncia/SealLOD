#ifndef MATERIALS_MATERIAL_KERNEL_HLSLI
#define MATERIALS_MATERIAL_KERNEL_HLSLI

// The material kernel's skeleton (Materials_Overhaul_Plan.md §5.1; docs/material/Materials_Codegen.md §6): one program's
// evaluation for one sample, as a consumer (a bin's pixel kernel, a hit shader) runs it:
//
//   fetch      MaterialsHostFetch(input, row, kRequirementsSurface): what the program's surface slice reads, nothing else
//   values     the generated EvaluateSurface: values, closures, weights, C and U in registers
//   compose    run-time composition with the instance's overlay sources (plan §7.1): OP7, compiled out
//   fit        the budget fit's plan (SlabFit.h ApplyFitPlan) and the pending Parameter-mode merges: OP4, compiled out
//
// The includer includes materialProgram.hlsli, its host file and the program's generated file, then defines
// MATERIAL_PROGRAM as the program's namespace (mp_<key>) before including this. MATERIALS_KERNEL_COMPOSE and
// MATERIALS_KERNEL_FIT stay 0 until their stages exist; the kernel's output is then the program's normal form as generated.

#ifndef MATERIAL_PROGRAM
#error "materialKernel.hlsli: define MATERIAL_PROGRAM as the generated program's namespace"
#endif
#ifndef MATERIALS_KERNEL_COMPOSE
#define MATERIALS_KERNEL_COMPOSE 0
#endif
#ifndef MATERIALS_KERNEL_FIT
#define MATERIALS_KERNEL_FIT 0
#endif

MATERIAL_PROGRAM::Surface MaterialsEvaluateKernel(MaterialsHostKernelInput input, MaterialsInstanceRow row)
{
    const MaterialsHostSample s = MaterialsHostFetch(input, row, MATERIAL_PROGRAM::kRequirementsSurface);
    MATERIAL_PROGRAM::Surface surface = MATERIAL_PROGRAM::EvaluateSurface(s, row);
#if MATERIALS_KERNEL_COMPOSE
#error "MATERIALS_KERNEL_COMPOSE: run-time composition is OP7"
#endif
#if MATERIALS_KERNEL_FIT
#error "MATERIALS_KERNEL_FIT: the budget fit's GPU form is OP4"
#endif
    return surface;
}

// The coverage-only kernel (depth, shadow and visibility passes): the coverage slice and its cutoff.
bool MaterialsEvaluateCoverageKernel(MaterialsHostKernelInput input, MaterialsInstanceRow row)
{
    if (MATERIAL_PROGRAM::kAlphaMode != 1u)
    {
        return true; // opaque and blended programs pass the visibility test; blending weighs coverage elsewhere
    }
    const MaterialsHostSample s = MaterialsHostFetch(input, row, MATERIAL_PROGRAM::kRequirementsCoverage);
    return MATERIAL_PROGRAM::EvaluateCoverage(s, row) >= MATERIAL_PROGRAM::EvaluateAlphaCutoff(s, row);
}

#endif // MATERIALS_MATERIAL_KERNEL_HLSLI
