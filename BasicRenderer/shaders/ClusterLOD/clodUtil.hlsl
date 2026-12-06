#include "include/cbuffers.hlsli"
#include "include/clodVirtualShadowClipmap.hlsli"
#include "include/clodVirtualShadowDepth.hlsli"
#include "include/structs.hlsli"
#include "host/clod_scene.hlsli"
#include "CLodShaders/include/clodSkinning.hlsli"
#include "include/waveIntrinsicsHelpers.hlsli"
#include "include/indirectCommands.hlsli"
#include "include/clodStructs.hlsli"
#include "include/visibleClusterPacking.hlsli"
#include "host/clod_material.hlsli"
#include "CLodShaders/CLod/RootConstants/clodCreateCommandRootConstants.h"
#include "CLodShaders/CLod/RootConstants/clodClearUintBufferRootConstants.h"
#include "CLodShaders/CLod/RootConstants/clodHistogramRootConstants.h"
#include "CLodShaders/CLod/RootConstants/clodPrefixScanRootConstants.h"
#include "CLodShaders/CLod/RootConstants/clodPrefixOffsetsRootConstants.h"
#include "CLodShaders/CLod/RootConstants/clodCompactionRootConstants.h"
#include "CLodShaders/CLod/RootConstants/clodReyesCreateDispatchArgsRootConstants.h"
#include "CLodShaders/CLod/RootConstants/clodReyesResetRootConstants.h"
#include "CLodShaders/CLod/RootConstants/clodReyesSplitRootConstants.h"
#include "CLodShaders/CLod/RootConstants/clodReyesReplayMergeRootConstants.h"

struct RasterBucketsHistogramIndirectCommand
{
    uint clusterCount;
    uint xDim;
    uint dispatchX, dispatchY, dispatchZ;
};

static const uint CLOD_TELEMETRY_DISABLED_DESCRIPTOR = 0xFFFFFFFFu;

static const uint WG_COUNTER_RASTER_SORT_HISTOGRAM_INPUTS = 80u;

static const uint WG_COUNTER_RASTER_SORT_HISTOGRAM_VOXEL_SKIPPED = 81u;

static const uint WG_COUNTER_RASTER_SORT_HISTOGRAM_REYES_SKIPPED = 82u;

static const uint WG_COUNTER_RASTER_SORT_HISTOGRAM_TRIANGLE_CONTRIBUTORS = 83u;

static const uint WG_COUNTER_RASTER_SORT_COMPACTION_INPUTS = 84u;

static const uint WG_COUNTER_RASTER_SORT_COMPACTION_VOXEL_SKIPPED = 85u;

static const uint WG_COUNTER_RASTER_SORT_COMPACTION_REYES_SKIPPED = 86u;

static const uint WG_COUNTER_RASTER_SORT_COMPACTION_TRIANGLE_EMITTED = 87u;

static const uint WG_COUNTER_RASTER_ARGS_NONZERO_BUCKETS = 250u;

static const uint WG_COUNTER_RASTER_ARGS_DISPATCH_GROUPS = 251u;

void CLodSortTelemetryAdd(uint descriptorIndex, uint counterIndex, uint value)
{
    if (descriptorIndex == CLOD_TELEMETRY_DISABLED_DESCRIPTOR || value == 0u)
    {
        return;
    }

    RWStructuredBuffer<uint> telemetryCounters = ResourceDescriptorHeap[descriptorIndex];
    InterlockedAdd(telemetryCounters[counterIndex], value);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void ClearUintStructuredBufferCSMain(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= CLOD_CLEAR_UINT_BUFFER_COUNT)
    {
        return;
    }

    RWStructuredBuffer<uint> outBuffer = ResourceDescriptorHeap[CLOD_CLEAR_UINT_BUFFER_DESCRIPTOR_INDEX];
    outBuffer[dtid.x] = CLOD_CLEAR_UINT_BUFFER_VALUE;
}

bool CLodProjectWorldToShadowUv(float3 positionWS, CLodVirtualShadowCompactShadowCameraInfo shadowCamera, out float2 shadowUv);

bool CLodProjectWorldToShadowUv(float3 positionWS, row_major matrix shadowViewProjection, out float2 shadowUv);

uint CLodCalculateShadowCascadeIndex(float depth, uint numCascadeSplits, float4 cascadeSplits)
{
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        if (i >= numCascadeSplits)
        {
            break;
        }

        if (depth < cascadeSplits[i])
        {
            return i;
        }
    }

    return numCascadeSplits > 0u ? (numCascadeSplits - 1u) : 0u;
}

float3 CLodRayPlaneIntersection(float3 rayDirection, float3 rayOrigin, float3 planeNormal, float3 planeOrigin)
{
    const float denom = dot(planeNormal, rayDirection);
    if (abs(denom) <= 1.0e-5f)
    {
        return planeOrigin;
    }

    const float t = dot(planeOrigin - rayOrigin, planeNormal) / denom;
    return rayOrigin + t * rayDirection;
}

bool CLodProjectWorldToShadowUv(float3 positionWS, CLodVirtualShadowCompactShadowCameraInfo shadowCamera, out float2 shadowUv)
{
    const float4 shadowClip = mul(float4(positionWS, 1.0f), shadowCamera.viewProjection);
    const float safeW = max(abs(shadowClip.w), 1.0e-6f);
    const float3 projected = shadowClip.xyz / safeW;

    if (projected.x < -1.0f || projected.x > 1.0f ||
        projected.y < -1.0f || projected.y > 1.0f ||
        projected.z < 0.0f || projected.z > 1.0f)
    {
        shadowUv = 0.0f.xx;
        return false;
    }

    shadowUv = projected.xy * 0.5f + 0.5f;
    shadowUv.y = 1.0f - shadowUv.y;
    return true;
}

