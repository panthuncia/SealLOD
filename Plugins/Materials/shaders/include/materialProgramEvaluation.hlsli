#ifndef MATERIALS_MATERIAL_PROGRAM_EVALUATION_HLSLI
#define MATERIALS_MATERIAL_PROGRAM_EVALUATION_HLSLI

// A compiled program's bin (docs/material/Materials_Program_Bins.md): materialEvaluate.hlsl compiled with
// MATERIALS_EVALUATE_PROGRAM=1, MATERIAL_PROGRAM_FILE (the generated file, "MaterialsPrograms/p_<key>.hlsli") and
// MATERIAL_PROGRAM (its namespace). Each listed pixel runs the program's fitted kernel (materialKernel.hlsli) at the high
// preset, and the surface is stored in layout 7 with its record at the bin's address:
//
//   O = base + (i & ~31) R + (i & 31),   base = RecordCursor[1] + RecordBases[bin]
//
// where i is the pixel's index in the bin and R the bin's record words (BinRecordWords, the program's high-preset bound). The
// bins' records were placed by the classification scan (materialClassify.hlsl BlockScanCS, BlockOffsetsCS); a bin whose
// records do not fit in the pool stores its pixels as their simple projection, as the transitional writer does.
//
// The host implements, beside the program interface (MaterialsHost/materials_program_host.hlsli, materialProgram.hlsli):
//   MaterialsHost/materials_program_pixel.hlsli
//     bool MaterialsHostResolveProgramPixel(uint2 pixel, uint64_t visibility, out MaterialsHostKernelInput input,
//         out MaterialsInstanceRow row, out MaterialsProgramPixel info)
//                                           the pixel's kernel input, its instance row and what the surface write stores
//                                           beside the closures; false: nothing to write

#ifndef MATERIAL_PROGRAM_FILE
#error "materialProgramEvaluation.hlsli: define MATERIAL_PROGRAM_FILE as the generated program's include path"
#endif
#ifndef MATERIALS_KERNEL_FIT
#define MATERIALS_KERNEL_FIT 1
#endif

#include "MaterialsShaders/include/surfaceTargets.hlsli"
#include "MaterialsShaders/include/slabTableLoads.hlsli"
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIAL_PROGRAM_FILE

void MaterialProgramPoolStore(uint address, uint value)
{
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::RecordPool)];
    pool[address] = value;
}
#define MATERIALS_RECORD_POOL_STORE(address, value) MaterialProgramPoolStore(address, value)

#include "MaterialsShaders/include/materialKernel.hlsli"
#include "MaterialsShaders/include/surfaceRecord.hlsli"
#include "MaterialsShaders/include/materialSurfaceGuides.hlsli"

// What the surface write stores beside the closures, from the host: the motion vector, and the host's identity of the pixel,
// which the kernel hands to the host's hook after the surface write (OD22; surfaceTargets.hlsli).
struct MaterialsProgramPixel
{
    float2 motionVector;
#if defined(MATERIALS_HOST_SURFACE_IDENTITY)
    MaterialsHostSurfaceIdentity identity;
#endif
};

#include "MaterialsHost/materials_program_pixel.hlsli"

// The tree's simple projection: its guide closure alone, as a Slab at full weight (what the guide targets hold anyway). For a
// pixel whose record does not fit. The closure is chosen with selects over constant indices, so the tree stays in registers.
MaterialsTree MaterialProgramSimpleProjection(MaterialsTree t)
{
    const int guide = max(MaterialsTreeGuideClosure(t), 0);
    MaterialsClosure c = t.closures[0];
    [unroll]
    for (uint i = 1; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        if ((int)i == guide)
        {
            c = t.closures[i];
        }
    }
    c.kind = 0u;
    c.flags &= ~(MATERIALS_CLOSURE_GLINT | MATERIALS_CLOSURE_MEDIUM);
    c.f90 = MaterialsF90FromF0(c.f0);
    MaterialsTree p = MaterialsTreeEmpty();
    p.count = t.count > 0u ? 1u : 0u;
    p.closures[0] = c;
    p.weight[0] = 1.0f;
    p.coverage = t.coverage;
    p.occlusion = t.occlusion;
    p.emission = t.emission;
    return p;
}

// One listed pixel: `indexInBin` of the bin's `binPixels`.
void MaterialEvaluateProgramPixel(uint2 pixel, uint64_t visibility, uint bin, uint indexInBin, uint binPixels)
{
    MaterialsHostKernelInput input;
    MaterialsInstanceRow row;
    MaterialsProgramPixel info;
    if (!MaterialsHostResolveProgramPixel(pixel, visibility, input, row, info))
    {
        return;
    }
    const MaterialsForm form = MaterialsEvaluateFittedKernel(input, row, MaterialsHostSurfaceView(pixel), 0u);
    MaterialsTree tree = MaterialsTreeFromForm(form);

    // The bin's records: placed by the scan, R words each.
    StructuredBuffer<uint> recordWordsTable = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::BinRecordWords)];
    StructuredBuffer<uint> recordBases = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::RecordBases)];
    RWStructuredBuffer<uint> cursor = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::RecordCursor)];
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Surface::RecordPool)];
    const uint recordWords = recordWordsTable[bin];
    const uint base = cursor[1] + recordBases[bin];
    const uint binWords = ((binPixels + MATERIALS_RECORD_BLOCK - 1u) / MATERIALS_RECORD_BLOCK) * MATERIALS_RECORD_BLOCK * recordWords;
    uint poolWords;
    uint poolStride;
    pool.GetDimensions(poolWords, poolStride);
    const bool fits = recordWords > 0u && base + binWords <= poolWords;
    if (!fits)
    {
        tree = MaterialProgramSimpleProjection(tree);
    }
    const uint offset = MaterialsRecordOffset(base, indexInBin, recordWords);
    const MaterialsEncodedSurface encoded = MaterialsEncodeTree(tree, offset);
    MaterialWriteSurfaceTargets(pixel, encoded.baseColorOpacity, encoded.normalRoughness, encoded.specularAo, encoded.emissive,
        info.motionVector, encoded.header, encoded.recordWords > 0u, offset);
#if defined(MATERIALS_HOST_SURFACE_IDENTITY)
    MaterialsHostWriteSurfaceIdentity(pixel, info.identity);
#endif
}

#endif // MATERIALS_MATERIAL_PROGRAM_EVALUATION_HLSLI
