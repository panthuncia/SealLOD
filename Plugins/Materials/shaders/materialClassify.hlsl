// Material classification (Materials_Module_Plan.md stage 8; include/materialClassification.hlsli): the passes
// materials::evaluation runs before evaluation, in order. Root constants (src/MaterialEvaluation.cpp):
//   ClearMaterialCountersCS                                             MATERIALS_CLASSIFY_BINS, MATERIALS_CLASSIFY_ARGUMENT = keep the record cursor
//   BlockScanCS, BuildEvaluateIndirectArgsCS                            MATERIALS_CLASSIFY_BINS
//   BlockOffsetsCS                                                      MATERIALS_CLASSIFY_BINS, MATERIALS_CLASSIFY_ARGUMENT = blocks
// (materialClassifyRootConstants.h)
//   MaterialHistogramCS, BuildPixelListCS                               the host's (materials_classify.hlsli reads its own)
//
// The host implements (MaterialsHost/materials_classify.hlsli):
//   uint2 MaterialsHostClassifyExtent()   the visibility buffer's size in pixels
//   bool MaterialsHostClassifyPixel(uint2 pixel, out uint bin, out uint64_t visibility)
//                                         the material bin of a pixel the module evaluates, and its visibility key; false for
//                                         a pixel with no surface or one the host shades itself
// and, with compose lists (MaterialEvaluation.h Options::compose; OP7.6), defines MATERIALS_HOST_CLASSIFY_COMPOSE and implements
//   bool MaterialsHostClassifyPixel(uint2 pixel, out uint bin, out uint64_t visibility, out bool compose)
//                                         the same, and whether the compose pass visits the pixel for its Field overlay sources
//                                         (its object may have opted into one: include/composeList.hlsli's field region)

#include "ORGModuleServices/Modules/orgModuleAbi.hlsli"
#include "ORGModuleServices/Modules/orgWaveIntrinsics.hlsli"
#include "MaterialsShaders/include/materialClassifyRootConstants.h"
#include "MaterialsShaders/include/materialOverlayRootConstants.h"
#include "MaterialsHost/materials_classify.hlsli"
#include "MaterialsShaders/include/materialClassification.hlsli"
#include "MaterialsShaders/include/materialPrefixScan.hlsli"
#include "MaterialsShaders/include/surfaceTargets.hlsli"
#include "MaterialsShaders/include/composeList.hlsli"

// Records come in blocks of 32 (surfaceRecord.hlsli MATERIALS_RECORD_BLOCK).
#define MATERIAL_CLASSIFY_RECORD_BLOCK 32u

[shader("compute")]
[numthreads(64, 1, 1)]
void ClearMaterialCountersCS(uint3 tid : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint> pixelCounts = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::PixelCounts)];
    RWStructuredBuffer<uint> writeCursors = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::WriteCursors)];
    if (tid.x < MATERIALS_CLASSIFY_BINS)
    {
        pixelCounts[tid.x] = 0u;
        writeCursors[tid.x] = 0u;
    }
    // The surface record pool's allocation cursor (layout 7, surfaceRecordAllocation.hlsli): allocation is per frame. Word 0 ends
    // the frame at the words its pixels asked for, fitted or not; the host reads it back and grows the pool to it
    // (Materials_Program_Bins.md "Record pool"). A second classification (MATERIALS_CLASSIFY_ARGUMENT = 1, Options::appendRecords) keeps
    // it: its records follow the primary classification's.
    if (tid.x == 0u && MATERIALS_CLASSIFY_ARGUMENT == 0u)
    {
        RWStructuredBuffer<uint> recordCursor = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::RecordCursor)];
        recordCursor[0] = 0u;
    }
    // The compose lists' commands (OP7.6): empty each frame. The compose buffers are optional slots: a classification without
    // Options::compose (the ray hits') does not declare them and never reaches these reads (D47).
    if (tid.x == 0u && (MATERIALS_COMPOSE_FLAGS & MATERIALS_COMPOSE_LISTS_ON) != 0u)
    {
        RWStructuredBuffer<uint> commands = ResourceDescriptorHeap[OptionalResourceDescriptorIndex(Materials::Slot::Evaluation::ComposeCommands)];
        RWStructuredBuffer<uint> formCommands = ResourceDescriptorHeap[OptionalResourceDescriptorIndex(Materials::Slot::Evaluation::ComposeFormCommands)];
        MaterialsComposeClearCommand(commands, 0u, MATERIALS_COMPOSE_LIST_FIELD);
        MaterialsComposeClearCommand(formCommands, 0u, MATERIALS_COMPOSE_LIST_FORM);
    }
}

