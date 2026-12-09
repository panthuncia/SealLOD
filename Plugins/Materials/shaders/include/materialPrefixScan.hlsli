#ifndef MATERIALS_MATERIAL_PREFIX_SCAN_HLSLI
#define MATERIALS_MATERIAL_PREFIX_SCAN_HLSLI

// The two-level exclusive scan of per-bin counts into list offsets (material classification, and the host's terrain region
// classification over its own buffers). Level one (MaterialScanBlocks): one work group per block of MATERIAL_SCAN_BLOCK
// counts, the block's local offsets and its sum. Level two (MaterialScanBlockOffsets): one work group scans the block sums
// (at most MATERIAL_SCAN_BLOCK blocks) and adds each block's prefix to its offsets, and writes the total. Both run
// MATERIAL_SCAN_THREADS threads a group.

#define MATERIAL_SCAN_BLOCK 1024u // materials::evaluation::kBlockSize; a power of two
#define MATERIAL_SCAN_THREADS 256u

groupshared uint g_materialScanData[MATERIAL_SCAN_BLOCK];
groupshared uint g_materialScanResult[MATERIAL_SCAN_BLOCK];
groupshared uint g_materialScanBlockSum;

// Exclusive (Blelloch) scan of g_materialScanData[0, count) into g_materialScanResult, padded to the next power of two.
void MaterialScanGroupShared(uint count, uint threadId)
{
    if (count == 0u)
    {
        return;
    }
    uint padded = 1u;
    while (padded < count)
    {
        padded <<= 1;
    }
    for (uint i = threadId; i < count; i += MATERIAL_SCAN_THREADS)
    {
        g_materialScanResult[i] = g_materialScanData[i];
    }
    for (uint i = threadId + count; i < padded; i += MATERIAL_SCAN_THREADS)
    {
        g_materialScanResult[i] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint stride = 1u; stride < padded; stride <<= 1)
    {
        const uint step = stride << 1;
        for (uint idx = (threadId + 1u) * step - 1u; idx < padded; idx += MATERIAL_SCAN_THREADS * step)
        {
            g_materialScanResult[idx] += g_materialScanResult[idx - stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (threadId == 0u)
    {
        g_materialScanResult[padded - 1u] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = (padded >> 1); stride >= 1u; stride >>= 1)
    {
        const uint step = stride << 1;
        for (uint idx = (threadId + 1u) * step - 1u; idx < padded; idx += MATERIAL_SCAN_THREADS * step)
        {
            const uint t = g_materialScanResult[idx - stride];
            g_materialScanResult[idx - stride] = g_materialScanResult[idx];
            g_materialScanResult[idx] += t;
        }
        GroupMemoryBarrierWithGroupSync();
        if (stride == 1u)
        {
            break;
        }
    }
}

// Level one over a block already in g_materialScanData (the block's values, zero past the end): its local offsets into
// `offsets` and its sum into blockSums[blockSumIndex].
void MaterialScanLoadedBlock(RWStructuredBuffer<uint> offsets, RWStructuredBuffer<uint> blockSums, uint blockSumIndex, uint count,
    uint blockId, uint threadId)
{
    const uint base = blockId * MATERIAL_SCAN_BLOCK;
    const uint blockCount = count > base ? min(MATERIAL_SCAN_BLOCK, count - base) : 0u;
    MaterialScanGroupShared(blockCount, threadId);
    for (uint i = threadId; i < blockCount; i += MATERIAL_SCAN_THREADS)
    {
        offsets[base + i] = g_materialScanResult[i];
    }

    uint localSum = 0u;
    for (uint i = threadId; i < blockCount; i += MATERIAL_SCAN_THREADS)
    {
        localSum += g_materialScanData[i];
    }
    if (threadId == 0u)
    {
        g_materialScanBlockSum = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    InterlockedAdd(g_materialScanBlockSum, localSum);
    GroupMemoryBarrierWithGroupSync();
    if (threadId == 0u && blockId < (count + MATERIAL_SCAN_BLOCK - 1u) / MATERIAL_SCAN_BLOCK)
    {
        blockSums[blockSumIndex] = g_materialScanBlockSum;
    }
}

// Level one, for work group `blockId` of ceil(count / MATERIAL_SCAN_BLOCK).
void MaterialScanBlocks(StructuredBuffer<uint> counts, RWStructuredBuffer<uint> offsets, RWStructuredBuffer<uint> blockSums,
    uint count, uint blockId, uint threadId)
{
    const uint base = blockId * MATERIAL_SCAN_BLOCK;
    for (uint i = threadId; i < MATERIAL_SCAN_BLOCK; i += MATERIAL_SCAN_THREADS)
    {
        const uint globalIndex = base + i;
        g_materialScanData[i] = globalIndex < count ? counts[globalIndex] : 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    MaterialScanLoadedBlock(offsets, blockSums, blockId, count, blockId, threadId);
}

// Level two, in one work group (group 0; others return). `blocks` = ceil(count / MATERIAL_SCAN_BLOCK).
void MaterialScanBlockOffsets(RWStructuredBuffer<uint> offsets, StructuredBuffer<uint> blockSums,
    RWStructuredBuffer<uint> scannedBlockSums, RWStructuredBuffer<uint> total, uint count, uint blocks, uint threadId)
{
    for (uint i = threadId; i < blocks; i += MATERIAL_SCAN_THREADS)
    {
        g_materialScanData[i] = blockSums[i];
    }
    GroupMemoryBarrierWithGroupSync();
    MaterialScanGroupShared(blocks, threadId);
    for (uint i = threadId; i < blocks; i += MATERIAL_SCAN_THREADS)
    {
        scannedBlockSums[i] = g_materialScanResult[i];
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint element = threadId; element < count; element += MATERIAL_SCAN_THREADS)
    {
        offsets[element] += g_materialScanResult[element / MATERIAL_SCAN_BLOCK];
    }
    if (threadId == 0u && blocks > 0u)
    {
        total[0] = g_materialScanResult[blocks - 1u] + g_materialScanData[blocks - 1u];
    }
}

#endif // MATERIALS_MATERIAL_PREFIX_SCAN_HLSLI