bool CLodProjectWorldToShadowUv(float3 positionWS, row_major matrix shadowViewProjection, out float2 shadowUv)
{
    const float4 shadowClip = mul(float4(positionWS, 1.0f), shadowViewProjection);
    const float safeW = max(abs(shadowClip.w), 1.0e-6f);
    const float3 projected = shadowClip.xyz / safeW;

    if (projected.x < -1.0f || projected.x > 1.0f ||
        projected.y < -1.0f || projected.y > 1.0f ||
        projected.z < 0.0f || projected.z > 1.0f)
    {
        shadowUv = 0.0f.xx;
        return false;
    }

    shadowUv = projected.xy * 0.5f + 0.5f;
    shadowUv.y = 1.0f - shadowUv.y;
    return true;
}

uint CLodDirectionalShadowPageViewInfoIndex(uint2 wrappedPageCoords, uint clipmapIndex, uint pageTableResolution)
{
    return clipmapIndex * (pageTableResolution * pageTableResolution) +
        wrappedPageCoords.y * pageTableResolution +
        wrappedPageCoords.x;
}

bool CLodTrySetPredictedPageBit(RWStructuredBuffer<uint> bitsetWords, uint key)
{
    const uint wordIndex = key >> 5u;
    const uint bitMask = 1u << (key & 31u);
    uint previousWord = 0u;
    InterlockedOr(bitsetWords[wordIndex], bitMask, previousWord);
    return (previousWord & bitMask) == 0u;
}

