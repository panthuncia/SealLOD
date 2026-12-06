#ifndef VSM_PAGE_MANAGEMENT_HLSLI
#define VSM_PAGE_MANAGEMENT_HLSLI

// The virtual shadow map's page-management helpers and buffer layouts: shared by its kernels (VirtualShadows/vsmPageManagement.hlsl)
// and by the writers that feed page invalidation and completion (ClusterLOD/clodVsmWriter.hlsl).

#include "include/cbuffers.hlsli"
#include "include/clodVirtualShadowClipmap.hlsli"
#include "include/clodVirtualShadowDepth.hlsli"
#include "include/waveIntrinsicsHelpers.hlsli"
#include "PerPassRootConstants/clodVirtualShadowDeduplicatePredictedPagesRootConstants.h"
#include "PerPassRootConstants/clodVirtualShadowExpandPredictedPagesRootConstants.h"
#include "PerPassRootConstants/clodVirtualShadowInvalidateRootConstants.h"
#include "PerPassRootConstants/clodVirtualShadowMarkBlocksRootConstants.h"

struct CLodVirtualShadowInvalidationInput
{
    uint perMeshInstanceBufferIndex;
    uint flags;
    uint clipmapMask;
    uint pad1;
};

struct CLodVirtualShadowBoundsInvalidationInput
{
    float4 centerRadius;
    uint clipmapMask;
    uint providerLabel;
    uint2 pad;
};

struct CLodVirtualShadowPredictiveInvalidationCandidate
{
    float4 worldCenterAndRadius;
    uint shadowClipmapIndex;
    uint sourceGroupGlobalIndex;
    uint perMeshInstanceBufferIndex;
    uint observedFrameIndex;
};

struct CLodVirtualShadowPredictedRawPage
{
    uint sourceGroupGlobalIndex;
    uint physicalClipmapVirtualLow;
    uint virtualHighAndInstance;
    uint allocationGeneration;
    uint contentGeneration;
};

struct CLodVirtualShadowPredictedPage
{
    uint sourceGroupGlobalIndex;
    uint physicalClipmapVirtualLow;
    uint virtualHighAndInstance;
    uint allocationGeneration;
    uint contentGeneration;
};

uint CLodPredictedPhysicalPageIndex(CLodVirtualShadowPredictedRawPage page)
{
    return page.physicalClipmapVirtualLow & 0x3fffu;
}

// The slice: 5 bits here, the high 3 in virtualHighAndInstance bits 1-3 (the instance starts at bit 4).
uint CLodPredictedClipmapIndex(CLodVirtualShadowPredictedRawPage page)
{
    return ((page.physicalClipmapVirtualLow >> 14u) & 0x1fu) |
        (((page.virtualHighAndInstance >> 1u) & 0x7u) << 5u);
}

uint CLodPredictedVirtualAddress(CLodVirtualShadowPredictedRawPage page)
{
    return ((page.physicalClipmapVirtualLow >> 19u) & 0x1fffu) |
        ((page.virtualHighAndInstance & 1u) << 13u);
}

struct CLodVirtualShadowUpgradeInvalidationInput
{
    uint physicalPageIndex;
    uint allocationGeneration;
    uint contentGeneration;
    uint ownerClipmapIndex;
    uint ownerVirtualAddress;
    uint sourceGroupGlobalIndex;
    uint residencyGeneration;
    uint pad0;
};

static const uint kCLodVirtualShadowInvalidationFlagUsePreviousBounds = 0x1u;

static const uint kCLodVirtualShadowInvalidationFlagUseCurrentBounds = 0x2u;

static const uint kCLodVirtualShadowInvalidationStatsReasonPredictive = 0x1u;

static const uint kCLodVirtualShadowInvalidationStatsReasonCurrentBounds = 0x2u;

static const uint kCLodVirtualShadowInvalidationStatsReasonPreviousBounds = 0x4u;

static const uint kCLodVirtualShadowPredictiveCandidateCapacity = (1u << 16);

static const uint kCLodVirtualShadowPredictiveRawPageCapacity = (1u << 20);

static const uint kCLodVirtualShadowFallbackDependencyHashCapacity = (1u << 17);

static const uint kCLodVirtualShadowPredictedPageEntriesPerClipmap =
    kCLodVirtualShadowMaxPageTableResolution * kCLodVirtualShadowMaxPageTableResolution;

static const uint kCLodVirtualShadowPredictedPageListCapacity =
    (1u << 16);

static const uint kCLodVirtualShadowPredictedPageBitsetWordCount =
    (kCLodVirtualShadowPredictedPageListCapacity + 31u) / 32u;

groupshared uint gCLodVirtualShadowShouldClearPage;

groupshared uint gCLodVirtualShadowShouldClearDynamicPage;

groupshared uint gCLodVirtualShadowInitializeDynamicFromStatic;

groupshared uint gCLodVirtualShadowDynamicClipmapIndex;

groupshared float gCLodVirtualShadowCachedViewTranslationZ;

groupshared float gCLodVirtualShadowCurrentViewTranslationZ;

groupshared uint gCLodVirtualShadowShouldComposePage;

groupshared uint gCLodVirtualShadowMarkTileHasGeometry;

groupshared uint gCLodVirtualShadowMarkTileMinDepthBits;

groupshared uint gCLodVirtualShadowMarkTileMaxDepthBits;

float CLodMaxAxisScale_RowVector(float4x4 M)
{
    float3 ax = float3(M[0][0], M[0][1], M[0][2]);
    float3 ay = float3(M[1][0], M[1][1], M[1][2]);
    float3 az = float3(M[2][0], M[2][1], M[2][2]);
    return max(length(ax), max(length(ay), length(az)));
}

bool CLodVirtualShadowShouldClearWrappedPage(int2 wrappedPageCoords, int clearOffsetX, int clearOffsetY, uint pageTableResolution)
{
    const int resolution = (int)pageTableResolution;
    if (resolution <= 0)
    {
        return false;
    }

    return
        ((clearOffsetX > 0) && (wrappedPageCoords.x < clearOffsetX)) ||
        ((clearOffsetX < 0) && (wrappedPageCoords.x > resolution + (clearOffsetX - 1))) ||
        ((clearOffsetY > 0) && (wrappedPageCoords.y < clearOffsetY)) ||
        ((clearOffsetY < 0) && (wrappedPageCoords.y > resolution + (clearOffsetY - 1)));
}

uint CLodVirtualShadowUnwrapPageCoord(uint wrappedCoord, uint offset, uint pageTableResolution)
{
    const uint wrappedOffset = pageTableResolution > 0u ? (offset % pageTableResolution) : 0u;
    return pageTableResolution > 0u
        ? ((wrappedCoord + wrappedOffset) % pageTableResolution)
        : 0u;
}

uint2 CLodVirtualShadowUnwrappedPageCoords(
    uint2 wrappedPageCoords,
    CLodVirtualShadowClipmapInfo clipmapInfo)
{
    return uint2(
        CLodVirtualShadowUnwrapPageCoord(wrappedPageCoords.x, clipmapInfo.pageOffsetX, clipmapInfo.pageTableResolution),
        CLodVirtualShadowUnwrapPageCoord(wrappedPageCoords.y, clipmapInfo.pageOffsetY, clipmapInfo.pageTableResolution));
}

