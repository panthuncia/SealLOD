#ifndef MATERIALS_MATERIAL_CLASSIFICATION_HLSLI
#define MATERIALS_MATERIAL_CLASSIFICATION_HLSLI

// Material classification (Materials_Module_Plan.md stage 8): the visibility buffer's pixels sorted by material bin into one
// list, and one indirect evaluation per bin. The bins are the host's (its material variants in use); the module counts, scans
// and lists them (materialClassify.hlsl) and evaluates each bin's pixels with that bin's program (materialEvaluate.hlsl).
//
// The buffers, named by the module (materials::evaluation::res, include/Materials/Materials.h). The shaders read each by its
// classification-neutral slot, Materials::Slot::Evaluation::<leaf> (evaluation::SlotName), which every pass maps to its own
// classification's export of the buffer:
//   Materials::Evaluation::PixelCounts      uint per bin: the bin's pixels
//   Materials::Evaluation::WriteCursors     uint per bin: the list's fill cursor
//   Materials::Evaluation::Offsets          uint per bin: the bin's first pixel in the list (exclusive scan of the counts)
//   Materials::Evaluation::BlockSums        uint per scan block of the counts, and ScannedBlockSums, their exclusive scan
//   Materials::Evaluation::TotalPixelCount  uint: the listed pixels
//   Materials::Evaluation::PixelList        MaterialPixelRef per listed pixel, grouped by bin
//   Materials::Evaluation::Commands         MaterialEvaluationIndirectArgs per bin
//   Materials::Evaluation::BinRecordWords   uint per bin: a compiled program's record words (0 for the other bins; the host's)
//   Materials::Evaluation::RecordBases      uint per bin: the bin's first record word past the frame's start (exclusive scan of
//                                           the bins' blocks of 32 records; the start is the record cursor's word 1)
// (Materials_Program_Bins.md.)

// The work group of a material evaluation dispatch: one pixel a thread.
#ifndef MATERIAL_EXECUTION_GROUP_SIZE
#define MATERIAL_EXECUTION_GROUP_SIZE 64u
#endif

// A listed pixel: its position (x low 16 bits, y high) and its visibility key, so evaluation reads no visibility texture.
struct PixelRef
{
    uint pixelXY;
    uint2 visibilityKey;
};

uint2 MaterialPixelRefPixel(PixelRef ref)
{
    return uint2(ref.pixelXY & 0xFFFFu, ref.pixelXY >> 16);
}

uint64_t MaterialPixelRefVisibility(PixelRef ref)
{
    return (uint64_t(ref.visibilityKey.y) << 32) | ref.visibilityKey.x;
}

PixelRef MaterialMakePixelRef(uint2 pixel, uint64_t visibility)
{
    PixelRef ref;
    ref.pixelXY = (pixel.x & 0xFFFFu) | ((pixel.y & 0xFFFFu) << 16);
    ref.visibilityKey = uint2(uint(visibility & 0xFFFFFFFFu), uint(visibility >> 32));
    return ref;
}

// One evaluation command: 4 root constants the command signature writes, then the dispatch (28 bytes,
// materials::evaluation::kCommandStride).
struct MaterialEvaluationIndirectArgs
{
    uint materialId;         // IndirectCommandSignatureRootConstant0: the bin
    uint baseOffset;         // IndirectCommandSignatureRootConstant1: its first pixel in the list
    uint count;              // IndirectCommandSignatureRootConstant2: its pixels
    uint dispatchXDimension; // IndirectCommandSignatureRootConstant3: threads in X (the dispatch's X groups times the group size)
    uint dispatchX;
    uint dispatchY;
    uint dispatchZ;
};

// The dispatch of `count` pixels in groups of MATERIAL_EXECUTION_GROUP_SIZE, near-square in groups and within D3D12's 65535
// per dimension, linear in its thread index (y * dispatchXDimension + x). Zero pixels: a zero dispatch.
MaterialEvaluationIndirectArgs MaterialMakeEvaluationArgs(uint bin, uint baseOffset, uint count)
{
    MaterialEvaluationIndirectArgs args = (MaterialEvaluationIndirectArgs)0;
    if (count == 0u)
    {
        return args;
    }
    const uint groupsNeeded = (count + MATERIAL_EXECUTION_GROUP_SIZE - 1u) / MATERIAL_EXECUTION_GROUP_SIZE;
    const uint kMaxDim = 65535u;
    uint dispatchX = min((uint)ceil(sqrt((float)groupsNeeded)), kMaxDim);
    uint dispatchY = min((groupsNeeded + dispatchX - 1u) / dispatchX, kMaxDim);
    args.materialId = bin;
    args.baseOffset = baseOffset;
    args.count = count;
    args.dispatchXDimension = dispatchX * MATERIAL_EXECUTION_GROUP_SIZE;
    args.dispatchX = dispatchX;
    args.dispatchY = dispatchY;
    args.dispatchZ = 1u;
    return args;
}

#endif // MATERIALS_MATERIAL_CLASSIFICATION_HLSLI