// One thread a pixel; one atomic per bin per wave.
[shader("compute")]
[numthreads(8, 8, 1)]
void MaterialHistogramCS(uint3 dtid : SV_DispatchThreadID)
{
    const uint2 extent = MaterialsHostClassifyExtent();
    if (dtid.x >= extent.x || dtid.y >= extent.y)
    {
        return;
    }
    uint bin;
    uint64_t visibility;
    if (!MaterialsHostClassifyPixel(dtid.xy, bin, visibility))
    {
        return;
    }
    RWStructuredBuffer<uint> pixelCounts = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::PixelCounts)];
    const uint4 mask = WaveMatch(bin);
    if (IsWaveGroupLeader(mask))
    {
        InterlockedAdd(pixelCounts[bin], CountBits128(mask));
    }
}

// The bins' record words (layout 7 records of compiled programs, Materials_Program_Bins.md): bin b takes
// ceil(count / 32) blocks of 32 records of BinRecordWords[b] words each.
uint MaterialBinRecordWords(StructuredBuffer<uint> pixelCounts, StructuredBuffer<uint> recordWords, uint bin)
{
    const uint words = recordWords[bin];
    return words == 0u ? 0u : ((pixelCounts[bin] + MATERIAL_CLASSIFY_RECORD_BLOCK - 1u) / MATERIAL_CLASSIFY_RECORD_BLOCK) * MATERIAL_CLASSIFY_RECORD_BLOCK * words;
}

// Scan level one, twice: the pixel counts into the list offsets (block sums at [0, blocks)), then the bins' record words
// into their record bases (block sums at [blocks, 2 blocks)).
[shader("compute")]
[numthreads(MATERIAL_SCAN_THREADS, 1, 1)]
void BlockScanCS(uint3 groupThreadId : SV_GroupThreadID, uint3 groupId : SV_GroupID)
{
    StructuredBuffer<uint> pixelCounts = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::PixelCounts)];
    RWStructuredBuffer<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::Offsets)];
    RWStructuredBuffer<uint> blockSums = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::BlockSums)];
    MaterialScanBlocks(pixelCounts, offsets, blockSums, MATERIALS_CLASSIFY_BINS, groupId.x, groupThreadId.x);

    StructuredBuffer<uint> recordWords = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::BinRecordWords)];
    RWStructuredBuffer<uint> recordBases = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::RecordBases)];
    const uint bins = MATERIALS_CLASSIFY_BINS;
    const uint blocks = (bins + MATERIAL_SCAN_BLOCK - 1u) / MATERIAL_SCAN_BLOCK;
    const uint base = groupId.x * MATERIAL_SCAN_BLOCK;
    GroupMemoryBarrierWithGroupSync();
    for (uint i = groupThreadId.x; i < MATERIAL_SCAN_BLOCK; i += MATERIAL_SCAN_THREADS)
    {
        const uint bin = base + i;
        g_materialScanData[i] = bin < bins ? MaterialBinRecordWords(pixelCounts, recordWords, bin) : 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    MaterialScanLoadedBlock(recordBases, blockSums, blocks + groupId.x, bins, groupId.x, groupThreadId.x);
}

