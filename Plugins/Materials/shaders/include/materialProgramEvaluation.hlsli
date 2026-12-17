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
//   and, when it defines MATERIALS_PROGRAM_DEFAULTS_VIEW (a debug variant),
//     void MaterialsHostWriteProgramDefaults(uint2 pixel, bool defaulted)
//                                           the pixel's provider defaults view (materialDebug.hlsli
//                                           MATERIALS_DEBUG_VIEW_PROVIDER_DEFAULTS): whether any read took its default

#ifndef MATERIAL_PROGRAM_FILE
#error "materialProgramEvaluation.hlsli: define MATERIAL_PROGRAM_FILE as the generated program's include path"
#endif
#ifndef MATERIALS_KERNEL_FIT
#define MATERIALS_KERNEL_FIT 1
#endif

#include "MaterialsShaders/include/surfaceTargets.hlsli"
#include "MaterialsShaders/include/slabTableLoads.hlsli"
#include "MaterialsShaders/include/materialProgram.hlsli"
#if defined(MATERIALS_PROGRAM_DEFAULTS_VIEW)
// The program notes each read that took its declaration's default (SlabCore MaterialHlsl.cpp: MATERIALS_PROGRAM_NOTE_DEFAULT,
// empty unless defined before the program).
static bool g_materialsProgramDefaulted = false;
#define MATERIALS_PROGRAM_NOTE_DEFAULT() g_materialsProgramDefaulted = true
#endif
#include MATERIAL_PROGRAM_FILE

void MaterialProgramPoolStore(uint address, uint value)
{
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::RecordPool)];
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
#if defined(MATERIALS_PROGRAM_DEFAULTS_VIEW)
    g_materialsProgramDefaulted = false;
#endif
    const MaterialsForm form = MaterialsEvaluateFittedKernel(input, row, MaterialsHostSurfaceView(pixel), 0u);
    MaterialsTree tree = MaterialsTreeFromForm(form);

    // The bin's records: placed by the scan, R words each.
    StructuredBuffer<uint> recordWordsTable = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::BinRecordWords)];
    StructuredBuffer<uint> recordBases = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::RecordBases)];
    RWStructuredBuffer<uint> cursor = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::RecordCursor)];
    RWStructuredBuffer<uint> pool = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::RecordPool)];
    const uint recordWords = recordWordsTable[bin];
    const uint base = cursor[1] + recordBases[bin];
    const uint binWords = ((binPixels + MATERIALS_RECORD_BLOCK - 1u) / MATERIALS_RECORD_BLOCK) * MATERIALS_RECORD_BLOCK * recordWords;
    uint poolWords;
    uint poolStride;
    pool.GetDimensions(poolWords, poolStride);
    const bool fits = recordWords > 0u && base + binWords <= poolWords;
    if (!fits)
    {
        tree = MaterialsTreeSimpleProjection(tree);
    }
    const uint offset = MaterialsRecordOffset(base, indexInBin, recordWords);
    const MaterialsEncodedSurface encoded = MaterialsEncodeTree(tree, offset);
    MaterialWriteSurfaceTargets(pixel, encoded.baseColorOpacity, encoded.normalRoughness, encoded.specularAo, encoded.emissive,
        info.motionVector, encoded.header, encoded.recordWords > 0u, offset);
#if defined(MATERIALS_HOST_SURFACE_IDENTITY)
    MaterialsHostWriteSurfaceIdentity(pixel, info.identity);
#endif
#if defined(MATERIALS_PROGRAM_DEFAULTS_VIEW)
    MaterialsHostWriteProgramDefaults(pixel, g_materialsProgramDefaulted);
#endif
}

#endif // MATERIALS_MATERIAL_PROGRAM_EVALUATION_HLSLI
