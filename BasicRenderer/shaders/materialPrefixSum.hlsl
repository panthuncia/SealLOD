// Terrain region classification's scan (TerrainRegionMaterialEvaluationPasses.h): the materials module's two-level scan
// (MaterialsShaders/include/materialPrefixScan.hlsli) over the terrain region counts.
#include "include/cbuffers.hlsli"
#include "PerPassRootConstants/materialsHostRootConstants.h"
#include "MaterialsShaders/include/materialPrefixScan.hlsli"

[numthreads(MATERIAL_SCAN_THREADS, 1, 1)]
void TerrainRegionBlockScanCS(uint3 groupThreadId : SV_GroupThreadID, uint3 groupId : SV_GroupID)
{
    StructuredBuffer<uint> counts = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionPixelCountBuffer)];
    RWStructuredBuffer<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionOffsetBuffer)];
    RWStructuredBuffer<uint> blockSums = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionBlockSumsBuffer)];
    MaterialScanBlocks(counts, offsets, blockSums, MATERIALS_TERRAIN_REGION_COUNT, groupId.x, groupThreadId.x);
}

[numthreads(MATERIAL_SCAN_THREADS, 1, 1)]
void TerrainRegionBlockOffsetsCS(uint3 groupThreadId : SV_GroupThreadID, uint3 groupId : SV_GroupID)
{
    if (any(groupId != 0u))
    {
        return;
    }
    RWStructuredBuffer<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionOffsetBuffer)];
    StructuredBuffer<uint> blockSums = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionBlockSumsBuffer)];
    RWStructuredBuffer<uint> scannedBlockSums = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionScannedBlockSumsBuffer)];
    RWStructuredBuffer<uint> total = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionTotalPixelCountBuffer)];
    MaterialScanBlockOffsets(offsets, blockSums, scannedBlockSums, total, MATERIALS_TERRAIN_REGION_COUNT, MATERIALS_TERRAIN_REGION_BLOCK_COUNT,
        groupThreadId.x);
}