// Scan level two, twice: the list offsets and the pixel total, then the record bases. The bins' records take the pool's first
// words this frame: one atomic moves the cursor past them (word 0) and keeps where they start (word 1), so writers that
// allocate per wave (surfaceRecordAllocation.hlsli: the host's own surfaces) take the words after them.
[shader("compute")]
[numthreads(MATERIAL_SCAN_THREADS, 1, 1)]
void BlockOffsetsCS(uint3 groupThreadId : SV_GroupThreadID, uint3 groupId : SV_GroupID)
{
    if (any(groupId != 0u))
    {
        return;
    }
    RWStructuredBuffer<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::Offsets)];
    StructuredBuffer<uint> blockSums = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::BlockSums)];
    RWStructuredBuffer<uint> scannedBlockSums = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::ScannedBlockSums)];
    RWStructuredBuffer<uint> total = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::TotalPixelCount)];
    const uint bins = MATERIALS_CLASSIFY_BINS;
    const uint blocks = MATERIALS_CLASSIFY_ARGUMENT;
    MaterialScanBlockOffsets(offsets, blockSums, scannedBlockSums, total, bins, blocks, groupThreadId.x);

    RWStructuredBuffer<uint> recordBases = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::RecordBases)];
    GroupMemoryBarrierWithGroupSync();
    for (uint i = groupThreadId.x; i < blocks; i += MATERIAL_SCAN_THREADS)
    {
        g_materialScanData[i] = blockSums[blocks + i];
    }
    GroupMemoryBarrierWithGroupSync();
    MaterialScanGroupShared(blocks, groupThreadId.x);
    GroupMemoryBarrierWithGroupSync();
    for (uint element = groupThreadId.x; element < bins; element += MATERIAL_SCAN_THREADS)
    {
        recordBases[element] += g_materialScanResult[element / MATERIAL_SCAN_BLOCK];
    }
    if (groupThreadId.x == 0u)
    {
        const uint recordTotal = blocks > 0u ? g_materialScanResult[blocks - 1u] + g_materialScanData[blocks - 1u] : 0u;
        RWStructuredBuffer<uint> recordCursor = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::RecordCursor)];
        uint start;
        InterlockedAdd(recordCursor[0], recordTotal, start);
        recordCursor[1] = start;
    }
}

// The list, grouped by bin: each bin's pixels from its offset, one cursor atomic per bin per wave.
[shader("compute")]
[numthreads(8, 8, 1)]
void BuildPixelListCS(uint3 dtid : SV_DispatchThreadID)
{
    const uint2 extent = MaterialsHostClassifyExtent();
    if (dtid.x >= extent.x || dtid.y >= extent.y)
    {
        return;
    }
    uint bin;
    uint64_t visibility;
#if defined(MATERIALS_HOST_CLASSIFY_COMPOSE)
    bool compose;
    if (!MaterialsHostClassifyPixel(dtid.xy, bin, visibility, compose))
    {
        return;
    }
    // The compose pass's field region (OP7.6): the pixels whose object may compose a Field source.
    if (compose && (MATERIALS_COMPOSE_FLAGS & MATERIALS_COMPOSE_LISTS_ON) != 0u)
    {
        RWStructuredBuffer<uint> commands = ResourceDescriptorHeap[OptionalResourceDescriptorIndex(Materials::Slot::Evaluation::ComposeCommands)];
        MaterialsComposeAppend(commands, 0u, MATERIALS_COMPOSE_LIST_FIELD, MaterialsComposePackPixel(dtid.xy));
    }
#else
    if (!MaterialsHostClassifyPixel(dtid.xy, bin, visibility))
    {
        return;
    }
#endif
    StructuredBuffer<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::Offsets)];
    RWStructuredBuffer<uint> writeCursors = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::WriteCursors)];
    RWStructuredBuffer<PixelRef> pixelList = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::PixelList)];

    const uint4 groupMask = WaveMatch(bin);
    const uint lane = WaveGetLaneIndex();
    const uint leaderLane = GetWaveGroupLeaderLane(groupMask);
    uint groupBase = 0u;
    if (lane == leaderLane)
    {
        InterlockedAdd(writeCursors[bin], CountBits128(groupMask), groupBase);
    }
    groupBase = WaveReadLaneAt(groupBase, leaderLane);
    pixelList[offsets[bin] + groupBase + GetLaneRankInGroup(groupMask, lane)] = MaterialMakePixelRef(dtid.xy, visibility);
}

// One evaluation command per bin, at the bin's index.
[shader("compute")]
[numthreads(64, 1, 1)]
void BuildEvaluateIndirectArgsCS(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= MATERIALS_CLASSIFY_BINS)
    {
        return;
    }
    StructuredBuffer<uint> pixelCounts = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::PixelCounts)];
    StructuredBuffer<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::Offsets)];
    RWStructuredBuffer<MaterialEvaluationIndirectArgs> commands = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slot::Evaluation::Commands)];
    const uint bin = dtid.x;
    const uint count = pixelCounts[bin];
    commands[bin] = MaterialMakeEvaluationArgs(bin, count != 0u ? offsets[bin] : 0u, count);
}
