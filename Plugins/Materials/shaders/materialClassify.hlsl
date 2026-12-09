// Material classification (Materials_Module_Plan.md stage 8; include/materialClassification.hlsli): the passes
// materials::evaluation runs before evaluation, in order. Root constants (src/MaterialEvaluation.cpp):
//   ClearMaterialCountersCS, BlockScanCS, BuildEvaluateIndirectArgsCS   UintRootConstant0 = bins
//   BlockOffsetsCS                                                      UintRootConstant0 = bins, UintRootConstant1 = blocks
//   MaterialHistogramCS, BuildPixelListCS                               the host's (materials_classify.hlsli reads its own)
//
// The host implements (MaterialsHost/materials_classify.hlsli):
//   uint2 MaterialsHostClassifyExtent()   the visibility buffer's size in pixels
//   bool MaterialsHostClassifyPixel(uint2 pixel, out uint bin, out uint64_t visibility)
//                                         the material bin of a pixel the module evaluates, and its visibility key; false for
//                                         a pixel with no surface or one the host shades itself

#include "ORGModuleServices/Modules/orgModuleAbi.hlsli"
#include "ORGModuleServices/Modules/orgWaveIntrinsics.hlsli"
#include "MaterialsHost/materials_classify.hlsli"
#include "MaterialsShaders/include/materialClassification.hlsli"
#include "MaterialsShaders/include/materialPrefixScan.hlsli"
#include "MaterialsShaders/include/surfaceTargets.hlsli"

[shader("compute")]
[numthreads(64, 1, 1)]
void ClearMaterialCountersCS(uint3 tid : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint> pixelCounts = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::PixelCounts)];
    RWStructuredBuffer<uint> writeCursors = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::WriteCursors)];
    if (tid.x < UintRootConstant0)
    {
        pixelCounts[tid.x] = 0u;
        writeCursors[tid.x] = 0u;
    }
    // The surface record pool's allocation cursor (layout 7, materialSurfaceWrite.hlsli): the pool is per frame.
    if (tid.x == 0u)
    {
        RWStructuredBuffer<uint> recordCursor = ResourceDescriptorHeap[MaterialsHostSurfaceRecordCursor()];
        recordCursor[0] = 0u;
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
    RWStructuredBuffer<uint> pixelCounts = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::PixelCounts)];
    const uint4 mask = WaveMatch(bin);
    if (IsWaveGroupLeader(mask))
    {
        InterlockedAdd(pixelCounts[bin], CountBits128(mask));
    }
}

[shader("compute")]
[numthreads(MATERIAL_SCAN_THREADS, 1, 1)]
void BlockScanCS(uint3 groupThreadId : SV_GroupThreadID, uint3 groupId : SV_GroupID)
{
    StructuredBuffer<uint> pixelCounts = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::PixelCounts)];
    RWStructuredBuffer<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::Offsets)];
    RWStructuredBuffer<uint> blockSums = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::BlockSums)];
    MaterialScanBlocks(pixelCounts, offsets, blockSums, UintRootConstant0, groupId.x, groupThreadId.x);
}

[shader("compute")]
[numthreads(MATERIAL_SCAN_THREADS, 1, 1)]
void BlockOffsetsCS(uint3 groupThreadId : SV_GroupThreadID, uint3 groupId : SV_GroupID)
{
    if (any(groupId != 0u))
    {
        return;
    }
    RWStructuredBuffer<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::Offsets)];
    StructuredBuffer<uint> blockSums = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::BlockSums)];
    RWStructuredBuffer<uint> scannedBlockSums = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::ScannedBlockSums)];
    RWStructuredBuffer<uint> total = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::TotalPixelCount)];
    MaterialScanBlockOffsets(offsets, blockSums, scannedBlockSums, total, UintRootConstant0, UintRootConstant1, groupThreadId.x);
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
    if (!MaterialsHostClassifyPixel(dtid.xy, bin, visibility))
    {
        return;
    }
    StructuredBuffer<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::Offsets)];
    RWStructuredBuffer<uint> writeCursors = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::WriteCursors)];
    RWStructuredBuffer<PixelRef> pixelList = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::PixelList)];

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
    if (dtid.x >= UintRootConstant0)
    {
        return;
    }
    StructuredBuffer<uint> pixelCounts = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::PixelCounts)];
    StructuredBuffer<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::Offsets)];
    RWStructuredBuffer<MaterialEvaluationIndirectArgs> commands = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::Commands)];
    const uint bin = dtid.x;
    const uint count = pixelCounts[bin];
    commands[bin] = MaterialMakeEvaluationArgs(bin, count != 0u ? offsets[bin] : 0u, count);
}