bool CLodIsVisibleClusterOwnedByReyes(uint visibleClusterIndex, uint ownershipDescriptorIndex)
{
    StructuredBuffer<uint> ownershipWords = ResourceDescriptorHeap[ownershipDescriptorIndex];
    const uint ownershipWord = ownershipWords[visibleClusterIndex >> 5u];
    return ((ownershipWord >> (visibleClusterIndex & 31u)) & 1u) != 0u;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void ClearReyesOwnershipBitsetCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint wordIndex = dispatchThreadId.x;
    if (wordIndex >= CLOD_REYES_RESET_OWNERSHIP_BITSET_WORD_COUNT)
    {
        return;
    }

    RWStructuredBuffer<uint> ownershipWords = ResourceDescriptorHeap[CLOD_REYES_RESET_OWNERSHIP_BITSET_DESCRIPTOR_INDEX];
    ownershipWords[wordIndex] = 0u;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ClearReyesQueueCountersCSMain()
{
    RWStructuredBuffer<uint> fullClusterCounter = ResourceDescriptorHeap[CLOD_REYES_RESET_FULL_CLUSTER_COUNTER_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> ownedClusterCounter = ResourceDescriptorHeap[CLOD_REYES_RESET_OWNED_CLUSTER_COUNTER_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> splitQueueCounterA = ResourceDescriptorHeap[CLOD_REYES_RESET_SPLIT_QUEUE_COUNTER_A_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> splitQueueOverflowA = ResourceDescriptorHeap[CLOD_REYES_RESET_SPLIT_QUEUE_OVERFLOW_A_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> splitQueueCounterB = ResourceDescriptorHeap[CLOD_REYES_RESET_SPLIT_QUEUE_COUNTER_B_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> splitQueueOverflowB = ResourceDescriptorHeap[CLOD_REYES_RESET_SPLIT_QUEUE_OVERFLOW_B_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> diceQueueCounter = ResourceDescriptorHeap[CLOD_REYES_RESET_DICE_QUEUE_COUNTER_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> diceQueueOverflow = ResourceDescriptorHeap[CLOD_REYES_RESET_DICE_QUEUE_OVERFLOW_DESCRIPTOR_INDEX];

    fullClusterCounter[0] = 0u;
    ownedClusterCounter[0] = 0u;
    splitQueueCounterA[0] = 0u;
    splitQueueOverflowA[0] = 0u;
    splitQueueCounterB[0] = 0u;
    splitQueueOverflowB[0] = 0u;
    if (CLOD_REYES_RESET_CLEAR_DICE_QUEUE_COUNTER != 0u)
    {
        diceQueueCounter[0] = 0u;
    }
    diceQueueOverflow[0] = 0u;

    if (CLOD_REYES_RESET_REPLAY_SPLIT_QUEUE_COUNTER_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        RWStructuredBuffer<uint> replaySplitCounter = ResourceDescriptorHeap[CLOD_REYES_RESET_REPLAY_SPLIT_QUEUE_COUNTER_DESCRIPTOR_INDEX];
        replaySplitCounter[0] = 0u;
    }
    if (CLOD_REYES_RESET_REPLAY_SPLIT_QUEUE_OVERFLOW_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        RWStructuredBuffer<uint> replaySplitOverflow = ResourceDescriptorHeap[CLOD_REYES_RESET_REPLAY_SPLIT_QUEUE_OVERFLOW_DESCRIPTOR_INDEX];
        replaySplitOverflow[0] = 0u;
    }
    if (CLOD_REYES_RESET_REPLAY_DICE_QUEUE_COUNTER_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        RWStructuredBuffer<uint> replayDiceCounter = ResourceDescriptorHeap[CLOD_REYES_RESET_REPLAY_DICE_QUEUE_COUNTER_DESCRIPTOR_INDEX];
        replayDiceCounter[0] = 0u;
    }
    if (CLOD_REYES_RESET_REPLAY_DICE_QUEUE_OVERFLOW_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        RWStructuredBuffer<uint> replayDiceOverflow = ResourceDescriptorHeap[CLOD_REYES_RESET_REPLAY_DICE_QUEUE_OVERFLOW_DESCRIPTOR_INDEX];
        replayDiceOverflow[0] = 0u;
    }
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ClearReyesSplitOutputCountersCSMain()
{
    RWStructuredBuffer<uint> outputSplitQueueCounter = ResourceDescriptorHeap[CLOD_REYES_SPLIT_OUTPUT_SPLIT_QUEUE_COUNTER_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> outputSplitQueueOverflowCounter = ResourceDescriptorHeap[CLOD_REYES_SPLIT_OUTPUT_SPLIT_QUEUE_OVERFLOW_DESCRIPTOR_INDEX];

    outputSplitQueueCounter[0] = 0u;
    outputSplitQueueOverflowCounter[0] = 0u;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void BuildReyesDispatchArgsCSMain()
{
    StructuredBuffer<uint> sourceCounterBuffer = ResourceDescriptorHeap[CLOD_REYES_CREATE_DISPATCH_ARGS_SOURCE_COUNTER_DESCRIPTOR_INDEX];
    RWStructuredBuffer<CLodReyesDispatchIndirectCommand> indirectArgsBuffer = ResourceDescriptorHeap[CLOD_REYES_CREATE_DISPATCH_ARGS_OUTPUT_DESCRIPTOR_INDEX];

    uint workItemCount = sourceCounterBuffer.Load(0);
    if (CLOD_REYES_CREATE_DISPATCH_ARGS_SOURCE_BASE_COUNTER_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        StructuredBuffer<uint> sourceBaseCounterBuffer = ResourceDescriptorHeap[CLOD_REYES_CREATE_DISPATCH_ARGS_SOURCE_BASE_COUNTER_DESCRIPTOR_INDEX];
        const uint baseWorkItemCount = sourceBaseCounterBuffer.Load(0);
        workItemCount = (workItemCount > baseWorkItemCount) ? (workItemCount - baseWorkItemCount) : 0u;
    }
    const uint threadsPerGroup = max(CLOD_REYES_CREATE_DISPATCH_ARGS_THREADS_PER_GROUP, 1u);
    workItemCount = min(workItemCount, CLOD_REYES_CREATE_DISPATCH_ARGS_MAX_WORK_ITEM_COUNT);

    indirectArgsBuffer[0].dispatchX = (workItemCount + threadsPerGroup - 1u) / threadsPerGroup;
    indirectArgsBuffer[0].dispatchY = 1u;
    indirectArgsBuffer[0].dispatchZ = 1u;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void MergeReyesReplaySplitQueueCSMain(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    StructuredBuffer<CLodReyesSplitQueueEntry> sourceQueue =
        ResourceDescriptorHeap[CLOD_REYES_REPLAY_MERGE_SOURCE_DESCRIPTOR_INDEX];
    StructuredBuffer<uint> sourceCounter =
        ResourceDescriptorHeap[CLOD_REYES_REPLAY_MERGE_SOURCE_COUNTER_DESCRIPTOR_INDEX];
    RWStructuredBuffer<CLodReyesSplitQueueEntry> destQueue =
        ResourceDescriptorHeap[CLOD_REYES_REPLAY_MERGE_DEST_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> destCounter =
        ResourceDescriptorHeap[CLOD_REYES_REPLAY_MERGE_DEST_COUNTER_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> destOverflow =
        ResourceDescriptorHeap[CLOD_REYES_REPLAY_MERGE_DEST_OVERFLOW_DESCRIPTOR_INDEX];
    RWStructuredBuffer<CLodReyesTelemetry> telemetryBuffer =
        ResourceDescriptorHeap[CLOD_REYES_REPLAY_MERGE_TELEMETRY_DESCRIPTOR_INDEX];

    const uint sourceIndex = dispatchThreadID.x;
    const uint sourceCount = sourceCounter[0];
    if (sourceIndex >= sourceCount)
    {
        return;
    }

    uint destIndex = 0u;
    InterlockedAdd(destCounter[0], 1u, destIndex);
    if (destIndex >= CLOD_REYES_REPLAY_MERGE_CAPACITY)
    {
        InterlockedAdd(destOverflow[0], 1u);
        InterlockedAdd(telemetryBuffer[0].replaySplitQueueOverflowCount, 1u);
        return;
    }

    destQueue[destIndex] = sourceQueue[sourceIndex];
    InterlockedAdd(telemetryBuffer[0].replaySplitMergeCount, 1u);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void MergeReyesReplayDiceQueueCSMain(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    StructuredBuffer<CLodReyesDiceQueueEntry> sourceQueue =
        ResourceDescriptorHeap[CLOD_REYES_REPLAY_MERGE_SOURCE_DESCRIPTOR_INDEX];
    StructuredBuffer<uint> sourceCounter =
        ResourceDescriptorHeap[CLOD_REYES_REPLAY_MERGE_SOURCE_COUNTER_DESCRIPTOR_INDEX];
    RWStructuredBuffer<CLodReyesDiceQueueEntry> destQueue =
        ResourceDescriptorHeap[CLOD_REYES_REPLAY_MERGE_DEST_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> destCounter =
        ResourceDescriptorHeap[CLOD_REYES_REPLAY_MERGE_DEST_COUNTER_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> destOverflow =
        ResourceDescriptorHeap[CLOD_REYES_REPLAY_MERGE_DEST_OVERFLOW_DESCRIPTOR_INDEX];
    RWStructuredBuffer<CLodReyesTelemetry> telemetryBuffer =
        ResourceDescriptorHeap[CLOD_REYES_REPLAY_MERGE_TELEMETRY_DESCRIPTOR_INDEX];

    const uint sourceIndex = dispatchThreadID.x;
    const uint sourceCount = sourceCounter[0];
    if (sourceIndex >= sourceCount)
    {
        return;
    }

    uint destIndex = 0u;
    InterlockedAdd(destCounter[0], 1u, destIndex);
    if (destIndex >= CLOD_REYES_REPLAY_MERGE_CAPACITY)
    {
        InterlockedAdd(destOverflow[0], 1u);
        InterlockedAdd(telemetryBuffer[0].replayDiceQueueOverflowCount, 1u);
        return;
    }

    destQueue[destIndex] = sourceQueue[sourceIndex];
    InterlockedAdd(telemetryBuffer[0].replayDiceMergeCount, 1u);
}

uint CLodGetHistogramVisibleClusterReadIndex(uint linearizedID)
{
    uint readBase = 0u;
    if (CLOD_HISTOGRAM_READ_BASE_COUNTER_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        StructuredBuffer<uint> readBaseCounter = ResourceDescriptorHeap[CLOD_HISTOGRAM_READ_BASE_COUNTER_DESCRIPTOR_INDEX];
        readBase = readBaseCounter.Load(0);
    }

    if ((CLOD_HISTOGRAM_READ_MODE_FLAGS & CLOD_HISTOGRAM_READ_FLAG_REVERSED) != 0u)
    {
        return CLOD_HISTOGRAM_READ_CAPACITY - 1u - (readBase + linearizedID);
    }

    return readBase + linearizedID;
}

uint CLodGetCompactionVisibleClusterReadIndex(uint linearizedID)
{
    uint readBase = 0u;
    if (CLOD_COMPACTION_READ_BASE_COUNTER_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        StructuredBuffer<uint> readBaseCounter = ResourceDescriptorHeap[CLOD_COMPACTION_READ_BASE_COUNTER_DESCRIPTOR_INDEX];
        readBase = readBaseCounter.Load(0);
    }

    if ((CLOD_COMPACTION_READ_MODE_FLAGS & CLOD_COMPACTION_READ_FLAG_REVERSED) != 0u)
    {
        return CLOD_COMPACTION_READ_CAPACITY - 1u - (readBase + linearizedID);
    }

    return readBase + linearizedID;
}

#define CLUSTER_HISTOGRAM_GROUP_SIZE 8

// Single-thread shader to create a command for histogram eval
[shader("compute")]
[numthreads(1, 1, 1)]
void CreateRasterBucketsHistogramCommandCSMain()
{
    RWStructuredBuffer<RasterBucketsHistogramIndirectCommand> outCommand = ResourceDescriptorHeap[CLOD_CREATE_RASTER_BUCKET_HISTOGRAM_COMMAND_DESCRIPTOR_INDEX];
    StructuredBuffer<uint> clusterCountBuffer = ResourceDescriptorHeap[CLOD_CREATE_VISIBLE_CLUSTERS_COUNTER_DESCRIPTOR_INDEX];

    // Given the cluster count, find dispatch dimensions that minimizes wasted threads
    // Producers use monotonic counters and may report more work than fit in the
    // destination buffer. Never turn that overflow value into an unbounded
    // indirect dispatch.
    // Keep both operands explicitly unsigned. DXIL accepts the untyped macro
    // literal here, but DXC's SPIR-V path otherwise emits an invalid mixed-type
    // GLSL.std.450 UMin instruction.
    const uint reportedClusterCount = clusterCountBuffer.Load(0u);
    uint clusterCount = reportedClusterCount < uint(CLOD_CREATE_VISIBLE_CLUSTERS_CAPACITY)
        ? reportedClusterCount
        : uint(CLOD_CREATE_VISIBLE_CLUSTERS_CAPACITY);
    uint numBuckets = CLOD_CREATE_NUM_RASTER_BUCKETS;
    uint totalItems = max(clusterCount, numBuckets);

    uint groupsNeeded = (totalItems + CLUSTER_HISTOGRAM_GROUP_SIZE - 1u) / CLUSTER_HISTOGRAM_GROUP_SIZE;

    const uint kMaxDim = 65535u;
    uint dispatchX = (uint) ceil(sqrt((float) groupsNeeded));
    if (dispatchX > kMaxDim)
    {
        dispatchX = kMaxDim;
    }

    uint dispatchY = (groupsNeeded + dispatchX - 1u) / dispatchX;
    if (dispatchY > kMaxDim)
    {
        dispatchY = kMaxDim;
    }

    outCommand[0].clusterCount = clusterCount;
    outCommand[0].xDim = dispatchX;
    outCommand[0].dispatchX = dispatchX;
    outCommand[0].dispatchY = dispatchY;
    outCommand[0].dispatchZ = 1;

    if (CLOD_CREATE_WORKGRAPH_NODE_INPUTS_DESCRIPTOR_INDEX != 0xFFFFFFFFu &&
        CLOD_CREATE_OCCLUSION_REPLAY_STATE_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        StructuredBuffer<CLodReplayBufferState> replayStateBuffer = ResourceDescriptorHeap[CLOD_CREATE_OCCLUSION_REPLAY_STATE_DESCRIPTOR_INDEX];
        RWStructuredBuffer<CLodNodeGpuInput> nodeInputs = ResourceDescriptorHeap[CLOD_CREATE_WORKGRAPH_NODE_INPUTS_DESCRIPTOR_INDEX];

        const CLodReplayBufferState replayState = replayStateBuffer[0];

        const uint nodeReplayCount = min(replayState.nodeWriteCount, CLOD_NODE_REPLAY_CAPACITY);
        const uint meshletReplayCount = min(replayState.meshletWriteCount, CLOD_MESHLET_REPLAY_CAPACITY);
        const uint reyesSplitReplayCount = min(replayState.reyesSplitWriteCount, CLOD_REYES_SPLIT_REPLAY_CAPACITY);
        const uint reyesDiceReplayCount = min(replayState.reyesDiceWriteCount, CLOD_REYES_DICE_REPLAY_CAPACITY);
        const uint64_t replayAddress =
            (uint64_t(CLOD_CREATE_REPLAY_ADDRESS_HIGH) << 32u) |
            uint64_t(CLOD_CREATE_REPLAY_ADDRESS_LOW);
        const uint64_t nodeInputAddress =
            (uint64_t(CLOD_CREATE_NODE_INPUT_ADDRESS_HIGH) << 32u) |
            uint64_t(CLOD_CREATE_NODE_INPUT_ADDRESS_LOW);

        // Slot 0 is CLodMultiNodeGpuInput (CPU initialized); slot 1+ are CLodNodeGpuInput records.
        // Runtime patching occurs after render-graph alias placement, so these
        // addresses remain valid for the complete phase-2 replay lifetime.
        nodeInputs[0].entrypointIndex = CLOD_CREATE_NODE_INPUT_COUNT;
        nodeInputs[0].numRecords = 0u;
        nodeInputs[0].recordsAddress = nodeInputAddress + 24u;
        nodeInputs[0].recordStride = 24u;

        // Entry point 1 = TraverseNodes.
        nodeInputs[1].entrypointIndex = 1u;
        nodeInputs[1].numRecords = nodeReplayCount;
        nodeInputs[1].recordsAddress = replayAddress;
        nodeInputs[1].recordStride = CLOD_NODE_REPLAY_STRIDE_BYTES;

        // Entry point 2 = ClusterCull1.
        nodeInputs[2].entrypointIndex = 2u;
        nodeInputs[2].numRecords = meshletReplayCount;
        nodeInputs[2].recordsAddress =
            replayAddress + CLOD_REPLAY_MESHLET_REGION_OFFSET;
        nodeInputs[2].recordStride = CLOD_MESHLET_REPLAY_STRIDE_BYTES;

        if (CLOD_CREATE_NODE_INPUT_COUNT > 2u)
        {
            nodeInputs[3].entrypointIndex = 3u;
            nodeInputs[3].numRecords = reyesSplitReplayCount;
            nodeInputs[3].recordsAddress =
                replayAddress + CLOD_REPLAY_REYES_SPLIT_REGION_OFFSET;
            nodeInputs[3].recordStride = CLOD_REYES_SPLIT_REPLAY_STRIDE_BYTES;
            nodeInputs[4].entrypointIndex = 4u;
            nodeInputs[4].numRecords = reyesDiceReplayCount;
            nodeInputs[4].recordsAddress =
                replayAddress + CLOD_REPLAY_REYES_DICE_REGION_OFFSET;
            nodeInputs[4].recordStride = CLOD_REYES_DICE_REPLAY_STRIDE_BYTES;
        }
    }
}

// IndirectCommandSignatureRootConstant0 = cluster count
// IndirectCommandSignatureRootConstant1 = xDim
[shader("compute")]
[numthreads(CLUSTER_HISTOGRAM_GROUP_SIZE, 1, 1)]
void ClusterRasterBucketsHistogramCSMain(uint3 DTid : SV_DispatchThreadID)
{
    // Linearize the 2D dispatch thread ID
    // Root constant is dispatchX in groups, convert to thread width.
    uint xDimThreads = IndirectCommandSignatureRootConstant1 * CLUSTER_HISTOGRAM_GROUP_SIZE;
    uint linearizedID = DTid.x + DTid.y * xDimThreads;
    StructuredBuffer<uint> clusterCountBuffer = ResourceDescriptorHeap[CLOD_HISTOGRAM_VISIBLE_CLUSTERS_COUNTER_DESCRIPTOR_INDEX];
    uint readBase = 0u;
    if (CLOD_HISTOGRAM_READ_BASE_COUNTER_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        StructuredBuffer<uint> readBaseCounter = ResourceDescriptorHeap[CLOD_HISTOGRAM_READ_BASE_COUNTER_DESCRIPTOR_INDEX];
        readBase = readBaseCounter.Load(0);
    }
    const uint readableCount = (readBase < CLOD_HISTOGRAM_READ_CAPACITY)
        ? (CLOD_HISTOGRAM_READ_CAPACITY - readBase)
        : 0u;
    const uint reportedClusterCount = clusterCountBuffer.Load(0u);
    uint clusterCount = reportedClusterCount < readableCount ? reportedClusterCount : readableCount;
    
    if (linearizedID >= clusterCount) {
        return;
    }

    const uint visibleClusterReadIndex = CLodGetHistogramVisibleClusterReadIndex(linearizedID);
    CLodSortTelemetryAdd(CLOD_HISTOGRAM_TELEMETRY_DESCRIPTOR_INDEX, WG_COUNTER_RASTER_SORT_HISTOGRAM_INPUTS, 1u);
    if ((CLOD_HISTOGRAM_READ_MODE_FLAGS & CLOD_HISTOGRAM_READ_FLAG_SKIP_REYES_OWNED) != 0u &&
        CLodIsVisibleClusterOwnedByReyes(visibleClusterReadIndex, CLOD_HISTOGRAM_REYES_OWNERSHIP_BITSET_DESCRIPTOR_INDEX)) {
        CLodSortTelemetryAdd(CLOD_HISTOGRAM_TELEMETRY_DESCRIPTOR_INDEX, WG_COUNTER_RASTER_SORT_HISTOGRAM_REYES_SKIPPED, 1u);
        return;
    }

    ByteAddressBuffer visibleClusters = ResourceDescriptorHeap[CLOD_HISTOGRAM_VISIBLE_CLUSTERS_BUFFER_DESCRIPTOR_INDEX];
    const uint4 packedCluster = CLodLoadVisibleClusterPacked(visibleClusters, visibleClusterReadIndex);
    if (CLodVisibleClusterIsVoxel(packedCluster))
    {
        CLodSortTelemetryAdd(CLOD_HISTOGRAM_TELEMETRY_DESCRIPTOR_INDEX, WG_COUNTER_RASTER_SORT_HISTOGRAM_VOXEL_SKIPPED, 1u);
        return;
    }

    // TODO: Remove load chain
    uint instanceIndex = CLodVisibleClusterInstanceID(packedCluster);
    const ClodMeshTemplate meshTemplate = ClodHostLoadMeshTemplateForDraw(instanceIndex);
    uint paletteIndex = 0u;
    if (CLodTemplateHasPalette(meshTemplate) && CLOD_HISTOGRAM_VISIBLE_CLUSTER_SIDE_BAND_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        StructuredBuffer<uint2> sideBand = ResourceDescriptorHeap[CLOD_HISTOGRAM_VISIBLE_CLUSTER_SIDE_BAND_DESCRIPTOR_INDEX];
        paletteIndex = sideBand[visibleClusterReadIndex].y;
    }
    uint rasterBucketIndex = ClodHostRasterBucket(CLodResolveMaterialSlot(meshTemplate, paletteIndex), 0u);
    if (rasterBucketIndex >= CLOD_HISTOGRAM_NUM_RASTER_BUCKETS)
    {
        return;
    }

    // Group threads in the wave by matId
    uint4 mask = WaveMatch(rasterBucketIndex);

    if (IsWaveGroupLeader(mask))
    {
        uint groupSize = CountBits128(mask);
        RWStructuredBuffer<uint> histogramBuffer = ResourceDescriptorHeap[CLOD_HISTOGRAM_RASTER_BUCKETS_HISTOGRAM_DESCRIPTOR_INDEX];
        InterlockedAdd(histogramBuffer[rasterBucketIndex], groupSize);
        CLodSortTelemetryAdd(CLOD_HISTOGRAM_TELEMETRY_DESCRIPTOR_INDEX, WG_COUNTER_RASTER_SORT_HISTOGRAM_TRIANGLE_CONTRIBUTORS, groupSize);
    }
}

static const uint CLOD_BUCKET_BLOCK_SIZE = 1024; // must be power-of-two

static const uint CLOD_BUCKET_SCAN_THREADS = 256;

groupshared uint s_bucketData[CLOD_BUCKET_BLOCK_SIZE];

groupshared uint s_bucketScan[CLOD_BUCKET_BLOCK_SIZE];

groupshared uint s_bucketBlockSum;

void CLODExclusiveScanBlock(uint Nblock, uint threadId)
{
    if (Nblock == 0)
    {
        return;
    }

    uint P = 1;
    while (P < Nblock)
    {
        P <<= 1;
    }

    for (uint i = threadId; i < Nblock; i += CLOD_BUCKET_SCAN_THREADS)
    {
        s_bucketScan[i] = s_bucketData[i];
    }
    for (uint i = threadId + Nblock; i < P; i += CLOD_BUCKET_SCAN_THREADS)
    {
        s_bucketScan[i] = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint stride = 1; stride < P; stride <<= 1)
    {
        uint idx = (threadId + 1) * (stride << 1) - 1;
        if (idx < P)
        {
            s_bucketScan[idx] += s_bucketScan[idx - stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (threadId == 0)
    {
        s_bucketScan[P - 1] = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint stride = (P >> 1); stride >= 1; stride >>= 1)
    {
        uint idx = (threadId + 1) * (stride << 1) - 1;
        if (idx < P)
        {
            uint t = s_bucketScan[idx - stride];
            s_bucketScan[idx - stride] = s_bucketScan[idx];
            s_bucketScan[idx] += t;
        }
        GroupMemoryBarrierWithGroupSync();

        if (stride == 1)
            break;
    }
}

// Root constants:
// UintRootConstant0 = NumBuckets
[numthreads(CLOD_BUCKET_SCAN_THREADS, 1, 1)]
void RasterBucketsBlockScanCS(uint3 groupThreadId : SV_GroupThreadID,
                              uint3 groupId : SV_GroupID)
{
    StructuredBuffer<uint> histogram = ResourceDescriptorHeap[CLOD_PREFIX_SCAN_RASTER_BUCKETS_HISTOGRAM_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> offsets = ResourceDescriptorHeap[CLOD_PREFIX_SCAN_RASTER_BUCKETS_OFFSETS_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> blockSums = ResourceDescriptorHeap[CLOD_PREFIX_SCAN_RASTER_BUCKETS_BLOCK_SUMS_DESCRIPTOR_INDEX];

    uint N = CLOD_PREFIX_SCAN_NUM_BUCKETS;
    uint blockId = groupId.x;
    uint localTid = groupThreadId.x;
    uint base = blockId * CLOD_BUCKET_BLOCK_SIZE;

    for (uint i = localTid; i < CLOD_BUCKET_BLOCK_SIZE; i += CLOD_BUCKET_SCAN_THREADS)
    {
        uint globalIdx = base + i;
        s_bucketData[i] = (globalIdx < N) ? histogram[globalIdx] : 0;
    }
    GroupMemoryBarrierWithGroupSync();

    uint Nblock = 0;
    if (N > base)
        Nblock = min(CLOD_BUCKET_BLOCK_SIZE, N - base);

    CLODExclusiveScanBlock(Nblock, localTid);

    for (uint i = localTid; i < Nblock; i += CLOD_BUCKET_SCAN_THREADS)
    {
        offsets[base + i] = s_bucketScan[i];
    }

    uint localSum = 0;
    for (uint i = localTid; i < Nblock; i += CLOD_BUCKET_SCAN_THREADS)
    {
        localSum += s_bucketData[i];
    }

    if (localTid == 0)
        s_bucketBlockSum = 0;
    GroupMemoryBarrierWithGroupSync();

    InterlockedAdd(s_bucketBlockSum, localSum);
    GroupMemoryBarrierWithGroupSync();

    if (localTid == 0)
    {
        uint numBlocks = (N + CLOD_BUCKET_BLOCK_SIZE - 1) / CLOD_BUCKET_BLOCK_SIZE;
        if (blockId < numBlocks)
        {
            blockSums[blockId] = s_bucketBlockSum;
        }
    }
}

// Root constants:
// UintRootConstant0 = NumBuckets
// UintRootConstant1 = NumBlocks
[numthreads(CLOD_BUCKET_SCAN_THREADS, 1, 1)]
void RasterBucketsBlockOffsetsCS(uint3 groupThreadId : SV_GroupThreadID,
                                 uint3 groupId : SV_GroupID)
{
    if (groupId.x != 0 || groupId.y != 0 || groupId.z != 0)
        return;

    RWStructuredBuffer<uint> offsets = ResourceDescriptorHeap[CLOD_PREFIX_OFFSETS_RASTER_BUCKETS_OFFSETS_DESCRIPTOR_INDEX];
    StructuredBuffer<uint> blockSums = ResourceDescriptorHeap[CLOD_PREFIX_OFFSETS_RASTER_BUCKETS_BLOCK_SUMS_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> scannedBlockSums = ResourceDescriptorHeap[CLOD_PREFIX_OFFSETS_RASTER_BUCKETS_SCANNED_BLOCK_SUMS_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> totalOut = ResourceDescriptorHeap[CLOD_PREFIX_OFFSETS_RASTER_BUCKETS_TOTAL_COUNT_DESCRIPTOR_INDEX];

    uint N = CLOD_PREFIX_OFFSETS_NUM_BUCKETS;
    uint B = CLOD_PREFIX_OFFSETS_NUM_BLOCKS;

    uint localTid = groupThreadId.x;

    for (uint i = localTid; i < B; i += CLOD_BUCKET_SCAN_THREADS)
    {
        s_bucketData[i] = blockSums[i];
    }
    GroupMemoryBarrierWithGroupSync();

    CLODExclusiveScanBlock(B, localTid);

    for (uint i = localTid; i < B; i += CLOD_BUCKET_SCAN_THREADS)
    {
        scannedBlockSums[i] = s_bucketScan[i];
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint elem = localTid; elem < N; elem += CLOD_BUCKET_SCAN_THREADS)
    {
        uint blockId = elem / CLOD_BUCKET_BLOCK_SIZE;
        uint prefix = s_bucketScan[blockId];
        offsets[elem] += prefix;
    }

    if (localTid == 0 && B > 0)
    {
        uint total = s_bucketScan[B - 1] + s_bucketData[B - 1];
        totalOut[0] = total;
    }
}

uint GetRasterBucketIndexFromInstance(
    uint instanceID,
    uint paletteIndex,
    out ClodMeshTemplate instanceData)
{
    instanceData = ClodHostLoadMeshTemplateForDraw(instanceID);
    return ClodHostRasterBucket(CLodResolveMaterialSlot(instanceData, paletteIndex), 0u);
}

static const uint CLOD_COMPACTION_GROUP_SIZE = CLUSTER_HISTOGRAM_GROUP_SIZE;

[shader("compute")]
[numthreads(CLOD_COMPACTION_GROUP_SIZE, 1, 1)]
void CompactClustersAndBuildIndirectArgsCS(uint3 dtid : SV_DispatchThreadID)
{
    uint xDimThreads = IndirectCommandSignatureRootConstant1 * CLOD_COMPACTION_GROUP_SIZE;
    uint linearizedID = dtid.x + dtid.y * xDimThreads;

    StructuredBuffer<uint> visibleClusterCountBuffer = ResourceDescriptorHeap[CLOD_COMPACTION_VISIBLE_CLUSTERS_COUNTER_DESCRIPTOR_INDEX];
    uint readBase = 0u;
    if (CLOD_COMPACTION_READ_BASE_COUNTER_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        StructuredBuffer<uint> readBaseCounter = ResourceDescriptorHeap[CLOD_COMPACTION_READ_BASE_COUNTER_DESCRIPTOR_INDEX];
        readBase = readBaseCounter.Load(0);
    }
    const uint readableCount = (readBase < CLOD_COMPACTION_READ_CAPACITY)
        ? (CLOD_COMPACTION_READ_CAPACITY - readBase)
        : 0u;
    const uint reportedClusterCount = visibleClusterCountBuffer.Load(0u);
    const uint clusterCount = reportedClusterCount < readableCount ? reportedClusterCount : readableCount;

    StructuredBuffer<uint> histogram = ResourceDescriptorHeap[CLOD_COMPACTION_RASTER_BUCKETS_HISTOGRAM_DESCRIPTOR_INDEX];
    const uint numBucketsPacked = CLOD_COMPACTION_NUM_RASTER_BUCKETS;
    const bool appendToExisting = ((numBucketsPacked & 0x80000000u) != 0u);
    const uint numBuckets = (numBucketsPacked & 0x7FFFFFFFu);

    uint baseClusterOffset = 0u;
    if (appendToExisting)
    {
        StructuredBuffer<uint> appendBaseCounter = ResourceDescriptorHeap[CLOD_COMPACTION_APPEND_BASE_COUNTER_DESCRIPTOR_INDEX];
        baseClusterOffset = appendBaseCounter.Load(0);
    }

    if (linearizedID < clusterCount)
    {
        const uint sourceClusterIndex = CLodGetCompactionVisibleClusterReadIndex(linearizedID);
        CLodSortTelemetryAdd(CLOD_COMPACTION_TELEMETRY_DESCRIPTOR_INDEX, WG_COUNTER_RASTER_SORT_COMPACTION_INPUTS, 1u);
        bool shouldCompactCluster = true;
        if ((CLOD_COMPACTION_READ_MODE_FLAGS & CLOD_COMPACTION_READ_FLAG_SKIP_REYES_OWNED) != 0u &&
            CLodIsVisibleClusterOwnedByReyes(sourceClusterIndex, CLOD_COMPACTION_REYES_OWNERSHIP_BITSET_DESCRIPTOR_INDEX))
        {
            CLodSortTelemetryAdd(CLOD_COMPACTION_TELEMETRY_DESCRIPTOR_INDEX, WG_COUNTER_RASTER_SORT_COMPACTION_REYES_SKIPPED, 1u);
            shouldCompactCluster = false;
        }

        ByteAddressBuffer visibleClusters = ResourceDescriptorHeap[CLOD_COMPACTION_VISIBLE_CLUSTERS_BUFFER_DESCRIPTOR_INDEX];
        StructuredBuffer<uint2> visibleClusterTransformIndices =
            ResourceDescriptorHeap[CLOD_COMPACTION_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX];
        RWByteAddressBuffer compactedClusters = ResourceDescriptorHeap[CLOD_COMPACTION_COMPACTED_VISIBLE_CLUSTERS_DESCRIPTOR_INDEX];
        RWStructuredBuffer<uint2> compactedClusterTransformIndices =
            ResourceDescriptorHeap[CLOD_COMPACTION_COMPACTED_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX];
        StructuredBuffer<uint> offsets = ResourceDescriptorHeap[CLOD_COMPACTION_RASTER_BUCKETS_OFFSETS_DESCRIPTOR_INDEX];
        RWStructuredBuffer<uint> writeCursor = ResourceDescriptorHeap[CLOD_COMPACTION_RASTER_BUCKETS_WRITE_CURSOR_DESCRIPTOR_INDEX];
        const uint4 packedCluster = CLodLoadVisibleClusterPacked(visibleClusters, sourceClusterIndex);
        if (shouldCompactCluster && CLodVisibleClusterIsVoxel(packedCluster))
        {
            CLodSortTelemetryAdd(CLOD_COMPACTION_TELEMETRY_DESCRIPTOR_INDEX, WG_COUNTER_RASTER_SORT_COMPACTION_VOXEL_SKIPPED, 1u);
            shouldCompactCluster = false;
        }

        if (shouldCompactCluster)
        {
            const uint instanceID = CLodVisibleClusterInstanceID(packedCluster);
            ClodMeshTemplate meshInstance;
            uint bucketIndex = GetRasterBucketIndexFromInstance(
                instanceID, visibleClusterTransformIndices[sourceClusterIndex].y, meshInstance);
            shouldCompactCluster = bucketIndex < numBuckets;
            if (shouldCompactCluster)
            {
                uint localOffset = 0;
                InterlockedAdd(writeCursor[bucketIndex], 1, localOffset);

                const uint bucketBase = offsets[bucketIndex];
                const uint outputOffset = bucketBase + localOffset;
                const bool outputOffsetValid = outputOffset >= bucketBase;
                const uint dst = baseClusterOffset + outputOffset;
                const bool dstValid = outputOffsetValid && dst >= baseClusterOffset && dst < CLOD_COMPACTION_READ_CAPACITY;
                if (dstValid)
                {
                    CLodStoreVisibleClusterPackedWordsRW(compactedClusters, dst, packedCluster);
                    compactedClusterTransformIndices[dst] = visibleClusterTransformIndices[sourceClusterIndex];
                    if ((CLOD_COMPACTION_READ_MODE_FLAGS & CLOD_COMPACTION_READ_FLAG_BUILD_SW_DISPATCH) != 0u)
                    {
                        RWStructuredBuffer<CLodSoftwareRasterMapping> softwareRasterMapping =
                            ResourceDescriptorHeap[CLOD_COMPACTION_SORTED_TO_UNSORTED_MAPPING_DESCRIPTOR_INDEX];
                        CLodSoftwareRasterMapping mapping;
                        mapping.unsortedClusterIndex = sourceClusterIndex;
                        mapping.skinningInstanceSlot = ClodHostResolveSkinningSlot(
                            instanceID,
                            meshInstance.skinningInstanceSlot);
                        softwareRasterMapping[dst] = mapping;
                    }
                    else
                    {
                        RWStructuredBuffer<uint> sortedToUnsortedMapping =
                            ResourceDescriptorHeap[CLOD_COMPACTION_SORTED_TO_UNSORTED_MAPPING_DESCRIPTOR_INDEX];
                        sortedToUnsortedMapping[dst] = sourceClusterIndex;
                    }
                    CLodSortTelemetryAdd(CLOD_COMPACTION_TELEMETRY_DESCRIPTOR_INDEX, WG_COUNTER_RASTER_SORT_COMPACTION_TRIANGLE_EMITTED, 1u);
                }
            }
        }
    }

    if (linearizedID < numBuckets)
    {
        StructuredBuffer<uint> offsets = ResourceDescriptorHeap[CLOD_COMPACTION_RASTER_BUCKETS_OFFSETS_DESCRIPTOR_INDEX];
        RWStructuredBuffer<RasterizeClustersCommand> outArgs = ResourceDescriptorHeap[CLOD_COMPACTION_RASTER_BUCKETS_INDIRECT_ARGS_DESCRIPTOR_INDEX];

        const uint bucketOffset = offsets[linearizedID];
        const uint bucketBase = baseClusterOffset + bucketOffset;
        const uint availableCount = (bucketBase >= baseClusterOffset && bucketBase < CLOD_COMPACTION_READ_CAPACITY)
            ? (CLOD_COMPACTION_READ_CAPACITY - bucketBase)
            : 0u;
        const uint histogramCount = histogram[linearizedID];
        uint count = histogramCount < availableCount ? histogramCount : availableCount;

        RasterizeClustersCommand cmd = (RasterizeClustersCommand)0;
        if (count > 0)
        {
            const uint kMaxDim = 65535u;
            uint dispatchItemCount = count;
            if ((CLOD_COMPACTION_READ_MODE_FLAGS & CLOD_COMPACTION_READ_FLAG_BUILD_SW_DISPATCH) != 0u)
            {
                // The software raster PSO's SW_RASTER_CLUSTERS_PER_GROUP, which depends on its output kind.
                const uint clustersPerGroup = max(1u, (CLOD_COMPACTION_READ_MODE_FLAGS >> CLOD_COMPACTION_READ_SW_CLUSTERS_PER_GROUP_SHIFT) &
                    CLOD_COMPACTION_READ_SW_CLUSTERS_PER_GROUP_MASK);
                dispatchItemCount = (count + clustersPerGroup - 1u) / clustersPerGroup;
            }

            uint dispatchX = (uint) ceil(sqrt((float) dispatchItemCount));
            if (dispatchX > kMaxDim)
            {
                dispatchX = kMaxDim;
            }
            uint dispatchY = (dispatchItemCount + dispatchX - 1u) / dispatchX;
            if (dispatchY > kMaxDim)
            {
                dispatchY = kMaxDim;
            }

            cmd.baseClusterOffset = bucketBase; // base offset
            cmd.xDim = dispatchX;              // xDim for 2D linearization
            cmd.rasterBucketID = linearizedID;   // bucket index

            cmd.dispatchX = dispatchX;
            cmd.dispatchY = dispatchY;
            cmd.dispatchZ = 1;
            CLodSortTelemetryAdd(CLOD_COMPACTION_TELEMETRY_DESCRIPTOR_INDEX,
                WG_COUNTER_RASTER_ARGS_NONZERO_BUCKETS, 1u);
            CLodSortTelemetryAdd(CLOD_COMPACTION_TELEMETRY_DESCRIPTOR_INDEX,
                WG_COUNTER_RASTER_ARGS_DISPATCH_GROUPS, dispatchX * dispatchY);
        }
        outArgs[linearizedID] = cmd;
    }
}