#define CLOD_VSM_STATS_INCREMENT(field, clipmapIndex) \
    switch (clipmapIndex) \
    { \
    case 0u: InterlockedAdd(statsBuffer[0].field[0], 1u); break; \
    case 1u: InterlockedAdd(statsBuffer[0].field[1], 1u); break; \
    case 2u: InterlockedAdd(statsBuffer[0].field[2], 1u); break; \
    case 3u: InterlockedAdd(statsBuffer[0].field[3], 1u); break; \
    case 4u: InterlockedAdd(statsBuffer[0].field[4], 1u); break; \
    case 5u: InterlockedAdd(statsBuffer[0].field[5], 1u); break; \
    case 6u: InterlockedAdd(statsBuffer[0].field[6], 1u); break; \
    case 7u: InterlockedAdd(statsBuffer[0].field[7], 1u); break; \
    case 8u: InterlockedAdd(statsBuffer[0].field[8], 1u); break; \
    case 9u: InterlockedAdd(statsBuffer[0].field[9], 1u); break; \
    case 10u: InterlockedAdd(statsBuffer[0].field[10], 1u); break; \
    case 11u: InterlockedAdd(statsBuffer[0].field[11], 1u); break; \
    case 12u: InterlockedAdd(statsBuffer[0].field[12], 1u); break; \
    case 13u: InterlockedAdd(statsBuffer[0].field[13], 1u); break; \
    case 14u: InterlockedAdd(statsBuffer[0].field[14], 1u); break; \
    case 15u: InterlockedAdd(statsBuffer[0].field[15], 1u); break; \
    default: break; \
    }

void CLodVirtualShadowStatsIncrementSelected(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(selectedPixels, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementProjectionRejected(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(projectionRejectedPixels, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementRequestedPages(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(requestedPages, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementNonZero(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(nonZeroPageTableEntries, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementPreAllocateNonZero(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(preAllocateNonZeroPageTableEntries, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementAllocated(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    switch (clipmapIndex)
    {
    case 0u: InterlockedAdd(statsBuffer[0].allocatedPageTableEntries[0], 1u); break;
    case 1u: InterlockedAdd(statsBuffer[0].allocatedPageTableEntries[1], 1u); break;
    case 2u: InterlockedAdd(statsBuffer[0].allocatedPageTableEntries[2], 1u); break;
    case 3u: InterlockedAdd(statsBuffer[0].allocatedPageTableEntries[3], 1u); break;
    case 4u: InterlockedAdd(statsBuffer[0].allocatedPageTableEntries[4], 1u); break;
    case 5u: InterlockedAdd(statsBuffer[0].allocatedPageTableEntries[5], 1u); break;
    }
}

void CLodVirtualShadowWaveReserveRequestSlot(
    RWStructuredBuffer<uint> allocationCountBuffer,
    uint capacity,
    bool contributes,
    out uint slot,
    out bool valid)
{
    slot = 0u;
    valid = false;

    const uint4 mask = WaveActiveBallot(contributes);
    const uint count = CountBits128(mask);
    if (count == 0u || !contributes)
    {
        return;
    }

    const uint leaderLane = WaveFirstLaneFromMask(mask);
    const uint laneRank = GetLaneRankInGroup(mask, WaveGetLaneIndex());

    uint baseSlot = 0u;
    if (WaveGetLaneIndex() == leaderLane)
    {
        InterlockedAdd(allocationCountBuffer[0], count, baseSlot);
    }
    baseSlot = WaveReadLaneAt(baseSlot, leaderLane);

    slot = baseSlot + laneRank;
    valid = slot < capacity;
}

void CLodVirtualShadowWaveReservePageListSlot(
    RWStructuredBuffer<uint4> pageListHeader,
    uint componentIndex,
    uint capacity,
    bool contributes,
    out uint slot,
    out bool valid)
{
    slot = 0u;
    valid = false;

    const uint4 mask = WaveActiveBallot(contributes);
    const uint count = CountBits128(mask);
    if (count == 0u || !contributes)
    {
        return;
    }

    const uint leaderLane = WaveFirstLaneFromMask(mask);
    const uint laneRank = GetLaneRankInGroup(mask, WaveGetLaneIndex());

    uint baseSlot = 0u;
    if (WaveGetLaneIndex() == leaderLane)
    {
        switch (componentIndex)
        {
        case 0u:
            InterlockedAdd(pageListHeader[0].x, count, baseSlot);
            break;
        case 1u:
            InterlockedAdd(pageListHeader[0].y, count, baseSlot);
            break;
        default:
            break;
        }
    }
    baseSlot = WaveReadLaneAt(baseSlot, leaderLane);

    slot = baseSlot + laneRank;
    valid = slot < capacity;
}

void CLodVirtualShadowStatsIncrementDirty(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(dirtyPageTableEntries, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementPreAllocateDirty(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(preAllocateDirtyPageTableEntries, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementClearedUnwrittenDirty(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(clearedUnwrittenDirtyPages, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementVisited(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(visitedPageTableEntries, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementVisitedDirty(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(visitedDirtyPageTableEntries, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementPredictiveInvalidated(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(predictiveInvalidatedPageTableEntries, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementInvalidatedCurrentBounds(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(invalidatedCurrentBoundsPageTableEntries, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementInvalidatedPreviousBounds(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(invalidatedPreviousBoundsPageTableEntries, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementInvalidatedByReason(
    RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer,
    uint clipmapIndex,
    uint reasonFlags)
{
    if ((reasonFlags & kCLodVirtualShadowInvalidationStatsReasonPredictive) != 0u)
    {
        CLodVirtualShadowStatsIncrementPredictiveInvalidated(statsBuffer, clipmapIndex);
    }
    if ((reasonFlags & kCLodVirtualShadowInvalidationStatsReasonCurrentBounds) != 0u)
    {
        CLodVirtualShadowStatsIncrementInvalidatedCurrentBounds(statsBuffer, clipmapIndex);
    }
    if ((reasonFlags & kCLodVirtualShadowInvalidationStatsReasonPreviousBounds) != 0u)
    {
        CLodVirtualShadowStatsIncrementInvalidatedPreviousBounds(statsBuffer, clipmapIndex);
    }
}

float3 CLodProjectWorldToShadowProjected(float3 positionWS, row_major matrix shadowViewProjection);

void CLodVirtualShadowStatsIncrementSetupWrappedClear(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(setupWrappedClearedPageTableEntries, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementSetupStaleDirtyClear(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(setupStaleDirtyClearedPageTableEntries, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementMarkResidentCleanHit(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(markResidentCleanHits, clipmapIndex);
}

void CLodVirtualShadowStatsIncrementMarkResidentDirtyHit(RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer, uint clipmapIndex)
{
    CLOD_VSM_STATS_INCREMENT(markResidentDirtyHits, clipmapIndex);
}

float CLodVirtualShadowAllocationPercentage(CLodVirtualShadowStats previousStats, uint physicalPageCount)
{
    const float safePhysicalPageCount = max((float)physicalPageCount, 1.0f);
    const float requestCount = (float)previousStats.allocationRequestCount;
    return requestCount / safePhysicalPageCount;
}

float CLodVirtualShadowPressureFeedbackLodBias(float allocationPercentage, float autoLodBiasScale)
{
    const float positiveScale = max(autoLodBiasScale, 0.0f);
    if (positiveScale <= 0.0f)
    {
        return 0.0f;
    }

    const float targetAllocationPercentage = 0.8f;
    const float allocationRatio = max(allocationPercentage / targetAllocationPercentage, 0.0001f);
    return min(max(log2(allocationRatio), 0.0f) * positiveScale, 8.0f);
}

float CLodVirtualShadowSmoothPressureLodBias(
    float previousSmoothedPressureLodBias,
    float targetPressureLodBias,
    float allocationPercentage,
    uint markRequestOverflowCount,
    uint framesSinceOverBudget)
{
    const float previousBias = max(previousSmoothedPressureLodBias, 0.0f);
    const float targetBias = max(targetPressureLodBias, 0.0f);
    const float delta = targetBias - previousBias;
    const float deadZone = 0.02f;
    if (abs(delta) <= deadZone)
    {
        return previousBias;
    }

    const float targetAllocationPercentage = 0.8f;
    const float recoveryAllocationPercentage = 0.5f;
    const float hardPressureAllocationPercentage = 1.0f;
    const float rampUpAlpha = 0.6f;
    const float rampDownAlpha = 0.02f;
    const uint rampDownHoldFrames = 32u;
    const bool overflowed = markRequestOverflowCount > 0u;
    const bool hardPressured = allocationPercentage >= hardPressureAllocationPercentage;
    const bool overBudget = overflowed || allocationPercentage >= targetAllocationPercentage;
    const bool recoverySafe = !overflowed && allocationPercentage <= recoveryAllocationPercentage;

    if (targetBias > previousBias || hardPressured)
    {
        return clamp(lerp(previousBias, targetBias, rampUpAlpha), 0.0f, 8.0f);
    }

    if (overBudget || !recoverySafe || framesSinceOverBudget < rampDownHoldFrames)
    {
        return previousBias;
    }

    return clamp(lerp(previousBias, targetBias, rampDownAlpha), 0.0f, 8.0f);
}

#undef CLOD_VSM_STATS_INCREMENT

float3 CLodWorldSpaceFromScreenUv(float2 screenUv, float linearDepth, CLodVirtualShadowMainCameraInfo camera)
{
    const float2 ndc = float2(screenUv.x * 2.0f - 1.0f, (1.0f - screenUv.y) * 2.0f - 1.0f);
    const float4 clipPos = float4(ndc, 1.0f, 1.0f);
    const float4 viewPosH = mul(clipPos, camera.projectionInverse);
    const float3 positionVS = viewPosH.xyz * linearDepth;
    return mul(float4(positionVS, 1.0f), camera.viewInverse).xyz;
}

float3 CLodProjectWorldToShadowProjected(float3 positionWS, row_major matrix shadowViewProjection)
{
    const float4 shadowClip = mul(float4(positionWS, 1.0f), shadowViewProjection);
    const float safeW = max(abs(shadowClip.w), 1.0e-6f);
    return shadowClip.xyz / safeW;
}

float4 CLodDirectionalShadowPageViewRow(CLodVirtualShadowCompactShadowCameraInfo shadowCamera)
{
    return float4(
        shadowCamera.view[3][0],
        shadowCamera.view[3][1],
        shadowCamera.view[3][2],
        shadowCamera.view[3][3]);
}

void CLodMarkVirtualShadowWrappedPage(
    uint2 wrappedPageCoords,
    uint clipmapIndex,
    uint pageTableResolution,
    uint maxRequestCount,
    uint activeClipmapCount,
    uint absolutePageTag,
    RWStructuredBuffer<uint4> allocationRequests,
    RWStructuredBuffer<uint> allocationCountBuffer,
    RWTexture2DArray<uint> pageTable,
    RWStructuredBuffer<uint> dirtyFlags,
    RWStructuredBuffer<float4> directionalPageViewInfo,
    RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer)
{
    const uint3 pageCoords = uint3(wrappedPageCoords, clipmapIndex);
    const uint virtualAddress = wrappedPageCoords.y * pageTableResolution + wrappedPageCoords.x;

    const uint currentPageState = pageTable[pageCoords];
    if ((currentPageState & kCLodVirtualShadowAllocatedMask) != 0u)
    {
        const uint physicalPageIndex =
            currentPageState &
            kCLodVirtualShadowPhysicalPageIndexMask;
        const uint cachedAbsolutePageTag =
            asuint(directionalPageViewInfo[physicalPageIndex].w);
        const bool absolutePageChanged =
            cachedAbsolutePageTag != absolutePageTag;
        uint ignoredVisited = 0u;
        InterlockedOr(
            pageTable[pageCoords],
            kCLodVirtualShadowVisitedMask |
                (absolutePageChanged ? kCLodVirtualShadowDirtyMask : 0u),
            ignoredVisited);
        if (absolutePageChanged)
        {
            // This wrapped table coordinate now represents a different
            // absolute clipmap page. Never expose the previous contents under
            // the new semantic tag while the rerender is budget-deferred.
            uint ignoredValid = 0u;
            InterlockedAnd(
                pageTable[pageCoords],
                ~kCLodVirtualShadowContentValidMask,
                ignoredValid);
            InterlockedOr(
                dirtyFlags[physicalPageIndex >> 5u],
                1u << (physicalPageIndex & 31u));
            InterlockedAdd(
                statsBuffer[0].markResidentTagMismatchCount,
                1u);
            CLodVirtualShadowStatsIncrementMarkResidentDirtyHit(
                statsBuffer,
                clipmapIndex);
        }
        else if ((currentPageState & kCLodVirtualShadowDirtyMask) != 0u)
        {
            CLodVirtualShadowStatsIncrementMarkResidentDirtyHit(statsBuffer, clipmapIndex);
            InterlockedOr(dirtyFlags[physicalPageIndex >> 5u], 1u << (physicalPageIndex & 31u));
        }
        else
        {
            CLodVirtualShadowStatsIncrementMarkResidentCleanHit(statsBuffer, clipmapIndex);
        }
        return;
    }

    if ((currentPageState & kCLodVirtualShadowDirtyMask) != 0u)
    {
        uint ignoredVisited = 0u;
        InterlockedOr(pageTable[pageCoords], kCLodVirtualShadowVisitedMask, ignoredVisited);
        return;
    }

    uint previousPageState = 0u;
    InterlockedOr(pageTable[pageCoords], kCLodVirtualShadowDirtyMask | kCLodVirtualShadowVisitedMask, previousPageState);
    if ((previousPageState & kCLodVirtualShadowAllocatedMask) != 0u)
    {
        const uint physicalPageIndex = previousPageState & kCLodVirtualShadowPhysicalPageIndexMask;
        InterlockedOr(dirtyFlags[physicalPageIndex >> 5u], 1u << (physicalPageIndex & 31u));
        return;
    }

    if ((previousPageState & kCLodVirtualShadowDirtyMask) != 0u)
    {
        return;
    }

    uint requestIndex = 0u;
    bool requestIndexValid = false;
    CLodVirtualShadowWaveReserveRequestSlot(
        allocationCountBuffer,
        maxRequestCount,
        true,
        requestIndex,
        requestIndexValid);

    const bool requestOverflowed = !requestIndexValid;
    const uint4 overflowMask = WaveActiveBallot(requestOverflowed);
    const uint overflowCount = CountBits128(overflowMask);
    if (overflowCount > 0u)
    {
        const uint overflowLeader = WaveFirstLaneFromMask(overflowMask);
        if (WaveGetLaneIndex() == overflowLeader)
        {
            InterlockedAdd(statsBuffer[0].markRequestOverflowCount, overflowCount);
        }
    }

    if (requestOverflowed)
    {
        uint ignored = 0u;
        InterlockedAnd(pageTable[pageCoords], ~(kCLodVirtualShadowDirtyMask | kCLodVirtualShadowVisitedMask), ignored);
        return;
    }

    allocationRequests[requestIndex] = uint4(
        virtualAddress,
        clipmapIndex,
        activeClipmapCount - clipmapIndex,
        absolutePageTag);
    CLodVirtualShadowStatsIncrementRequestedPages(statsBuffer, clipmapIndex);
}

bool CLodInvalidateVirtualShadowWrappedPage(
    uint2 wrappedPageCoords,
    uint clipmapIndex,
    uint pageTableResolution,
    uint frameIndex,
    float4 directionalPageViewRow,
    RWTexture2DArray<uint> pageTable,
    RWStructuredBuffer<uint> dirtyFlags,
    RWStructuredBuffer<uint4> pageMetadata,
    RWStructuredBuffer<float4> directionalPageViewInfo,
    RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer,
    uint reasonFlags)
{
    (void)frameIndex;
    (void)directionalPageViewRow;
    (void)dirtyFlags;

    const uint3 pageCoords = uint3(wrappedPageCoords, clipmapIndex);
    uint previousPageState = 0u;
    InterlockedAnd(pageTable[pageCoords], 0u, previousPageState);
    if ((previousPageState & kCLodVirtualShadowAllocatedMask) == 0u)
    {
        return false;
    }

    const uint physicalPageIndex = previousPageState & kCLodVirtualShadowPhysicalPageIndexMask;
    const uint allocationGeneration =
        CLodVirtualShadowPhysicalPageAllocationGeneration(pageMetadata[physicalPageIndex].z);
    pageMetadata[physicalPageIndex] = uint4(
        0u,
        0u,
        CLodVirtualShadowPhysicalPageMetadataFlags(allocationGeneration, false),
        0u);
    directionalPageViewInfo[physicalPageIndex] = 0.0f.xxxx;
    CLodVirtualShadowStatsIncrementInvalidatedByReason(statsBuffer, clipmapIndex, reasonFlags);
    return true;
}

bool CLodProjectSphereToShadowUvBounds(float3 centerWS, float radiusWS, CLodVirtualShadowCompactShadowCameraInfo shadowCamera, out float2 uvMin, out float2 uvMax)
{
    float2 ndcMin = 1.0e30f.xx;
    float2 ndcMax = -1.0e30f.xx;
    [unroll]
    for (uint cornerIndex = 0u; cornerIndex < 8u; ++cornerIndex)
    {
        const float3 cornerOffset = float3(
            (cornerIndex & 1u) != 0u ? radiusWS : -radiusWS,
            (cornerIndex & 2u) != 0u ? radiusWS : -radiusWS,
            (cornerIndex & 4u) != 0u ? radiusWS : -radiusWS);
        const float4 clipCorner =
            mul(float4(centerWS + cornerOffset, 1.0f), shadowCamera.viewProjection);
        const float2 ndcCorner = CLodVirtualShadowCompactCameraIsOrtho(shadowCamera)
            ? clipCorner.xy
            : clipCorner.xy / max(abs(clipCorner.w), 1.0e-6f);
        ndcMin = min(ndcMin, ndcCorner);
        ndcMax = max(ndcMax, ndcCorner);
    }

    if (ndcMax.x < -1.0f || ndcMin.x > 1.0f ||
        ndcMax.y < -1.0f || ndcMin.y > 1.0f)
    {
        uvMin = 0.0f.xx;
        uvMax = 0.0f.xx;
        return false;
    }

    ndcMin = clamp(ndcMin, -1.0f.xx, 1.0f.xx);
    ndcMax = clamp(ndcMax, -1.0f.xx, 1.0f.xx);
    uvMin = float2(ndcMin.x * 0.5f + 0.5f, 1.0f - (ndcMax.y * 0.5f + 0.5f));
    uvMax = float2(ndcMax.x * 0.5f + 0.5f, 1.0f - (ndcMin.y * 0.5f + 0.5f));
    return true;
}

uint CLodVirtualShadowWrappedVirtualAddress(uint2 wrappedPageCoords, uint pageTableResolution)
{
    return wrappedPageCoords.x + wrappedPageCoords.y * pageTableResolution;
}

void CLodAppendVirtualShadowPredictedRawPage(
    uint2 wrappedPageCoords,
    CLodVirtualShadowClipmapInfo clipmapInfo,
    uint sourceGroupGlobalIndex,
    uint perMeshInstanceBufferIndex,
    uint pageEntry,
    uint4 pageMeta,
    RWStructuredBuffer<CLodVirtualShadowPredictedRawPage> rawPages,
    RWStructuredBuffer<uint> rawPageCount)
{
    uint rawPageIndex = 0u;
    InterlockedAdd(rawPageCount[0], 1u, rawPageIndex);
    if (rawPageIndex < kCLodVirtualShadowPredictiveRawPageCapacity)
    {
        CLodVirtualShadowPredictedRawPage rawPage;
        rawPage.sourceGroupGlobalIndex = sourceGroupGlobalIndex;
        const uint physicalPageIndex =
            pageEntry & kCLodVirtualShadowPhysicalPageIndexMask;
        const uint clipmapIndex = clipmapInfo.pageTableLayer;
        const uint virtualAddress =
            CLodVirtualShadowWrappedVirtualAddress(
                wrappedPageCoords,
                clipmapInfo.pageTableResolution);
        rawPage.physicalClipmapVirtualLow =
            (physicalPageIndex & 0x3fffu) |
            ((clipmapIndex & 0x1fu) << 14u) |
            ((virtualAddress & 0x1fffu) << 19u);
        rawPage.virtualHighAndInstance =
            ((virtualAddress >> 13u) & 1u) |
            (((clipmapIndex >> 5u) & 0x7u) << 1u) |
            (perMeshInstanceBufferIndex << 4u);
        rawPage.allocationGeneration =
            CLodVirtualShadowPhysicalPageAllocationGeneration(pageMeta.z);
        rawPage.contentGeneration = pageMeta.y;
        rawPages[rawPageIndex] = rawPage;
    }
}

uint CLodVirtualShadowPredictedPageKey(CLodVirtualShadowPredictedRawPage rawPage)
{
    return CLodPredictedClipmapIndex(rawPage) *
        kCLodVirtualShadowPredictedPageEntriesPerClipmap +
        CLodPredictedVirtualAddress(rawPage);
}

// A sphere's uv bounds in a local light face, false when the face cannot see it. Bounds that reach behind the face's
// near plane cover the whole face.
bool CLodProjectSphereToLocalFaceUvBounds(
    float3 centerWS,
    float radiusWS,
    CLodVirtualShadowCompactShadowCameraInfo faceCamera,
    out float2 uvMin,
    out float2 uvMax)
{
    uvMin = 0.0f.xx;
    uvMax = 1.0f.xx;
    float2 ndcMin = 1.0e30f.xx;
    float2 ndcMax = -1.0e30f.xx;
    [unroll]
    for (uint cornerIndex = 0u; cornerIndex < 8u; ++cornerIndex)
    {
        const float3 cornerOffset = float3(
            (cornerIndex & 1u) != 0u ? radiusWS : -radiusWS,
            (cornerIndex & 2u) != 0u ? radiusWS : -radiusWS,
            (cornerIndex & 4u) != 0u ? radiusWS : -radiusWS);
        const float4 clip = mul(float4(centerWS + cornerOffset, 1.0f), faceCamera.viewProjection);
        if (clip.w <= 1.0e-6f || clip.z < 0.0f)
        {
            return true;
        }
        ndcMin = min(ndcMin, clip.xy / clip.w);
        ndcMax = max(ndcMax, clip.xy / clip.w);
    }
    if (ndcMax.x < -1.0f || ndcMin.x > 1.0f || ndcMax.y < -1.0f || ndcMin.y > 1.0f)
    {
        return false;
    }
    ndcMin = clamp(ndcMin, -1.0f.xx, 1.0f.xx);
    ndcMax = clamp(ndcMax, -1.0f.xx, 1.0f.xx);
    uvMin = float2(ndcMin.x * 0.5f + 0.5f, 0.5f - ndcMax.y * 0.5f);
    uvMax = float2(ndcMax.x * 0.5f + 0.5f, 0.5f - ndcMin.y * 0.5f);
    return true;
}

// Invalidates the pages a sphere touches in every mip of every local light face within the light's range.
void CLodInvalidateLocalFacesSphere(
    float3 centerWS,
    float radiusWS,
    uint localFaceCount,
    uint frameIndex,
    uint reasonFlags,
    StructuredBuffer<CLodVirtualShadowCompactShadowCameraInfo> shadowCameras,
    StructuredBuffer<CLodVirtualShadowClipmapInfo> clipmapInfos,
    RWTexture2DArray<uint> pageTable,
    RWStructuredBuffer<uint> dirtyFlags,
    RWStructuredBuffer<uint4> pageMetadata,
    RWStructuredBuffer<float4> directionalPageViewInfo,
    RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer)
{
    [loop]
    for (uint face = 0u; face < min(localFaceCount, kCLodVirtualShadowMaxLocalFaceCount); ++face)
    {
        const uint slice = kCLodVirtualShadowFirstLocalSlice + face * kCLodVirtualShadowLocalSlicesPerFace;
        const CLodVirtualShadowClipmapInfo info = clipmapInfos[slice];
        if (!CLodVirtualShadowClipmapIsValid(info) || !CLodVirtualShadowClipmapIsLocal(info))
        {
            continue;
        }
        const float3 lightPosition = float3(info.worldOriginX, info.worldOriginY, info.worldOriginZ);
        if (distance(centerWS, lightPosition) > info.depthNear + info.depthRange + radiusWS)
        {
            continue;
        }
        float2 uvMin;
        float2 uvMax;
        if (!CLodProjectSphereToLocalFaceUvBounds(centerWS, radiusWS, shadowCameras[slice], uvMin, uvMax))
        {
            continue;
        }
        [loop]
        for (uint mip = 0u; mip < kCLodVirtualShadowLocalMipCount; ++mip)
        {
            const uint pages = CLodVirtualShadowLocalMipPagesPerAxis(mip);
            const uint2 origin = CLodVirtualShadowLocalMipPageOrigin(mip);
            const uint2 pageMin = origin + min((uint2)(saturate(uvMin) * (float)pages), (pages - 1u).xx);
            const uint2 pageMax = origin + min((uint2)(saturate(uvMax) * (float)pages), (pages - 1u).xx);
            const uint layer = slice + CLodVirtualShadowLocalMipSliceOffset(mip);
            [loop]
            for (uint pageY = pageMin.y; pageY <= pageMax.y; ++pageY)
            {
                [loop]
                for (uint pageX = pageMin.x; pageX <= pageMax.x; ++pageX)
                {
                    CLodInvalidateVirtualShadowWrappedPage(
                        uint2(pageX, pageY),
                        layer,
                        kCLodVirtualShadowMaxPageTableResolution,
                        frameIndex,
                        0.0f.xxxx,
                        pageTable,
                        dirtyFlags,
                        pageMetadata,
                        directionalPageViewInfo,
                        statsBuffer,
                        reasonFlags);
                }
            }
        }
    }
}

void CLodInvalidateVirtualShadowSphere(
    float3 centerWS,
    float radiusWS,
    uint clipmapCount,
    uint clipmapMask,
    uint frameIndex,
    uint reasonFlags,
    StructuredBuffer<CLodVirtualShadowCompactShadowCameraInfo> shadowCameras,
    StructuredBuffer<CLodVirtualShadowClipmapInfo> clipmapInfos,
    RWTexture2DArray<uint> pageTable,
    RWStructuredBuffer<uint> dirtyFlags,
    RWStructuredBuffer<uint4> pageMetadata,
    RWStructuredBuffer<float4> directionalPageViewInfo,
    RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer)
{
    [loop]
    for (uint clipmapIndex = 0u; clipmapIndex < clipmapCount; ++clipmapIndex)
    {
        if ((clipmapMask & (1u << clipmapIndex)) == 0u)
        {
            continue;
        }
        const CLodVirtualShadowClipmapInfo clipmapInfo = clipmapInfos[clipmapIndex];
        if (!CLodVirtualShadowClipmapIsValid(clipmapInfo))
        {
            continue;
        }

        const CLodVirtualShadowCompactShadowCameraInfo shadowCamera = shadowCameras[clipmapIndex];
        float2 uvMin;
        float2 uvMax;
        if (!CLodProjectSphereToShadowUvBounds(centerWS, radiusWS, shadowCamera, uvMin, uvMax))
        {
            continue;
        }

        const uint2 logicalPageMin = CLodVirtualShadowVirtualPageCoordsFromUv(uvMin, clipmapInfo);
        const uint2 logicalPageMax = CLodVirtualShadowVirtualPageCoordsFromUv(uvMax, clipmapInfo);
        const uint2 pageMin = CLodVirtualShadowWrappedPageCoords(logicalPageMin, clipmapInfo);
        const uint2 pageMax = CLodVirtualShadowWrappedPageCoords(logicalPageMax, clipmapInfo);
        const float4 directionalPageViewRow = CLodDirectionalShadowPageViewRow(shadowCamera);

        const bool wrapsX = pageMin.x > pageMax.x;
        const bool wrapsY = pageMin.y > pageMax.y;
        const uint segmentCountX = wrapsX ? 2u : 1u;
        const uint segmentCountY = wrapsY ? 2u : 1u;

        [loop]
        for (uint segmentY = 0u; segmentY < segmentCountY; ++segmentY)
        {
            const uint yStart = (segmentY == 0u) ? pageMin.y : 0u;
            const uint yEnd = (!wrapsY || segmentY == 0u) ? pageMax.y : (CLOD_VIRTUAL_SHADOW_INVALIDATE_PAGE_TABLE_RESOLUTION - 1u);

            [loop]
            for (uint segmentX = 0u; segmentX < segmentCountX; ++segmentX)
            {
                const uint xStart = (segmentX == 0u) ? pageMin.x : 0u;
                const uint xEnd = (!wrapsX || segmentX == 0u) ? pageMax.x : (CLOD_VIRTUAL_SHADOW_INVALIDATE_PAGE_TABLE_RESOLUTION - 1u);

                [loop]
                for (uint pageY = yStart; pageY <= yEnd; ++pageY)
                {
                    [loop]
                    for (uint pageX = xStart; pageX <= xEnd; ++pageX)
                    {
                        CLodInvalidateVirtualShadowWrappedPage(
                            uint2(pageX, pageY),
                            clipmapInfo.pageTableLayer,
                            clipmapInfo.pageTableResolution,
                            frameIndex,
                            directionalPageViewRow,
                            pageTable,
                            dirtyFlags,
                            pageMetadata,
                            directionalPageViewInfo,
                            statsBuffer,
                            reasonFlags);
                    }
                }
            }
        }
    }

    CLodInvalidateLocalFacesSphere(
        centerWS,
        radiusWS,
        CLOD_VIRTUAL_SHADOW_INVALIDATE_LOCAL_FACE_COUNT,
        frameIndex,
        reasonFlags,
        shadowCameras,
        clipmapInfos,
        pageTable,
        dirtyFlags,
        pageMetadata,
        directionalPageViewInfo,
        statsBuffer);
}

void CLodVirtualShadowQueueFallbackDependencyRetry(
    CLodVirtualShadowPredictedRawPage rawPage,
    RWTexture2DArray<uint> pageTable,
    RWStructuredBuffer<uint4> pageMetadata,
    RWStructuredBuffer<uint> dirtyFlags,
    RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer)
{
    const uint physicalPageIndex = CLodPredictedPhysicalPageIndex(rawPage);
    const uint virtualAddress = CLodPredictedVirtualAddress(rawPage);
    const uint clipmapIndex = CLodPredictedClipmapIndex(rawPage);
    if (physicalPageIndex >=
        CLOD_VIRTUAL_SHADOW_DEDUPLICATE_PHYSICAL_PAGE_COUNT)
    {
        return;
    }
    const uint2 pageCoords = uint2(
        virtualAddress % kCLodVirtualShadowMaxPageTableResolution,
        virtualAddress / kCLodVirtualShadowMaxPageTableResolution);
    const uint3 tableCoords = uint3(pageCoords, clipmapIndex);
    const uint pageEntry = pageTable[tableCoords];
    const uint4 meta = pageMetadata[physicalPageIndex];
    if ((pageEntry & (kCLodVirtualShadowAllocatedMask |
            kCLodVirtualShadowContentValidMask |
            kCLodVirtualShadowRerenderedThisFrameMask)) !=
            (kCLodVirtualShadowAllocatedMask |
                kCLodVirtualShadowContentValidMask |
                kCLodVirtualShadowRerenderedThisFrameMask) ||
        (pageEntry & kCLodVirtualShadowPhysicalPageIndexMask) !=
            physicalPageIndex ||
        meta.x != virtualAddress ||
        meta.w != clipmapIndex ||
        CLodVirtualShadowPhysicalPageAllocationGeneration(meta.z) !=
            rawPage.allocationGeneration ||
        meta.y != rawPage.contentGeneration)
    {
        return;
    }

    uint ignored = 0u;
    InterlockedOr(
        pageTable[tableCoords],
        kCLodVirtualShadowDirtyMask,
        ignored);
    InterlockedOr(
        dirtyFlags[physicalPageIndex >> 5u],
        1u << (physicalPageIndex & 31u));
    InterlockedAdd(statsBuffer[0].invalidUpgradeDependencyCount, 1u);
}

uint CLodVirtualShadowLoadOptionalCounter(uint descriptorIndex)
{
    if (descriptorIndex == 0xFFFFFFFFu)
    {
        return 0u;
    }
    StructuredBuffer<uint> counter = ResourceDescriptorHeap[descriptorIndex];
    return counter[0];
}

// Whether every caster that could reach an admitted page was rasterized this frame: no culling queue or buffer dropped
// a record, no needed page was missing, no raster pass failed to load a cluster or dropped a block record, and no
// Reyes queue overflowed. Then an admitted page that received no depth has nothing between the light and its depth
// range there, and is complete as it is: cleared. Otherwise it stays dirty and is admitted again.
bool CLodVirtualShadowFrameShadowWorkComplete(CLodVirtualShadowStats stats)
{
    StructuredBuffer<uint> writersIncomplete =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_WRITERS_INCOMPLETE_DESCRIPTOR_INDEX];
    return writersIncomplete[0] == 0u &&
        stats.rasterWorkDroppedCount == 0u &&
        stats.blockExpandedDroppedRecordCount == 0u;
}

groupshared CLodVirtualShadowPredictiveInvalidationCandidate
    gCLodVirtualShadowExpansionCandidate;

groupshared CLodVirtualShadowClipmapInfo
    gCLodVirtualShadowExpansionClipmapInfo;

groupshared uint2 gCLodVirtualShadowExpansionPageMin;

groupshared uint2 gCLodVirtualShadowExpansionPageExtent;

groupshared uint gCLodVirtualShadowExpansionValid;

// A local face candidate's face uv bounds (min.xy, max.xy).
groupshared float4 gCLodVirtualShadowExpansionLocalUv;

// Captures the pages of one page rectangle rendered this frame while a candidate's coarse group stood in for its finer
// ones, so the finer group's arrival rerenders them. The group's 64 threads share the rectangle.
void CLodVirtualShadowExpandCandidatePageRect(
    CLodVirtualShadowPredictiveInvalidationCandidate candidate,
    CLodVirtualShadowClipmapInfo clipmapInfo,
    uint2 pageMin,
    uint2 pageExtent,
    uint groupThreadId,
    RWTexture2DArray<uint> pageTable,
    RWStructuredBuffer<uint4> pageMetadata,
    RWStructuredBuffer<CLodVirtualShadowPredictedRawPage> rawPages,
    RWStructuredBuffer<uint> rawPageCount)
{
    const uint pageCount = pageExtent.x * pageExtent.y;
    for (uint pageOffset = groupThreadId;
         pageOffset < pageCount;
         pageOffset += 64u)
    {
        const uint pageOffsetY = pageOffset / pageExtent.x;
        const uint pageOffsetX =
            pageOffset - pageOffsetY * pageExtent.x;
        uint pageX = pageMin.x + pageOffsetX;
        uint pageY = pageMin.y + pageOffsetY;
        pageX -= pageX >= clipmapInfo.pageTableResolution
            ? clipmapInfo.pageTableResolution
            : 0u;
        pageY -= pageY >= clipmapInfo.pageTableResolution
            ? clipmapInfo.pageTableResolution
            : 0u;

        const uint2 wrappedPageCoords = uint2(pageX, pageY);
        const uint3 pageCoords = uint3(
            wrappedPageCoords,
            clipmapInfo.pageTableLayer);
        const uint pageEntry = pageTable[pageCoords];
        if ((pageEntry & (kCLodVirtualShadowAllocatedMask |
                kCLodVirtualShadowContentValidMask |
                kCLodVirtualShadowRerenderedThisFrameMask)) !=
            (kCLodVirtualShadowAllocatedMask |
                kCLodVirtualShadowContentValidMask |
                kCLodVirtualShadowRerenderedThisFrameMask))
        {
            continue;
        }
        const uint physicalPageIndex =
            pageEntry & kCLodVirtualShadowPhysicalPageIndexMask;
        if (physicalPageIndex >=
            CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_PHYSICAL_PAGE_COUNT)
        {
            continue;
        }
        const uint4 pageMeta = pageMetadata[physicalPageIndex];
        const uint virtualAddress =
            CLodVirtualShadowWrappedVirtualAddress(
                wrappedPageCoords,
                clipmapInfo.pageTableResolution);
        if ((pageMeta.z & kCLodVirtualShadowPhysicalPageResidentFlag) == 0u ||
            pageMeta.x != virtualAddress ||
            pageMeta.w != clipmapInfo.pageTableLayer)
        {
            continue;
        }
        CLodAppendVirtualShadowPredictedRawPage(
            wrappedPageCoords,
            clipmapInfo,
            candidate.sourceGroupGlobalIndex,
            candidate.perMeshInstanceBufferIndex,
            pageEntry,
            pageMeta,
            rawPages,
            rawPageCount);
    }
}

void CLodVirtualShadowAccumulateTileClipmapRange(
    float2 sampleUv,
    float depth,
    CLodVirtualShadowMainCameraInfo mainCamera,
    float clip0TexelWorldSize,
    float directionalLodBias,
    uint activeClipmapCount,
    inout uint minClipmapIndex,
    inout uint maxClipmapIndex)
{
    const float3 positionWS = CLodWorldSpaceFromScreenUv(sampleUv, depth, mainCamera);
    const uint clipmapIndex = CLodVirtualShadowSelectClipmapIndex(
        positionWS,
        mainCamera.positionWorldSpace.xyz,
        clip0TexelWorldSize,
        directionalLodBias,
        activeClipmapCount);
    minClipmapIndex = min(minClipmapIndex, clipmapIndex);
    maxClipmapIndex = max(maxClipmapIndex, clipmapIndex);
}

float CLodViewRayLengthFromScreenUv(float2 screenUv, CLodVirtualShadowMainCameraInfo camera)
{
    const float2 ndc = float2(screenUv.x * 2.0f - 1.0f, (1.0f - screenUv.y) * 2.0f - 1.0f);
    const float4 clipPos = float4(ndc, 1.0f, 1.0f);
    const float4 viewPosH = mul(clipPos, camera.projectionInverse);
    return max(length(viewPosH.xyz), 1.0e-5f);
}

float CLodVirtualShadowRepresentativeDepthForClipmap(
    float2 sampleUv,
    float minDepth,
    float maxDepth,
    CLodVirtualShadowMainCameraInfo mainCamera,
    float clip0TexelWorldSize,
    float directionalLodBias,
    uint clipmapIndex)
{
    const float pageCount = (float)kCLodVirtualShadowFixedVirtualPageCountPerAxis;
    const float scaleRatio = pageCount > 0.0f ? max((pageCount - 2.0f) / pageCount, 0.0f) : 1.0f;
    const float clip0FrustumScale = 0.5f * max(clip0TexelWorldSize, 1.0e-5f) * (float)kCLodVirtualShadowFixedVirtualResolution;
    const float baseScale = max(clip0FrustumScale * scaleRatio, 1.0e-5f);
    const float clipLevelCenter = (float)clipmapIndex - directionalLodBias - 0.5f;
    const float representativeDistance = baseScale * exp2(clipLevelCenter);
    const float representativeDepth = representativeDistance / CLodViewRayLengthFromScreenUv(sampleUv, mainCamera);
    return clamp(representativeDepth, min(minDepth, maxDepth), max(minDepth, maxDepth));
}

void CLodVirtualShadowAccumulateTileProjectedBounds(
    float2 sampleUv,
    float depth,
    CLodVirtualShadowMainCameraInfo mainCamera,
    row_major matrix shadowViewProjection,
    inout float2 shadowUvMin,
    inout float2 shadowUvMax,
    inout float minProjectedZ,
    inout float maxProjectedZ)
{
    const float3 positionWS = CLodWorldSpaceFromScreenUv(sampleUv, depth, mainCamera);
    const float3 projected = CLodProjectWorldToShadowProjected(positionWS, shadowViewProjection);
    minProjectedZ = min(minProjectedZ, projected.z);
    maxProjectedZ = max(maxProjectedZ, projected.z);

    float2 shadowUv = projected.xy * 0.5f + 0.5f;
    shadowUv.y = 1.0f - shadowUv.y;
    shadowUvMin = min(shadowUvMin, shadowUv);
    shadowUvMax = max(shadowUvMax, shadowUv);
}

void CLodVirtualShadowAccumulateTileProjectedBoundsForClipmap(
    float2 sampleUv,
    float depth,
    uint targetClipmapIndex,
    CLodVirtualShadowMainCameraInfo mainCamera,
    float clip0TexelWorldSize,
    float directionalLodBias,
    uint activeClipmapCount,
    row_major matrix shadowViewProjection,
    inout float2 shadowUvMin,
    inout float2 shadowUvMax,
    inout float minProjectedZ,
    inout float maxProjectedZ,
    inout bool hasSample)
{
    const float3 positionWS = CLodWorldSpaceFromScreenUv(sampleUv, depth, mainCamera);
    const uint selectedClipmapIndex = CLodVirtualShadowSelectClipmapIndex(
        positionWS,
        mainCamera.positionWorldSpace.xyz,
        clip0TexelWorldSize,
        directionalLodBias,
        activeClipmapCount);
    if (selectedClipmapIndex != targetClipmapIndex)
    {
        return;
    }

    const float3 projected = CLodProjectWorldToShadowProjected(positionWS, shadowViewProjection);
    minProjectedZ = min(minProjectedZ, projected.z);
    maxProjectedZ = max(maxProjectedZ, projected.z);

    float2 shadowUv = projected.xy * 0.5f + 0.5f;
    shadowUv.y = 1.0f - shadowUv.y;
    shadowUvMin = min(shadowUvMin, shadowUv);
    shadowUvMax = max(shadowUvMax, shadowUv);
    hasSample = true;
}

// Marks the 4x4-page blocks a page rectangle of one slice touches.
void CLodVirtualShadowMarkPageRectBlocks(
    uint slice,
    uint2 pageMin,
    uint2 pageMax,
    RWStructuredBuffer<uint> markedBlockMasks,
    RWStructuredBuffer<uint> markedBlockList,
    RWStructuredBuffer<uint> markedBlockCountBuffer)
{
    const uint2 blockMin = CLodVirtualShadowBlockCoordFromPageCoord(pageMin);
    const uint2 blockMax = CLodVirtualShadowBlockCoordFromPageCoord(pageMax);
    [loop]
    for (uint blockY = blockMin.y; blockY <= blockMax.y; ++blockY)
    {
        [loop]
        for (uint blockX = blockMin.x; blockX <= blockMax.x; ++blockX)
        {
            const uint2 blockCoord = uint2(blockX, blockY);
            const uint activeMask = CLodVirtualShadowBlockMaskForPageRect(
                pageMin,
                pageMax,
                CLodVirtualShadowBlockOriginFromBlockCoord(blockCoord));
            if (activeMask == 0u)
            {
                continue;
            }
            const uint blockLinearIndex = CLodVirtualShadowBlockLinearIndex(blockCoord, slice);
            uint previousMask = 0u;
            InterlockedOr(markedBlockMasks[blockLinearIndex], activeMask, previousMask);
            if (previousMask == 0u)
            {
                uint blockListIndex = 0u;
                InterlockedAdd(markedBlockCountBuffer[0], 1u, blockListIndex);
                if (blockListIndex < kCLodVirtualShadowMaxMarkedBlockCount)
                {
                    markedBlockList[blockListIndex] = blockLinearIndex;
                }
            }
        }
    }
}

// Marks a face uv rectangle's pages at one mip of a local light face, padded half a page.
void CLodVirtualShadowMarkLocalFaceUvRect(
    uint slice,
    uint mip,
    float2 uvMin,
    float2 uvMax,
    RWStructuredBuffer<uint> markedBlockMasks,
    RWStructuredBuffer<uint> markedBlockList,
    RWStructuredBuffer<uint> markedBlockCountBuffer)
{
    const uint pages = CLodVirtualShadowLocalMipPagesPerAxis(mip);
    const float uvPadding = 0.5f / (float)pages;
    const float2 paddedMin = saturate(uvMin - uvPadding);
    const float2 paddedMax = saturate(uvMax + uvPadding);
    const uint2 origin = CLodVirtualShadowLocalMipPageOrigin(mip);
    const uint2 pageMin = origin + min((uint2)(paddedMin * (float)pages), (pages - 1u).xx);
    const uint2 pageMax = origin + min((uint2)(paddedMax * (float)pages), (pages - 1u).xx);
    CLodVirtualShadowMarkPageRectBlocks(
        slice + CLodVirtualShadowLocalMipSliceOffset(mip),
        pageMin,
        pageMax,
        markedBlockMasks,
        markedBlockList,
        markedBlockCountBuffer);
}

// Requests pages of local light faces for one mark tile: for each face its corners and centre at the tile's nearest and
// farthest depth reach, the mips those receivers select, padded half a page. Only receivers request pages, as for the
// sun's clips: a page no receiver selects is never allocated or rendered.
void CLodVirtualShadowMarkLocalFaceBlocks(
    float2 tileUvMin,
    float2 tileUvMax,
    float2 tileUvCenter,
    float minDepth,
    float maxDepth,
    CLodVirtualShadowMainCameraInfo mainCamera,
    float screenHeight,
    RWStructuredBuffer<uint> markedBlockMasks,
    RWStructuredBuffer<uint> markedBlockList,
    RWStructuredBuffer<uint> markedBlockCountBuffer)
{
    const uint faceCount = min(CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_LOCAL_FACE_COUNT, kCLodVirtualShadowMaxLocalFaceCount);
    if (faceCount == 0u)
    {
        return;
    }
    StructuredBuffer<CLodVirtualShadowClipmapInfo> clipmapInfos =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::ClipmapInfo)];
    StructuredBuffer<CLodVirtualShadowCompactShadowCameraInfo> shadowCameras =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::CompactShadowCameras)];
    // A screen pixel's world width per unit of view depth.
    const float pixelWorldSizePerDepth = 2.0f * abs(mainCamera.projectionInverse[1][1]) / max(screenHeight, 1.0f);

    float3 positions[10];
    float depths[10];
    const float2 sampleUvs[5] = { tileUvMin, float2(tileUvMax.x, tileUvMin.y), float2(tileUvMin.x, tileUvMax.y), tileUvMax, tileUvCenter };
    [unroll]
    for (uint i = 0u; i < 10u; ++i)
    {
        depths[i] = i < 5u ? minDepth : maxDepth;
        positions[i] = CLodWorldSpaceFromScreenUv(sampleUvs[i % 5u], depths[i], mainCamera);
    }

    [loop]
    for (uint face = 0u; face < faceCount; ++face)
    {
        const uint slice = kCLodVirtualShadowFirstLocalSlice + face * kCLodVirtualShadowLocalSlicesPerFace;
        const CLodVirtualShadowClipmapInfo info = clipmapInfos[slice];
        if (!CLodVirtualShadowClipmapIsValid(info) || !CLodVirtualShadowClipmapIsLocal(info))
        {
            continue;
        }
        const CLodVirtualShadowCompactShadowCameraInfo shadowCamera = shadowCameras[slice];
        const float3 lightPosition = float3(info.worldOriginX, info.worldOriginY, info.worldOriginZ);
        const float lightRange = info.depthNear + info.depthRange;

        // The tile's receivers at its nearest and at its farthest depth are marked apart: a tile across a depth edge
        // (a railing before a courtyard) has the two far apart in the light's view, and one rectangle spanning both,
        // at every mip between their footprints, requests pages no receiver needs.
        [unroll]
        for (uint depthSet = 0u; depthSet < 2u; ++depthSet)
        {
            float2 uvMin = 1.0e30f.xx;
            float2 uvMax = -1.0e30f.xx;
            float mipMin = 1.0e30f;
            float mipMax = -1.0e30f;
            [unroll]
            for (uint s = 0u; s < 5u; ++s)
            {
                const uint i = depthSet * 5u + s;
                if (distance(positions[i], lightPosition) > lightRange)
                {
                    continue;
                }
                const float4 clip = mul(float4(positions[i], 1.0f), shadowCamera.viewProjection);
                if (clip.w <= 0.0f || clip.z < 0.0f || clip.z > clip.w || abs(clip.x) > clip.w || abs(clip.y) > clip.w)
                {
                    continue;
                }
                const float2 faceUv = float2(clip.x / clip.w * 0.5f + 0.5f, 0.5f - clip.y / clip.w * 0.5f);
                uvMin = min(uvMin, faceUv);
                uvMax = max(uvMax, faceUv);
                // The face's own bias, as the lookup uses: a moving light's faces are coarser (VirtualShadowMapSetupPass).
                const float mip = CLodVirtualShadowLocalContinuousMip(
                    pixelWorldSizePerDepth * depths[i], info.texelWorldSize * clip.w, info.directionalLodBias);
                mipMin = min(mipMin, mip);
                mipMax = max(mipMax, mip);
            }
            if (mipMin > mipMax)
            {
                continue;
            }
            const uint finestMip = CLodVirtualShadowLocalSelectMip(mipMin);
            const uint coarsestMip = CLodVirtualShadowLocalSelectMip(mipMax);
            [loop]
            for (uint mip = finestMip; mip <= coarsestMip; ++mip)
            {
                CLodVirtualShadowMarkLocalFaceUvRect(
                    slice, mip, uvMin, uvMax, markedBlockMasks, markedBlockList, markedBlockCountBuffer);
            }
        }
    }
}

#endif // VSM_PAGE_MANAGEMENT_HLSLI
