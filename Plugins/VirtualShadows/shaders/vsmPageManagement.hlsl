// The virtual shadow map's page management: setup, marking, allocation, admission, clearing, invalidation, fallback
// pages, dirty tracking and compose (VirtualShadows/PageManagement/RenderPasses).
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowAllocateRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowAdmitPagesRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowBuildPageListsRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowClearDirtyBitsRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowBuildActiveBlocksRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowApplyUpgradesRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowClearRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowComposeRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowFreeWrappedRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowGatherStatsRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowDirtyHierarchyRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowDeduplicatePredictedPagesRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowExpandPredictedPagesRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowInvalidateRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowMarkBlocksRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowBuildMarkTilesRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowMarkRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowResolveMarkedBlocksRootConstants.h"
#include "VsmShaders/VSM/RootConstants/clodVirtualShadowSetupRootConstants.h"
#include "VsmShaders/VSM/RootConstants/vsmClearUintBufferRootConstants.h"
#include "VsmShaders/VSM/RootConstants/vsmBuildDispatchArgsRootConstants.h"
// The host's views and frame (VsmIn::View::*), through the VSM host view interface.
#include "host/vsm_view.hlsli"
#include "VsmShaders/vsmPageManagement.hlsli"

[shader("compute")]
[numthreads(8, 8, 1)]
void CLodVirtualShadowClearPhysicalPagesCSMain(
    uint3 groupId : SV_GroupID,
    uint3 groupThreadId : SV_GroupThreadID)
{
    if (groupId.x >= CLOD_VIRTUAL_SHADOW_CLEAR_PHYSICAL_PAGE_COUNT)
    {
        return;
    }

    RWTexture2D<uint> staticPages = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_CLEAR_STATIC_PAGES_DESCRIPTOR_INDEX];
    RWTexture2D<uint> dynamicPages = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_CLEAR_DYNAMIC_PAGES_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> dirtyFlags = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_CLEAR_DIRTY_FLAGS_DESCRIPTOR_INDEX];
    RWTexture2DArray<uint> pageTable = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_CLEAR_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint4> pageMetadata = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_CLEAR_PAGE_METADATA_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_CLEAR_STATS_DESCRIPTOR_INDEX];
    ConstantBuffer<VsmFrameConstants> perFrameBuffer =
        VsmHostFrameConstants();

    if (groupThreadId.x == 0u && groupThreadId.y == 0u)
    {
        const uint physicalPageIndex = groupId.x;
        const uint dirtyWordIndex = physicalPageIndex >> 5u;
        const uint dirtyBitMask = 1u << (physicalPageIndex & 31u);
        const uint dirtyWord = dirtyFlags[dirtyWordIndex];
        gCLodVirtualShadowShouldClearPage = (dirtyWord & dirtyBitMask) != 0u ? 1u : 0u;
        gCLodVirtualShadowShouldClearDynamicPage = 0u;
        gCLodVirtualShadowInitializeDynamicFromStatic = 0u;
        gCLodVirtualShadowDynamicClipmapIndex = 0u;
        gCLodVirtualShadowCachedViewTranslationZ = 0.0f;
        gCLodVirtualShadowCurrentViewTranslationZ = 0.0f;
        const uint4 dynamicMeta = pageMetadata[physicalPageIndex];
        if ((dynamicMeta.z & kVsmPhysicalPageResidentFlag) != 0u &&
            dynamicMeta.w < kVsmMaxSliceCount &&
            dynamicMeta.x < CLOD_VIRTUAL_SHADOW_CLEAR_PAGE_TABLE_RESOLUTION *
                CLOD_VIRTUAL_SHADOW_CLEAR_PAGE_TABLE_RESOLUTION)
        {
            const uint2 ownerCoords = uint2(
                dynamicMeta.x % CLOD_VIRTUAL_SHADOW_CLEAR_PAGE_TABLE_RESOLUTION,
                dynamicMeta.x / CLOD_VIRTUAL_SHADOW_CLEAR_PAGE_TABLE_RESOLUTION);
            const uint ownerEntry = pageTable[uint3(ownerCoords, dynamicMeta.w)];
            gCLodVirtualShadowShouldClearDynamicPage =
                VsmPageEntryIsDynamicActive(ownerEntry) &&
                (ownerEntry & kVsmPhysicalPageIndexMask) == physicalPageIndex
                    ? 1u
                    : 0u;
            if (gCLodVirtualShadowShouldClearDynamicPage != 0u)
            {
                InterlockedAdd(statsBuffer[0].dynamicPageClearCount, 1u);
                uint ignoredDynamicContent = 0u;
                InterlockedAnd(
                    pageTable[uint3(ownerCoords, dynamicMeta.w)],
                    ~kVsmDynamicContentMask,
                    ignoredDynamicContent);
                // Initialize every clean active page with its persistent static
                // contents before skinned raster. Dirty pages are cleared below
                // and picked up by the post-raster compose after static validity
                // is finalized.
                gCLodVirtualShadowInitializeDynamicFromStatic =
                    gCLodVirtualShadowShouldClearPage == 0u &&
                    (ownerEntry & kVsmContentValidMask) != 0u
                        ? 1u
                        : 0u;
                if (gCLodVirtualShadowInitializeDynamicFromStatic != 0u)
                {
                    StructuredBuffer<VsmClipmapInfo> clipmapInfos =
                        ResourceDescriptorHeap[
                            CLOD_VIRTUAL_SHADOW_CLEAR_CLIPMAP_INFO_DESCRIPTOR_INDEX];
                    StructuredBuffer<VsmCamera> shadowCameras =
                        VsmHostCameras();
                    RWStructuredBuffer<float4> pageViewInfo =
                        ResourceDescriptorHeap[
                            CLOD_VIRTUAL_SHADOW_CLEAR_PAGE_VIEW_INFO_DESCRIPTOR_INDEX];
                    const VsmClipmapInfo dynamicClipmapInfo =
                        clipmapInfos[dynamicMeta.w];
                    gCLodVirtualShadowDynamicClipmapIndex = dynamicMeta.w;
                    gCLodVirtualShadowCachedViewTranslationZ =
                        pageViewInfo[physicalPageIndex].z;
                    gCLodVirtualShadowCurrentViewTranslationZ =
                        shadowCameras[
                            dynamicClipmapInfo.shadowCameraBufferIndex].view[3].z;
                    InterlockedAdd(statsBuffer[0].composedPageCount, 1u);
                }
            }
        }
        if (gCLodVirtualShadowShouldClearPage != 0u)
        {
            InterlockedAdd(statsBuffer[0].physicalPageClearCount, 1u);
            uint ignored = 0u;
            InterlockedAnd(dirtyFlags[dirtyWordIndex], ~dirtyBitMask, ignored);

            // Clearing the physical page invalidates the cached depth contents.
            // Keep Dirty so the page can be rerendered, but drop ContentValid so
            // lookups never sample a cleared atlas page as if it were still valid.
            const uint4 meta = pageMetadata[physicalPageIndex];
            if ((meta.z & kVsmPhysicalPageResidentFlag) != 0u)
            {
                uint4 clearedMeta = meta;
                clearedMeta.y =
                    kVsmClearEpochPendingMask |
                    (VsmHostFrameIndex(perFrameBuffer) &
                        ~kVsmClearEpochPendingMask);
                pageMetadata[physicalPageIndex] = clearedMeta;
                const uint virtualAddress = meta.x;
                const uint clipmapIndex = meta.w;
                const uint pageX = virtualAddress % CLOD_VIRTUAL_SHADOW_CLEAR_PAGE_TABLE_RESOLUTION;
                const uint pageY = virtualAddress / CLOD_VIRTUAL_SHADOW_CLEAR_PAGE_TABLE_RESOLUTION;
                StructuredBuffer<VsmClipmapInfo> clipmapInfos =
                    ResourceDescriptorHeap[
                        CLOD_VIRTUAL_SHADOW_CLEAR_CLIPMAP_INFO_DESCRIPTOR_INDEX];
                const VsmClipmapInfo clipmapInfo =
                    clipmapInfos[clipmapIndex];
                const uint2 logicalPageCoords =
                    CLodVirtualShadowUnwrappedPageCoords(
                        uint2(pageX, pageY),
                        clipmapInfo);
                const uint pageTag =
                    VsmPackAbsolutePageTag(
                        logicalPageCoords,
                        clipmapInfo.unwrappedPageOffsetX,
                        clipmapInfo.unwrappedPageOffsetY);
                StructuredBuffer<VsmCamera> shadowCameras =
                    VsmHostCameras();
                RWStructuredBuffer<float4> pageViewInfo =
                    ResourceDescriptorHeap[
                        CLOD_VIRTUAL_SHADOW_CLEAR_PAGE_VIEW_INFO_DESCRIPTOR_INDEX];
                pageViewInfo[physicalPageIndex] =
                    float4(
                        shadowCameras[
                            clipmapInfo.shadowCameraBufferIndex].view[3].xyz,
                        asfloat(pageTag));
                uint ignoredAnd = 0u;
                InterlockedAnd(
                    pageTable[uint3(pageX, pageY, clipmapIndex)],
                    ~(kVsmContentValidMask | kVsmRerenderedThisFrameMask),
                    ignoredAnd);

                uint ignoredOr = 0u;
                InterlockedOr(pageTable[uint3(pageX, pageY, clipmapIndex)], kVsmDirtyMask, ignoredOr);
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (gCLodVirtualShadowShouldClearPage == 0u &&
        gCLodVirtualShadowShouldClearDynamicPage == 0u)
    {
        return;
    }

    const uint atlasPageX = groupId.x % CLOD_VIRTUAL_SHADOW_CLEAR_PHYSICAL_ATLAS_PAGES_WIDE;
    const uint atlasPageY = groupId.x / CLOD_VIRTUAL_SHADOW_CLEAR_PHYSICAL_ATLAS_PAGES_WIDE;
    const uint2 atlasBasePixel = uint2(
        atlasPageX * kVsmPhysicalPageSize,
        atlasPageY * kVsmPhysicalPageSize);

    for (uint localY = groupThreadId.y; localY < kVsmPhysicalPageSize; localY += 8u)
    {
        for (uint localX = groupThreadId.x; localX < kVsmPhysicalPageSize; localX += 8u)
        {
            const uint2 atlasPixel = atlasBasePixel + uint2(localX, localY);
            if (gCLodVirtualShadowShouldClearPage != 0u)
            {
                staticPages[atlasPixel] = kVsmClearedDepth;
            }
            if (gCLodVirtualShadowShouldClearDynamicPage != 0u)
            {
                uint dynamicDepthBits = kVsmClearedDepth;
                if (gCLodVirtualShadowInitializeDynamicFromStatic != 0u)
                {
                    StructuredBuffer<VsmClipmapInfo> clipmapInfos =
                        ResourceDescriptorHeap[
                            CLOD_VIRTUAL_SHADOW_CLEAR_CLIPMAP_INFO_DESCRIPTOR_INDEX];
                    dynamicDepthBits =
                        VsmRebaseCachedDepthToCurrentPageSpace(
                            staticPages[atlasPixel],
                            clipmapInfos[gCLodVirtualShadowDynamicClipmapIndex],
                            gCLodVirtualShadowCachedViewTranslationZ,
                            gCLodVirtualShadowCurrentViewTranslationZ);
                }
                dynamicPages[atlasPixel] = dynamicDepthBits;
            }
        }
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CLodVirtualShadowComposePhysicalPagesCSMain(
    uint3 groupId : SV_GroupID,
    uint3 groupThreadId : SV_GroupThreadID)
{
    if (groupId.x >= CLOD_VIRTUAL_SHADOW_COMPOSE_PHYSICAL_PAGE_COUNT)
    {
        return;
    }

    Texture2D<uint> staticPages =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_COMPOSE_STATIC_PAGES_DESCRIPTOR_INDEX];
    RWTexture2D<uint> dynamicPages =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_COMPOSE_DYNAMIC_PAGES_DESCRIPTOR_INDEX];
    Texture2DArray<uint> pageTable =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_COMPOSE_PAGE_TABLE_DESCRIPTOR_INDEX];
    StructuredBuffer<uint4> pageMetadata =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_COMPOSE_PAGE_METADATA_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_COMPOSE_STATS_DESCRIPTOR_INDEX];

    if (groupThreadId.x == 0u && groupThreadId.y == 0u)
    {
        gCLodVirtualShadowShouldComposePage = 0u;
        const uint physicalPageIndex = groupId.x;
        const uint4 meta = pageMetadata[physicalPageIndex];
        if ((meta.z & kVsmPhysicalPageResidentFlag) != 0u &&
            meta.w < kVsmMaxSliceCount &&
            meta.x < CLOD_VIRTUAL_SHADOW_COMPOSE_PAGE_TABLE_RESOLUTION *
                CLOD_VIRTUAL_SHADOW_COMPOSE_PAGE_TABLE_RESOLUTION)
        {
            const uint2 ownerCoords = uint2(
                meta.x % CLOD_VIRTUAL_SHADOW_COMPOSE_PAGE_TABLE_RESOLUTION,
                meta.x / CLOD_VIRTUAL_SHADOW_COMPOSE_PAGE_TABLE_RESOLUTION);
            const uint ownerEntry = pageTable.Load(int4(ownerCoords, meta.w, 0));
            const bool compositeActive =
                VsmPageEntryIsDynamicActive(ownerEntry) &&
                (ownerEntry & kVsmContentValidMask) != 0u &&
                (ownerEntry & kVsmPhysicalPageIndexMask) ==
                    physicalPageIndex;
            gCLodVirtualShadowShouldComposePage =
                compositeActive &&
                (ownerEntry & kVsmRerenderedThisFrameMask) != 0u
                    ? 1u
                    : 0u;
            if (gCLodVirtualShadowShouldComposePage != 0u)
            {
                InterlockedAdd(statsBuffer[0].composedPageCount, 1u);
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (gCLodVirtualShadowShouldComposePage == 0u)
    {
        return;
    }

    const uint atlasPageX =
        groupId.x % CLOD_VIRTUAL_SHADOW_COMPOSE_PHYSICAL_ATLAS_PAGES_WIDE;
    const uint atlasPageY =
        groupId.x / CLOD_VIRTUAL_SHADOW_COMPOSE_PHYSICAL_ATLAS_PAGES_WIDE;
    const uint2 atlasBasePixel = uint2(
        atlasPageX * kVsmPhysicalPageSize,
        atlasPageY * kVsmPhysicalPageSize);
    for (uint localY = groupThreadId.y;
         localY < kVsmPhysicalPageSize; localY += 8u)
    {
        for (uint localX = groupThreadId.x;
             localX < kVsmPhysicalPageSize; localX += 8u)
        {
            const uint2 atlasPixel =
                atlasBasePixel + uint2(localX, localY);
            dynamicPages[atlasPixel] =
                min(dynamicPages[atlasPixel], staticPages.Load(int3(atlasPixel, 0)));
        }
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CLodVirtualShadowFreeWrappedPagesCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (dispatchThreadId.z >= CLOD_VIRTUAL_SHADOW_FREE_WRAPPED_CLIPMAP_COUNT ||
        dispatchThreadId.x >= CLOD_VIRTUAL_SHADOW_FREE_WRAPPED_PAGE_TABLE_RESOLUTION ||
        dispatchThreadId.y >= CLOD_VIRTUAL_SHADOW_FREE_WRAPPED_PAGE_TABLE_RESOLUTION)
    {
        return;
    }

    StructuredBuffer<VsmClipmapInfo> clipmapInfos =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_FREE_WRAPPED_CLIPMAP_INFO_DESCRIPTOR_INDEX];
    RWTexture2DArray<uint> pageTable =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_FREE_WRAPPED_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint4> pageMetadata =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_FREE_WRAPPED_PAGE_METADATA_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_FREE_WRAPPED_STATS_DESCRIPTOR_INDEX];

    const VsmClipmapInfo clipmapInfo = clipmapInfos[dispatchThreadId.z];
    if (!VsmClipmapIsValid(clipmapInfo))
    {
        return;
    }

    const uint2 logicalPageCoords = dispatchThreadId.xy;
    if (!CLodVirtualShadowShouldClearWrappedPage(
            int2(logicalPageCoords),
            clipmapInfo.clearOffsetX,
            clipmapInfo.clearOffsetY,
            CLOD_VIRTUAL_SHADOW_FREE_WRAPPED_PAGE_TABLE_RESOLUTION))
    {
        return;
    }

    CLodVirtualShadowStatsIncrementSetupWrappedClear(statsBuffer, dispatchThreadId.z);

    const uint2 wrappedPageCoords = VsmWrappedPageCoords(logicalPageCoords, clipmapInfo);
    const uint3 pageCoords = uint3(wrappedPageCoords, clipmapInfo.pageTableLayer);
    const uint pageEntry = pageTable[pageCoords];
    if ((pageEntry & kVsmAllocatedMask) != 0u)
    {
        const uint physicalPageIndex = pageEntry & kVsmPhysicalPageIndexMask;
        if (physicalPageIndex < CLOD_VIRTUAL_SHADOW_FREE_WRAPPED_PHYSICAL_PAGE_COUNT)
        {
            const uint allocationGeneration =
                VsmPhysicalPageAllocationGeneration(pageMetadata[physicalPageIndex].z);
            pageMetadata[physicalPageIndex] = uint4(
                0u,
                0u,
                VsmPhysicalPageMetadataFlags(allocationGeneration, false),
                0u);
        }
    }

    pageTable[pageCoords] = 0u;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CLodVirtualShadowSetupCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (dispatchThreadId.z >= CLOD_VIRTUAL_SHADOW_SETUP_CLIPMAP_COUNT ||
        dispatchThreadId.x >= CLOD_VIRTUAL_SHADOW_SETUP_PAGE_TABLE_RESOLUTION ||
        dispatchThreadId.y >= CLOD_VIRTUAL_SHADOW_SETUP_PAGE_TABLE_RESOLUTION)
    {
        return;
    }

    RWTexture2DArray<uint> pageTable = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_SETUP_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint4> pageMetadata = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_SETUP_PAGE_METADATA_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> allocationCount = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_SETUP_ALLOCATION_COUNT_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> dirtyFlags = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_SETUP_DIRTY_FLAGS_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_SETUP_STATS_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmClipmapInfo> clipmapInfos = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_SETUP_CLIPMAP_INFO_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmMarkClipmapData> markClipmapDataBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_SETUP_MARK_CLIPMAP_DATA_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmRuntimeState> runtimeStateBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_SETUP_RUNTIME_STATE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> fallbackCandidateCount =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_SETUP_FALLBACK_CANDIDATE_COUNT_DESCRIPTOR_INDEX];

    const uint existingPageEntry = pageTable[dispatchThreadId];

    const bool invalidateClipmap =
        (clipmapInfos[dispatchThreadId.z].flags & kVsmClipmapInvalidateFlag) != 0u;
    if (CLOD_VIRTUAL_SHADOW_SETUP_RESET_RESOURCES != 0u || invalidateClipmap)
    {
        pageTable[dispatchThreadId] = 0u;
    }
    else
    {
        const bool staleDirtyPage =
            (existingPageEntry & kVsmDirtyMask) != 0u &&
            (((existingPageEntry & kVsmAllocatedMask) == 0u) ||
                (existingPageEntry & kVsmAdmittedThisFrameMask) != 0u) &&
            (existingPageEntry & kVsmRerenderedThisFrameMask) == 0u;
        if (staleDirtyPage)
        {
            uint updatedPageEntry = existingPageEntry & ~(
                kVsmVisitedMask |
                kVsmRerenderedThisFrameMask |
                kVsmAdmittedThisFrameMask);

            if ((existingPageEntry & kVsmAllocatedMask) != 0u)
            {
                // The physical page was cleared but never rewritten. Keep the page
                // dirty so a later mark can rerender it, and drop ContentValid so
                // shadow lookups cannot treat cleared depth as usable data.
                updatedPageEntry &= ~kVsmContentValidMask;
            }
            else
            {
                // Unallocated dirty pages were requested but never assigned a
                // physical page. Clear Dirty so a future mark pass can enqueue a
                // fresh allocation request once depth becomes valid again.
                updatedPageEntry &= ~kVsmDirtyMask;
            }

            pageTable[dispatchThreadId] = updatedPageEntry;
            CLodVirtualShadowStatsIncrementSetupStaleDirtyClear(statsBuffer, dispatchThreadId.z);
            if ((existingPageEntry & kVsmContentValidMask) == 0u)
            {
                CLodVirtualShadowStatsIncrementClearedUnwrittenDirty(statsBuffer, dispatchThreadId.z);
            }
        }
        else if ((existingPageEntry & (
                kVsmVisitedMask |
                kVsmRerenderedThisFrameMask |
                kVsmAdmittedThisFrameMask)) != 0u)
        {
            pageTable[dispatchThreadId] =
                existingPageEntry & ~(
                    kVsmVisitedMask |
                    kVsmRerenderedThisFrameMask |
                    kVsmAdmittedThisFrameMask);
        }
    }

    if (dispatchThreadId.z != 0u)
    {
        return;
    }

    const uint linearIndex = dispatchThreadId.y * CLOD_VIRTUAL_SHADOW_SETUP_PAGE_TABLE_RESOLUTION + dispatchThreadId.x;
    if (linearIndex == 0u)
    {
        const VsmStats previousStats = statsBuffer[0];
        const float baseDirectionalLodBias = clipmapInfos[0].directionalLodBias;
        const float currentAllocationPercentage = CLodVirtualShadowAllocationPercentage(
            previousStats,
            CLOD_VIRTUAL_SHADOW_SETUP_PHYSICAL_PAGE_COUNT);
        const float targetPressureLodBias = CLOD_VIRTUAL_SHADOW_SETUP_AUTO_BIAS_ENABLED != 0u
            ? CLodVirtualShadowPressureFeedbackLodBias(
                currentAllocationPercentage,
                asfloat(CLOD_VIRTUAL_SHADOW_SETUP_AUTO_BIAS_SCALE_AS_UINT))
            : 0.0f;
        const float previousSmoothedPressureLodBias = CLOD_VIRTUAL_SHADOW_SETUP_RESET_RESOURCES != 0u
            ? 0.0f
            : previousStats.smoothedPressureLodBias;
        const uint previousFramesSinceOverBudget = CLOD_VIRTUAL_SHADOW_SETUP_RESET_RESOURCES != 0u
            ? 0u
            : previousStats.framesSinceOverBudget;
        const bool recoverySafe =
            currentAllocationPercentage <= 0.5f &&
            previousStats.markRequestOverflowCount == 0u;
        const uint framesSinceOverBudget = recoverySafe
            ? min(previousFramesSinceOverBudget + 1u, 0xFFFFFFFFu)
            : 0u;
        const float smoothedPressureLodBias = CLOD_VIRTUAL_SHADOW_SETUP_AUTO_BIAS_ENABLED != 0u
            ? CLodVirtualShadowSmoothPressureLodBias(
                previousSmoothedPressureLodBias,
                targetPressureLodBias,
                currentAllocationPercentage,
                previousStats.markRequestOverflowCount,
                framesSinceOverBudget)
            : 0.0f;
        const float effectiveDirectionalLodBias = baseDirectionalLodBias + smoothedPressureLodBias;

        // The sun's clips only: local faces' slices have no mark data and their own bias.
        const uint directionalClipCount = min(CLOD_VIRTUAL_SHADOW_SETUP_CLIPMAP_COUNT, kVsmClipmapCount);
        [unroll]
        for (uint clipmapIndex = 0u; clipmapIndex < kVsmClipmapCount; ++clipmapIndex)
        {
            if (clipmapIndex >= directionalClipCount)
            {
                break;
            }
            VsmClipmapInfo clipmapInfo = clipmapInfos[clipmapIndex];
            clipmapInfo.directionalLodBias = effectiveDirectionalLodBias;
            clipmapInfos[clipmapIndex] = clipmapInfo;

            VsmMarkClipmapData markClipmapData = markClipmapDataBuffer[clipmapIndex];
            markClipmapData.directionalLodBias = effectiveDirectionalLodBias;
            markClipmapDataBuffer[clipmapIndex] = markClipmapData;
        }

        VsmRuntimeState runtimeState = runtimeStateBuffer[0];
        runtimeState.directionalLodBias = effectiveDirectionalLodBias;
        runtimeStateBuffer[0] = runtimeState;

        statsBuffer[0] = (VsmStats)0;
        if (CLOD_VIRTUAL_SHADOW_SETUP_RESET_RESOURCES == 0u)
        {
            statsBuffer[0].cumulativeUpgradePageAdmittedCount =
                previousStats.cumulativeUpgradePageAdmittedCount;
            statsBuffer[0].cumulativeUpgradePageRenderedCount =
                previousStats.cumulativeUpgradePageRenderedCount;
            statsBuffer[0].cumulativeUpgradeInvalidationInputCount =
                previousStats.cumulativeUpgradeInvalidationInputCount;
            statsBuffer[0].cumulativeUpgradeInvalidationAllocatedPageTouchCount =
                previousStats.cumulativeUpgradeInvalidationAllocatedPageTouchCount;
        }
        if (CLOD_VIRTUAL_SHADOW_SETUP_RESET_RESOURCES != 0u)
        {
            statsBuffer[0].setupResetApplied = 1u;
        }
        statsBuffer[0].setupResetForced = CLOD_VIRTUAL_SHADOW_SETUP_RESET_REASON_FORCED;
        statsBuffer[0].setupResetNoPreviousState = CLOD_VIRTUAL_SHADOW_SETUP_RESET_REASON_NO_PREVIOUS_STATE;
        statsBuffer[0].setupResetStructureMismatch = CLOD_VIRTUAL_SHADOW_SETUP_RESET_REASON_STRUCTURE_MISMATCH;
        statsBuffer[0].setupResetLightDirectionChanged = CLOD_VIRTUAL_SHADOW_SETUP_RESET_REASON_LIGHT_DIRECTION_CHANGED;
        statsBuffer[0].currentAllocationPercentage = currentAllocationPercentage;
        statsBuffer[0].targetPressureLodBias = targetPressureLodBias;
        statsBuffer[0].smoothedPressureLodBias = smoothedPressureLodBias;
        statsBuffer[0].framesSinceOverBudget = framesSinceOverBudget;
    }
    if (linearIndex < CLOD_VIRTUAL_SHADOW_SETUP_PHYSICAL_PAGE_COUNT)
    {
        const uint4 existingMeta = pageMetadata[linearIndex];
        const bool invalidateOwnerClipmap =
            (existingMeta.z & kVsmPhysicalPageResidentFlag) != 0u &&
            existingMeta.w < CLOD_VIRTUAL_SHADOW_SETUP_CLIPMAP_COUNT &&
            (clipmapInfos[existingMeta.w].flags & kVsmClipmapInvalidateFlag) != 0u;
        if (CLOD_VIRTUAL_SHADOW_SETUP_RESET_RESOURCES != 0u || invalidateOwnerClipmap)
        {
            pageMetadata[linearIndex] = uint4(0u, 0u, 0u, 0u);
        }
        else
        {
            const uint4 meta = pageMetadata[linearIndex];
            if ((meta.z & kVsmPhysicalPageResidentFlag) != 0u &&
                meta.w < CLOD_VIRTUAL_SHADOW_SETUP_CLIPMAP_COUNT)
            {
                const VsmClipmapInfo ownerClipmapInfo = clipmapInfos[meta.w];
                const uint ownerVirtualAddress = meta.x;
                const uint2 ownerWrappedPageCoords = uint2(
                    ownerVirtualAddress % CLOD_VIRTUAL_SHADOW_SETUP_PAGE_TABLE_RESOLUTION,
                    ownerVirtualAddress / CLOD_VIRTUAL_SHADOW_SETUP_PAGE_TABLE_RESOLUTION);
                const uint2 ownerLogicalPageCoords = CLodVirtualShadowUnwrappedPageCoords(
                    ownerWrappedPageCoords,
                    ownerClipmapInfo);
                if (CLOD_VIRTUAL_SHADOW_SETUP_FEEDBACK_RECOVERY_REFRESH != 0u)
                {
                    uint ignored = 0u;
                    InterlockedOr(
                        pageTable[uint3(ownerWrappedPageCoords, meta.w)],
                        kVsmDirtyMask,
                        ignored);
                }
                if (CLodVirtualShadowShouldClearWrappedPage(
                        int2(ownerLogicalPageCoords),
                        ownerClipmapInfo.clearOffsetX,
                        ownerClipmapInfo.clearOffsetY,
                        CLOD_VIRTUAL_SHADOW_SETUP_PAGE_TABLE_RESOLUTION))
                {
                    const uint allocationGeneration =
                        VsmPhysicalPageAllocationGeneration(meta.z);
                    pageMetadata[linearIndex] = uint4(
                        0u,
                        0u,
                        VsmPhysicalPageMetadataFlags(allocationGeneration, false),
                        0u);
                }
            }
        }
    }

    if (linearIndex < CLOD_VIRTUAL_SHADOW_SETUP_DIRTY_WORD_COUNT)
    {
        dirtyFlags[linearIndex] = 0u;
    }

    if (linearIndex == 0u)
    {
        allocationCount[0] = 0u;
        if (CLOD_VIRTUAL_SHADOW_SETUP_RESET_RESOURCES != 0u)
        {
            fallbackCandidateCount[0] = 0u;
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CLodVirtualShadowClearPredictedPageDedupStateCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint64_t> scratchBitset =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DEDUPLICATE_SCRATCH_BITSET_DESCRIPTOR_INDEX];
    const uint wordIndex = dispatchThreadId.x;
    if (wordIndex < kCLodVirtualShadowFallbackDependencyHashCapacity)
    {
        scratchBitset[wordIndex] = 0xFFFFFFFFFFFFFFFFull;
    }
    if (wordIndex == 0u)
    {
        RWStructuredBuffer<uint> outputPageCount =
            ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DEDUPLICATE_OUTPUT_PAGE_COUNT_DESCRIPTOR_INDEX];
        outputPageCount[0] = 0u;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CLodVirtualShadowDeduplicatePredictedPagesCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    StructuredBuffer<CLodVirtualShadowPredictedRawPage> rawPages =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DEDUPLICATE_RAW_PAGES_DESCRIPTOR_INDEX];
    StructuredBuffer<uint> rawPageCountBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DEDUPLICATE_RAW_PAGE_COUNT_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint64_t> scratchBitset =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DEDUPLICATE_SCRATCH_BITSET_DESCRIPTOR_INDEX];
    RWStructuredBuffer<CLodVirtualShadowPredictedPage> outputPages =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DEDUPLICATE_OUTPUT_PAGES_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> outputPageCount =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DEDUPLICATE_OUTPUT_PAGE_COUNT_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DEDUPLICATE_STATS_DESCRIPTOR_INDEX];
    RWTexture2DArray<uint> pageTable =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DEDUPLICATE_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint4> pageMetadata =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DEDUPLICATE_PAGE_METADATA_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> dirtyFlags =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DEDUPLICATE_DIRTY_FLAGS_DESCRIPTOR_INDEX];

    const uint reportedRawPageCount = rawPageCountBuffer[0];
    const uint rawPageCount = reportedRawPageCount < kCLodVirtualShadowPredictiveRawPageCapacity
        ? reportedRawPageCount : kCLodVirtualShadowPredictiveRawPageCapacity;
    const uint rawPageIndex = dispatchThreadId.x;
    if (rawPageIndex >= rawPageCount)
    {
        return;
    }

    const CLodVirtualShadowPredictedRawPage rawPage = rawPages[rawPageIndex];
    const uint rawPhysicalPageIndex =
        CLodPredictedPhysicalPageIndex(rawPage);
    if (CLodPredictedClipmapIndex(rawPage) >=
            kVsmMaxSliceCount ||
        CLodPredictedVirtualAddress(rawPage) >=
            kCLodVirtualShadowPredictedPageEntriesPerClipmap)
    {
        return;
    }

    const uint64_t dependencyKey =
        (uint64_t(rawPage.sourceGroupGlobalIndex) << 32u) |
        uint64_t(rawPhysicalPageIndex);
    // Collisions are resolved against the full 64-bit key, so the slot hash
    // only needs good avalanche behavior.  Mix the two dense 32-bit fields in
    // native integer arithmetic instead of emulating two 64-bit multiplies.
    uint mixedDependencyKey =
        rawPage.sourceGroupGlobalIndex * 0x9E3779B9u +
        rawPhysicalPageIndex * 0x85EBCA6Bu;
    mixedDependencyKey ^= mixedDependencyKey >> 16u;
    mixedDependencyKey *= 0x7FEB352Du;
    mixedDependencyKey ^= mixedDependencyKey >> 15u;
    mixedDependencyKey *= 0x846CA68Bu;
    mixedDependencyKey ^= mixedDependencyKey >> 16u;
    uint hashSlot = mixedDependencyKey &
        (kCLodVirtualShadowFallbackDependencyHashCapacity - 1u);
    bool inserted = false;
    [loop]
    for (uint probe = 0u; probe < 64u; ++probe)
    {
        uint64_t previousKey = 0u;
        InterlockedCompareExchange(
            scratchBitset[hashSlot],
            0xFFFFFFFFFFFFFFFFull,
            dependencyKey,
            previousKey);
        if (previousKey == 0xFFFFFFFFFFFFFFFFull)
        {
            inserted = true;
            break;
        }
        if (previousKey == dependencyKey)
        {
            return;
        }
        hashSlot = (hashSlot + 1u) &
            (kCLodVirtualShadowFallbackDependencyHashCapacity - 1u);
    }
    if (!inserted)
    {
        InterlockedAdd(statsBuffer[0].readyUpgradePageOverflowCount, 1u);
        CLodVirtualShadowQueueFallbackDependencyRetry(
            rawPage,
            pageTable,
            pageMetadata,
            dirtyFlags,
            statsBuffer);
        return;
    }

    uint outputPageIndex = 0u;
    InterlockedAdd(outputPageCount[0], 1u, outputPageIndex);
    if (outputPageIndex >= kCLodVirtualShadowPredictedPageListCapacity)
    {
        InterlockedAdd(statsBuffer[0].readyUpgradePageOverflowCount, 1u);
        InterlockedAdd(statsBuffer[0].cumulativeUpgradeQueueOverflowCount, 1u);
        CLodVirtualShadowQueueFallbackDependencyRetry(
            rawPage,
            pageTable,
            pageMetadata,
            dirtyFlags,
            statsBuffer);
        return;
    }

    CLodVirtualShadowPredictedPage outputPage;
    outputPage.sourceGroupGlobalIndex = rawPage.sourceGroupGlobalIndex;
    outputPage.physicalClipmapVirtualLow =
        rawPage.physicalClipmapVirtualLow;
    outputPage.virtualHighAndInstance = rawPage.virtualHighAndInstance;
    outputPage.allocationGeneration = rawPage.allocationGeneration;
    outputPage.contentGeneration = rawPage.contentGeneration;
    outputPages[outputPageIndex] = outputPage;
    InterlockedAdd(statsBuffer[0].readyUpgradePageCount, 1u);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CLodVirtualShadowStampRenderedPageGenerationsCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    RWTexture2DArray<uint> pageTable =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint4> pageMetadata =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_PAGE_METADATA_DESCRIPTOR_INDEX];
    ConstantBuffer<VsmFrameConstants> perFrameBuffer =
        VsmHostFrameConstants();

    const uint physicalPageIndex = dispatchThreadId.x;
    if (physicalPageIndex == 0u)
    {
        RWStructuredBuffer<uint> rawPageCount =
            ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_RAW_PAGE_COUNT_DESCRIPTOR_INDEX];
        rawPageCount[0] = 0u;
    }
    if (physicalPageIndex >= CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_PHYSICAL_PAGE_COUNT)
    {
        return;
    }

    uint4 meta = pageMetadata[physicalPageIndex];
    if ((meta.z & kVsmPhysicalPageResidentFlag) == 0u ||
        meta.w >= CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_CLIPMAP_COUNT)
    {
        return;
    }

    const uint resolution = kVsmMaxPageTableResolution;
    const uint2 wrappedPageCoords = uint2(meta.x % resolution, meta.x / resolution);
    uint pageEntry = pageTable[uint3(wrappedPageCoords, meta.w)];

    // A page is rendered when the frame rasterized every caster that could reach it, not when one wrote a texel: a
    // page that casters' bounds reach but none of their triangles do (sky past a roof, beyond a light's range) would
    // otherwise be admitted and rasterized every frame. Completed here, before this pass's fallback-dependency capture,
    // so an empty page rendered while a coarser group stood in for a finer one is rerendered when the finer one
    // arrives, as a written page is.
    if ((pageEntry & (kVsmAllocatedMask |
            kVsmAdmittedThisFrameMask |
            kVsmRerenderedThisFrameMask)) ==
            (kVsmAllocatedMask | kVsmAdmittedThisFrameMask) &&
        (pageEntry & kVsmPhysicalPageIndexMask) == physicalPageIndex)
    {
        RWStructuredBuffer<VsmStats> completionStats =
            ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_STATS_DESCRIPTOR_INDEX];
        if (CLodVirtualShadowFrameShadowWorkComplete(completionStats[0]))
        {
            pageEntry |= kVsmContentValidMask | kVsmRerenderedThisFrameMask;
            pageTable[uint3(wrappedPageCoords, meta.w)] = pageEntry;
            InterlockedAdd(completionStats[0].emptyAdmittedCompletedCount, 1u);
        }
    }

    if ((pageEntry & (kVsmAllocatedMask |
            kVsmContentValidMask |
            kVsmRerenderedThisFrameMask)) !=
        (kVsmAllocatedMask |
            kVsmContentValidMask |
            kVsmRerenderedThisFrameMask) ||
        (pageEntry & kVsmPhysicalPageIndexMask) != physicalPageIndex)
    {
        return;
    }

    const uint expectedClearEpoch =
        kVsmClearEpochPendingMask |
        (VsmHostFrameIndex(perFrameBuffer) &
            ~kVsmClearEpochPendingMask);
    if (meta.y != expectedClearEpoch)
    {
        pageTable[uint3(wrappedPageCoords, meta.w)] =
            (pageEntry | kVsmDirtyMask) &
            ~(kVsmContentValidMask |
                kVsmRerenderedThisFrameMask);
        RWStructuredBuffer<VsmStats> statsBuffer =
            ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_STATS_DESCRIPTOR_INDEX];
        InterlockedAdd(
            statsBuffer[0].renderedWithoutMatchingClearCount,
            1u);
        return;
    }

    meta.y = VsmHostFrameIndex(perFrameBuffer);
    pageMetadata[physicalPageIndex] = meta;

    StructuredBuffer<VsmClipmapInfo> clipmapInfos =
        ResourceDescriptorHeap[
            CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_CLIPMAP_INFO_DESCRIPTOR_INDEX];
    const VsmClipmapInfo clipmapInfo =
        clipmapInfos[meta.w];
    StructuredBuffer<VsmCamera> shadowCameras =
        VsmHostCameras();
    const uint2 logicalPageCoords =
        CLodVirtualShadowUnwrappedPageCoords(
            wrappedPageCoords,
            clipmapInfo);
    const uint pageTag =
        VsmPackAbsolutePageTag(
            logicalPageCoords,
            clipmapInfo.unwrappedPageOffsetX,
            clipmapInfo.unwrappedPageOffsetY);
    RWStructuredBuffer<float4> pageViewInfo =
        ResourceDescriptorHeap[
            CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_PAGE_VIEW_INFO_DESCRIPTOR_INDEX];
    const VsmCamera shadowCamera =
        shadowCameras[clipmapInfo.shadowCameraBufferIndex];
    pageViewInfo[physicalPageIndex] =
        float4(shadowCamera.view[3].xyz, asfloat(pageTag));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CLodVirtualShadowExpandPredictedPagesCSMain(
    uint3 groupId : SV_GroupID,
    uint groupThreadId : SV_GroupIndex)
{
    RWStructuredBuffer<CLodVirtualShadowPredictiveInvalidationCandidate> candidates =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_CANDIDATES_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> candidateCountBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_CANDIDATE_COUNT_DESCRIPTOR_INDEX];
    RWStructuredBuffer<CLodVirtualShadowPredictedRawPage> rawPages =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_RAW_PAGES_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> rawPageCount =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_RAW_PAGE_COUNT_DESCRIPTOR_INDEX];
    StructuredBuffer<VsmClipmapInfo> clipmapInfos =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_CLIPMAP_INFO_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> scratchBitset =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_SCRATCH_BITSET_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_STATS_DESCRIPTOR_INDEX];
    RWTexture2DArray<uint> pageTable =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint4> pageMetadata =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_PAGE_METADATA_DESCRIPTOR_INDEX];
    StructuredBuffer<VsmCompactShadowCameraInfo> shadowCameras =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::CompactShadowCameras)];
    (void)scratchBitset;

    const uint candidateCount = min(
        candidateCountBuffer[0],
        kCLodVirtualShadowPredictiveCandidateCapacity);
    const uint dispatchGroupCount = min(
        candidateCount,
        (kCLodVirtualShadowPredictiveCandidateCapacity + 63u) / 64u);

    for (uint candidateIndex = groupId.x;
         candidateIndex < candidateCount;
         candidateIndex += dispatchGroupCount)
    {
        if (groupThreadId == 0u)
        {
            gCLodVirtualShadowExpansionValid = 0u;
            const CLodVirtualShadowPredictiveInvalidationCandidate candidate =
                candidates[candidateIndex];
            const uint clipmapIndex = VsmCandidateSlice(candidate.shadowClipmapIndex);
            if (clipmapIndex < kVsmMaxSliceCount)
            {
                const VsmClipmapInfo clipmapInfo =
                    clipmapInfos[clipmapIndex];
                float2 uvMin;
                float2 uvMax;
                if (VsmClipmapIsLocal(clipmapInfo))
                {
                    if (VsmClipmapIsValid(clipmapInfo) &&
                        CLodProjectSphereToLocalFaceUvBounds(
                            candidate.worldCenterAndRadius.xyz,
                            candidate.worldCenterAndRadius.w,
                            shadowCameras[clipmapIndex],
                            uvMin,
                            uvMax))
                    {
                        gCLodVirtualShadowExpansionCandidate = candidate;
                        gCLodVirtualShadowExpansionLocalUv = float4(saturate(uvMin), saturate(uvMax));
                        gCLodVirtualShadowExpansionValid = 2u;
                    }
                }
                else if (VsmClipmapIsValid(clipmapInfo) &&
                    CLodProjectSphereToShadowUvBounds(
                        candidate.worldCenterAndRadius.xyz,
                        candidate.worldCenterAndRadius.w,
                        shadowCameras[clipmapIndex],
                        uvMin,
                        uvMax))
                {
                    const uint2 logicalPageMin =
                        VsmVirtualPageCoordsFromUv(
                            uvMin,
                            clipmapInfo);
                    const uint2 logicalPageMax =
                        VsmVirtualPageCoordsFromUv(
                            uvMax,
                            clipmapInfo);
                    gCLodVirtualShadowExpansionCandidate = candidate;
                    gCLodVirtualShadowExpansionClipmapInfo = clipmapInfo;
                    gCLodVirtualShadowExpansionPageMin =
                        VsmWrappedPageCoords(
                            logicalPageMin,
                            clipmapInfo);
                    gCLodVirtualShadowExpansionPageExtent =
                        logicalPageMax - logicalPageMin + 1u;
                    gCLodVirtualShadowExpansionValid = 1u;
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();

        if (gCLodVirtualShadowExpansionValid == 1u)
        {
            CLodVirtualShadowExpandCandidatePageRect(
                gCLodVirtualShadowExpansionCandidate,
                gCLodVirtualShadowExpansionClipmapInfo,
                gCLodVirtualShadowExpansionPageMin,
                gCLodVirtualShadowExpansionPageExtent,
                groupThreadId,
                pageTable,
                pageMetadata,
                rawPages,
                rawPageCount);
        }
        else if (gCLodVirtualShadowExpansionValid == 2u)
        {
            // A local light face: the group stood in for its finer ones in the mips whose threshold wants them.
            const uint firstSlice = VsmCandidateSlice(gCLodVirtualShadowExpansionCandidate.shadowClipmapIndex);
            const uint coarsestMip = VsmCandidateCoarsestMip(gCLodVirtualShadowExpansionCandidate.shadowClipmapIndex);
            const float4 faceUv = gCLodVirtualShadowExpansionLocalUv;
            [loop]
            for (uint mip = 0u; mip <= coarsestMip; ++mip)
            {
                const uint pages = VsmLocalMipPagesPerAxis(mip);
                const uint2 origin = VsmLocalMipPageOrigin(mip);
                const uint2 pageMin = origin + min((uint2)(faceUv.xy * (float)pages), (pages - 1u).xx);
                const uint2 pageMax = origin + min((uint2)(faceUv.zw * (float)pages), (pages - 1u).xx);
                CLodVirtualShadowExpandCandidatePageRect(
                    gCLodVirtualShadowExpansionCandidate,
                    clipmapInfos[firstSlice + VsmLocalMipSliceOffset(mip)],
                    pageMin,
                    pageMax - pageMin + 1u,
                    groupThreadId,
                    pageTable,
                    pageMetadata,
                    rawPages,
                    rawPageCount);
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
}

[shader("compute")]
[numthreads(1, 1, 1)]
void CLodVirtualShadowResetFallbackCandidateCountCSMain()
{
    RWStructuredBuffer<uint> candidateCountBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_CANDIDATE_COUNT_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> rawPageCount =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_RAW_PAGE_COUNT_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_EXPAND_PREDICTED_PAGES_STATS_DESCRIPTOR_INDEX];
    const uint appendedCandidateCount = candidateCountBuffer[0];
    const uint emittedRawPageCount = rawPageCount[0];
    statsBuffer[0].upgradeCandidateInputCount = min(
        appendedCandidateCount,
        kCLodVirtualShadowPredictiveCandidateCapacity);
    statsBuffer[0].upgradeCandidateAppendOverflowCount =
        appendedCandidateCount > kCLodVirtualShadowPredictiveCandidateCapacity
        ? appendedCandidateCount - kCLodVirtualShadowPredictiveCandidateCapacity
        : 0u;
    statsBuffer[0].upgradeRawPageCount = min(
        emittedRawPageCount,
        kCLodVirtualShadowPredictiveRawPageCapacity);
    statsBuffer[0].upgradeRawPageOverflowCount =
        emittedRawPageCount > kCLodVirtualShadowPredictiveRawPageCapacity
        ? emittedRawPageCount - kCLodVirtualShadowPredictiveRawPageCapacity
        : 0u;
    statsBuffer[0].cumulativeUpgradeCandidateAppendOverflowCount +=
        statsBuffer[0].upgradeCandidateAppendOverflowCount;
    statsBuffer[0].cumulativeUpgradeQueueOverflowCount +=
        statsBuffer[0].upgradeRawPageOverflowCount;
    candidateCountBuffer[0] = 0u;
}

[shader("compute")]
[numthreads(kVsmMarkTileSize, kVsmMarkTileSize, 1)]
void CLodVirtualShadowBuildMarkTilesCSMain(
    uint3 groupId : SV_GroupID,
    uint3 groupThreadId : SV_GroupThreadID,
    uint groupIndex : SV_GroupIndex)
{
    if (groupIndex == 0u)
    {
        gCLodVirtualShadowMarkTileHasGeometry = 0u;
        gCLodVirtualShadowMarkTileMinDepthBits = 0x7F7FFFFFu;
        gCLodVirtualShadowMarkTileMaxDepthBits = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint2 pixel = groupId.xy * kVsmMarkTileSize + groupThreadId.xy;
    if (pixel.x < CLOD_VIRTUAL_SHADOW_BUILD_MARK_TILES_SCREEN_WIDTH &&
        pixel.y < CLOD_VIRTUAL_SHADOW_BUILD_MARK_TILES_SCREEN_HEIGHT)
    {
        Texture2D<float> depthTexture = VsmHostPrimaryLinearDepth();
        const uint depthBits = asuint(depthTexture[pixel]);
        if (depthBits != 0x7F7FFFFFu)
        {
            InterlockedOr(gCLodVirtualShadowMarkTileHasGeometry, 1u);
            InterlockedMin(gCLodVirtualShadowMarkTileMinDepthBits, depthBits);
            InterlockedMax(gCLodVirtualShadowMarkTileMaxDepthBits, depthBits);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (groupIndex == 0u && gCLodVirtualShadowMarkTileHasGeometry != 0u)
    {
        RWStructuredBuffer<VsmMarkTileWorkItem> tileWorkBuffer =
            ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_BUILD_MARK_TILES_TILE_WORK_DESCRIPTOR_INDEX];
        RWStructuredBuffer<uint> tileCountBuffer =
            ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_BUILD_MARK_TILES_TILE_COUNT_DESCRIPTOR_INDEX];

        uint tileIndex = 0u;
        InterlockedAdd(tileCountBuffer[0], 1u, tileIndex);
        if (tileIndex < CLOD_VIRTUAL_SHADOW_BUILD_MARK_TILES_MAX_TILE_COUNT)
        {
            VsmMarkTileWorkItem tileWorkItem;
            tileWorkItem.tileCoordX = groupId.x;
            tileWorkItem.tileCoordY = groupId.y;
            tileWorkItem.minDepthBits = gCLodVirtualShadowMarkTileMinDepthBits;
            tileWorkItem.maxDepthBits = gCLodVirtualShadowMarkTileMaxDepthBits;
            tileWorkBuffer[tileIndex] = tileWorkItem;
        }
    }
}

[shader("compute")]
[numthreads(128, 1, 1)]
void CLodVirtualShadowMarkBlocksCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    StructuredBuffer<uint> tileCountBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_TILE_COUNT_DESCRIPTOR_INDEX];
    const uint tileCount = tileCountBuffer.Load(0);
    const uint tileIndex = dispatchThreadId.x;
    if (tileIndex >= tileCount)
    {
        return;
    }

    StructuredBuffer<VsmMarkTileWorkItem> tileWorkBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_TILE_WORK_DESCRIPTOR_INDEX];
    StructuredBuffer<VsmMainCameraInfo> compactMainCameraBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::CompactMainCamera)];
    StructuredBuffer<VsmMarkClipmapData> markClipmapDataBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_CLIPMAP_DATA_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> markedBlockMasks = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_MASK_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> markedBlockList = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_LIST_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> markedBlockCountBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_COUNT_DESCRIPTOR_INDEX];

    const VsmMarkTileWorkItem tileWork = tileWorkBuffer[tileIndex];
    const float minDepth = asfloat(tileWork.minDepthBits);
    const float maxDepth = asfloat(tileWork.maxDepthBits);
    if (tileWork.minDepthBits == 0x7F7FFFFFu)
    {
        return;
    }

    const uint activeClipmapCount = CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_ACTIVE_CLIPMAP_COUNT;

    const float2 screenSize = float2(CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_SCREEN_WIDTH, CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_SCREEN_HEIGHT);
    const uint2 tilePixelMin = uint2(tileWork.tileCoordX, tileWork.tileCoordY) * kVsmMarkTileSize;
    const uint2 tilePixelMax = min(
        tilePixelMin + kVsmMarkTileSize,
        uint2(CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_SCREEN_WIDTH, CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_SCREEN_HEIGHT));

    const float2 tileUvMin = float2(tilePixelMin) / screenSize;
    const float2 tileUvMax = float2(tilePixelMax) / screenSize;
    const float2 tileUvCenter = 0.5f * (tileUvMin + tileUvMax);

    const VsmMainCameraInfo mainCamera =
        VsmMarkDepthCamera(compactMainCameraBuffer[0]);

    CLodVirtualShadowMarkLocalFaceBlocks(
        tileUvMin,
        tileUvMax,
        tileUvCenter,
        minDepth,
        maxDepth,
        mainCamera,
        screenSize.y,
        markedBlockMasks,
        markedBlockList,
        markedBlockCountBuffer);
    if (activeClipmapCount == 0u)
    {
        return;
    }

    uint minClipmapIndex = activeClipmapCount - 1u;
    uint maxClipmapIndex = 0u;
#define CLOD_ACCUMULATE_TILE_CLIPMAP(sampleUvValue, depthValue) \
    CLodVirtualShadowAccumulateTileClipmapRange( \
        sampleUvValue, \
        depthValue, \
        mainCamera, \
        markClipmapDataBuffer[0].texelWorldSize, \
        markClipmapDataBuffer[0].directionalLodBias, \
        activeClipmapCount, \
        minClipmapIndex, \
        maxClipmapIndex)

    CLOD_ACCUMULATE_TILE_CLIPMAP(tileUvMin, minDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(float2(tileUvMax.x, tileUvMin.y), minDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(float2(tileUvMin.x, tileUvMax.y), minDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(tileUvMax, minDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(tileUvCenter, minDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(tileUvMin, maxDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(float2(tileUvMax.x, tileUvMin.y), maxDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(float2(tileUvMin.x, tileUvMax.y), maxDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(tileUvMax, maxDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(tileUvCenter, maxDepth);

#undef CLOD_ACCUMULATE_TILE_CLIPMAP

    [loop]
    for (uint clipmapIndex = minClipmapIndex; clipmapIndex <= maxClipmapIndex; ++clipmapIndex)
    {
        const VsmMarkClipmapData clipmapData = markClipmapDataBuffer[clipmapIndex];
        if (!VsmMarkClipmapIsValid(clipmapData))
        {
            continue;
        }

        float2 shadowUvMin = float2(1.0e30f, 1.0e30f);
        float2 shadowUvMax = float2(-1.0e30f, -1.0e30f);
        float minProjectedZ = 1.0e30f;
        float maxProjectedZ = -1.0e30f;
        bool hasClipmapSample = false;

#define CLOD_ACCUMULATE_TILE_BOUNDS(sampleUvValue, depthValue) \
        CLodVirtualShadowAccumulateTileProjectedBoundsForClipmap( \
            sampleUvValue, \
            depthValue, \
            clipmapIndex, \
            mainCamera, \
            markClipmapDataBuffer[0].texelWorldSize, \
            markClipmapDataBuffer[0].directionalLodBias, \
            activeClipmapCount, \
            clipmapData.shadowViewProjection, \
            shadowUvMin, \
            shadowUvMax, \
            minProjectedZ, \
            maxProjectedZ, \
            hasClipmapSample)

        CLOD_ACCUMULATE_TILE_BOUNDS(tileUvMin, minDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(float2(tileUvMax.x, tileUvMin.y), minDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(float2(tileUvMin.x, tileUvMax.y), minDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(tileUvMax, minDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(tileUvCenter, minDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(tileUvMin, maxDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(float2(tileUvMax.x, tileUvMin.y), maxDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(float2(tileUvMin.x, tileUvMax.y), maxDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(tileUvMax, maxDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(tileUvCenter, maxDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(
            tileUvMin,
            CLodVirtualShadowRepresentativeDepthForClipmap(
                tileUvMin,
                minDepth,
                maxDepth,
                mainCamera,
                markClipmapDataBuffer[0].texelWorldSize,
                markClipmapDataBuffer[0].directionalLodBias,
                clipmapIndex));
        CLOD_ACCUMULATE_TILE_BOUNDS(
            float2(tileUvMax.x, tileUvMin.y),
            CLodVirtualShadowRepresentativeDepthForClipmap(
                float2(tileUvMax.x, tileUvMin.y),
                minDepth,
                maxDepth,
                mainCamera,
                markClipmapDataBuffer[0].texelWorldSize,
                markClipmapDataBuffer[0].directionalLodBias,
                clipmapIndex));
        CLOD_ACCUMULATE_TILE_BOUNDS(
            float2(tileUvMin.x, tileUvMax.y),
            CLodVirtualShadowRepresentativeDepthForClipmap(
                float2(tileUvMin.x, tileUvMax.y),
                minDepth,
                maxDepth,
                mainCamera,
                markClipmapDataBuffer[0].texelWorldSize,
                markClipmapDataBuffer[0].directionalLodBias,
                clipmapIndex));
        CLOD_ACCUMULATE_TILE_BOUNDS(
            tileUvMax,
            CLodVirtualShadowRepresentativeDepthForClipmap(
                tileUvMax,
                minDepth,
                maxDepth,
                mainCamera,
                markClipmapDataBuffer[0].texelWorldSize,
                markClipmapDataBuffer[0].directionalLodBias,
                clipmapIndex));
        CLOD_ACCUMULATE_TILE_BOUNDS(
            tileUvCenter,
            CLodVirtualShadowRepresentativeDepthForClipmap(
                tileUvCenter,
                minDepth,
                maxDepth,
                mainCamera,
                markClipmapDataBuffer[0].texelWorldSize,
                markClipmapDataBuffer[0].directionalLodBias,
                clipmapIndex));

#undef CLOD_ACCUMULATE_TILE_BOUNDS

        if (!hasClipmapSample)
        {
            continue;
        }

        if (maxProjectedZ < 0.0f || minProjectedZ > 1.0f)
        {
            continue;
        }

        const float2 pagePaddingUv = 0.5f / max((float)clipmapData.pageTableResolution, 1.0f);
        shadowUvMin = saturate(shadowUvMin - pagePaddingUv);
        shadowUvMax = saturate(shadowUvMax + pagePaddingUv);

        const uint2 logicalPageMin = VsmVirtualPageCoordsFromUv(shadowUvMin, clipmapData);
        const uint2 logicalPageMax = VsmVirtualPageCoordsFromUv(shadowUvMax, clipmapData);

        if (CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_RECEIVER_MASK_ENABLED != 0u)
        {
            const uint receiverSubpagesPerAxis =
                CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_RECEIVER_MASK_ENABLED;
            const uint receiverResolution =
                clipmapData.pageTableResolution * receiverSubpagesPerAxis;
            uint2 receiverSubpageMin =
                VsmReceiverSubpageCoordsFromUv(
                    shadowUvMin, clipmapData.pageTableResolution, receiverSubpagesPerAxis);
            uint2 receiverSubpageMax =
                VsmReceiverSubpageCoordsFromUv(
                    shadowUvMax, clipmapData.pageTableResolution, receiverSubpagesPerAxis);
            // One-subcell conservative dilation protects thin receivers and
            // fractional-page projection boundaries.
            receiverSubpageMin = uint2(
                receiverSubpageMin.x > 0u ? receiverSubpageMin.x - 1u : 0u,
                receiverSubpageMin.y > 0u ? receiverSubpageMin.y - 1u : 0u);
            receiverSubpageMax = min(receiverSubpageMax + 1u, receiverResolution - 1u);
            const uint2 receiverPageMin = receiverSubpageMin / receiverSubpagesPerAxis;
            const uint2 receiverPageMax = receiverSubpageMax / receiverSubpagesPerAxis;

            [loop]
            for (uint pageY = receiverPageMin.y; pageY <= receiverPageMax.y; ++pageY)
            {
                [loop]
                for (uint pageX = receiverPageMin.x; pageX <= receiverPageMax.x; ++pageX)
                {
                    const uint2 pageCoord = uint2(pageX, pageY);
                    const uint2 receiverMask = VsmReceiverMaskForPageRect(
                        receiverSubpageMin,
                        receiverSubpageMax,
                        pageCoord,
                        receiverSubpagesPerAxis);
                    if (any(receiverMask != 0u))
                    {
                        const uint maskIndex = VsmReceiverPageLinearIndex(
                            pageCoord, clipmapIndex);
                        uint ignoredPreviousMask = 0u;
                        if (receiverSubpagesPerAxis == 8u)
                        {
                            RWStructuredBuffer<uint2> receiverSubpageMasks =
                                ResourceDescriptorHeap[
                                    CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_RECEIVER_MASK_DESCRIPTOR_INDEX];
                            InterlockedOr(receiverSubpageMasks[maskIndex].x, receiverMask.x, ignoredPreviousMask);
                            InterlockedOr(receiverSubpageMasks[maskIndex].y, receiverMask.y, ignoredPreviousMask);
                        }
                        else
                        {
                            RWStructuredBuffer<uint> receiverSubpageMasks =
                                ResourceDescriptorHeap[
                                    CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_RECEIVER_MASK_DESCRIPTOR_INDEX];
                            InterlockedOr(receiverSubpageMasks[maskIndex], receiverMask.x, ignoredPreviousMask);
                        }
                    }
                }
            }
        }

        const uint2 logicalBlockMin = VsmBlockCoordFromPageCoord(logicalPageMin);
        const uint2 logicalBlockMax = VsmBlockCoordFromPageCoord(logicalPageMax);

        [loop]
        for (uint blockY = logicalBlockMin.y; blockY <= logicalBlockMax.y; ++blockY)
        {
            [loop]
            for (uint blockX = logicalBlockMin.x; blockX <= logicalBlockMax.x; ++blockX)
            {
                const uint2 blockCoord = uint2(blockX, blockY);
                const uint2 blockOriginPage = VsmBlockOriginFromBlockCoord(blockCoord);
                const uint activeMask = VsmBlockMaskForPageRect(
                    logicalPageMin,
                    logicalPageMax,
                    blockOriginPage);
                if (activeMask == 0u)
                {
                    continue;
                }

                const uint blockLinearIndex = VsmBlockLinearIndex(blockCoord, clipmapIndex);
                uint previousMask = 0u;
                InterlockedOr(markedBlockMasks[blockLinearIndex], activeMask, previousMask);
                if (previousMask == 0u)
                {
                    uint blockListIndex = 0u;
                    InterlockedAdd(markedBlockCountBuffer[0], 1u, blockListIndex);
                    if (blockListIndex < kVsmMaxMarkedBlockCount)
                    {
                        markedBlockList[blockListIndex] = blockLinearIndex;
                    }
                }
            }
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CLodVirtualShadowResolveMarkedBlocksCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    StructuredBuffer<uint> markedBlockMasks = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_RESOLVE_MARKED_BLOCKS_MASK_DESCRIPTOR_INDEX];
    StructuredBuffer<uint> markedBlockList = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_RESOLVE_MARKED_BLOCKS_LIST_DESCRIPTOR_INDEX];
    StructuredBuffer<uint> markedBlockCountBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_RESOLVE_MARKED_BLOCKS_COUNT_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint4> allocationRequests = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_RESOLVE_MARKED_BLOCKS_REQUESTS_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> allocationCountBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_RESOLVE_MARKED_BLOCKS_REQUEST_COUNT_DESCRIPTOR_INDEX];
    RWTexture2DArray<uint> pageTable = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_RESOLVE_MARKED_BLOCKS_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> dirtyFlags = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_RESOLVE_MARKED_BLOCKS_DIRTY_FLAGS_DESCRIPTOR_INDEX];
    RWStructuredBuffer<float4> directionalPageViewInfo = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_RESOLVE_MARKED_BLOCKS_PAGE_VIEW_INFO_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_RESOLVE_MARKED_BLOCKS_STATS_DESCRIPTOR_INDEX];
    StructuredBuffer<VsmMarkClipmapData> markClipmapDataBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_RESOLVE_MARKED_BLOCKS_CLIPMAP_DATA_DESCRIPTOR_INDEX];

    const uint reportedMarkedBlockCount = markedBlockCountBuffer.Load(0u);
    const uint markedBlockCount = reportedMarkedBlockCount < kVsmMaxMarkedBlockCount
        ? reportedMarkedBlockCount : kVsmMaxMarkedBlockCount;
    const uint markedBlockIndex = dispatchThreadId.x;
    if (markedBlockIndex >= markedBlockCount)
    {
        return;
    }

    const uint blockLinearIndex = markedBlockList[markedBlockIndex];
    uint2 blockCoord = uint2(0u, 0u);
    uint clipmapIndex = 0u;
    VsmUnpackBlockLinearIndex(blockLinearIndex, blockCoord, clipmapIndex);
    VsmMarkClipmapData clipmapData = (VsmMarkClipmapData)0;
    uint requestPriorityBase = CLOD_VIRTUAL_SHADOW_RESOLVE_MARKED_BLOCKS_ACTIVE_CLIPMAP_COUNT;
    if (clipmapIndex >= kVsmFirstLocalSlice)
    {
        // A local light face's slice: its pages never scroll, so page table coordinates are the page's own.
        if (clipmapIndex >= kVsmMaxSliceCount)
        {
            return;
        }
        clipmapData.pageTableLayer = clipmapIndex;
        clipmapData.pageTableResolution = kVsmMaxPageTableResolution;
        requestPriorityBase = clipmapIndex + 1u;
    }
    else
    {
        if (clipmapIndex >= CLOD_VIRTUAL_SHADOW_RESOLVE_MARKED_BLOCKS_ACTIVE_CLIPMAP_COUNT)
        {
            return;
        }
        clipmapData = markClipmapDataBuffer[clipmapIndex];
        if (!VsmMarkClipmapIsValid(clipmapData))
        {
            return;
        }
    }

    const uint activeMask = markedBlockMasks[blockLinearIndex];
    if (activeMask == 0u)
    {
        return;
    }

    const uint2 blockOriginPage = VsmBlockOriginFromBlockCoord(blockCoord);
    [unroll]
    for (uint localPageY = 0u; localPageY < kVsmBlockPagesPerAxis; ++localPageY)
    {
        [unroll]
        for (uint localPageX = 0u; localPageX < kVsmBlockPagesPerAxis; ++localPageX)
        {
            const uint2 localPageCoord = uint2(localPageX, localPageY);
            const uint localPageBit = 1u << VsmBlockLocalPageIndex(localPageCoord);
            if ((activeMask & localPageBit) == 0u)
            {
                continue;
            }

            const uint2 logicalPageCoord = blockOriginPage + localPageCoord;
            if (logicalPageCoord.x >= clipmapData.pageTableResolution || logicalPageCoord.y >= clipmapData.pageTableResolution)
            {
                continue;
            }

            CLodMarkVirtualShadowWrappedPage(
                VsmWrappedPageCoords(logicalPageCoord, clipmapData),
                clipmapData.pageTableLayer,
                clipmapData.pageTableResolution,
                CLOD_VIRTUAL_SHADOW_RESOLVE_MARKED_BLOCKS_MAX_REQUEST_COUNT,
                requestPriorityBase,
                VsmPackAbsolutePageTag(
                    logicalPageCoord,
                    clipmapData.unwrappedPageOffsetX,
                    clipmapData.unwrappedPageOffsetY),
                allocationRequests,
                allocationCountBuffer,
                pageTable,
                dirtyFlags,
                directionalPageViewInfo,
                statsBuffer);
        }
    }
}

[shader("compute")]
[numthreads(128, 1, 1)]
void CLodVirtualShadowMarkPagesCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    StructuredBuffer<uint> tileCountBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_TILE_COUNT_DESCRIPTOR_INDEX];
    const uint tileCount = tileCountBuffer.Load(0);
    const uint tileIndex = dispatchThreadId.x;
    if (tileIndex >= tileCount)
    {
        return;
    }

    StructuredBuffer<VsmMarkTileWorkItem> tileWorkBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_TILE_WORK_DESCRIPTOR_INDEX];
    StructuredBuffer<VsmMainCameraInfo> compactMainCameraBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::CompactMainCamera)];
    StructuredBuffer<VsmMarkClipmapData> markClipmapDataBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_CLIPMAP_DATA_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint4> allocationRequests = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_REQUESTS_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> allocationCountBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_REQUEST_COUNT_DESCRIPTOR_INDEX];
    RWTexture2DArray<uint> pageTable = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> dirtyFlags = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_DIRTY_FLAGS_DESCRIPTOR_INDEX];
    RWStructuredBuffer<float4> directionalPageViewInfo = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_PAGE_VIEW_INFO_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_MARK_STATS_DESCRIPTOR_INDEX];

    const VsmMarkTileWorkItem tileWork = tileWorkBuffer[tileIndex];
    const float minDepth = asfloat(tileWork.minDepthBits);
    const float maxDepth = asfloat(tileWork.maxDepthBits);
    if (tileWork.minDepthBits == 0x7F7FFFFFu)
    {
        return;
    }

    const uint activeClipmapCount = CLOD_VIRTUAL_SHADOW_MARK_ACTIVE_CLIPMAP_COUNT;
    if (activeClipmapCount == 0u)
    {
        return;
    }

    const float2 screenSize = float2(CLOD_VIRTUAL_SHADOW_MARK_SCREEN_WIDTH, CLOD_VIRTUAL_SHADOW_MARK_SCREEN_HEIGHT);
    const uint2 tilePixelMin = uint2(tileWork.tileCoordX, tileWork.tileCoordY) * kVsmMarkTileSize;
    const uint2 tilePixelMax = min(
        tilePixelMin + kVsmMarkTileSize,
        uint2(CLOD_VIRTUAL_SHADOW_MARK_SCREEN_WIDTH, CLOD_VIRTUAL_SHADOW_MARK_SCREEN_HEIGHT));

    const float2 tileUvMin = float2(tilePixelMin) / screenSize;
    const float2 tileUvMax = float2(tilePixelMax) / screenSize;
    const float2 tileUvCenter = 0.5f * (tileUvMin + tileUvMax);

    const VsmMainCameraInfo mainCamera =
        VsmMarkDepthCamera(compactMainCameraBuffer[0]);

    uint minClipmapIndex = activeClipmapCount - 1u;
    uint maxClipmapIndex = 0u;
#define CLOD_ACCUMULATE_TILE_CLIPMAP(sampleUvValue, depthValue) \
    CLodVirtualShadowAccumulateTileClipmapRange( \
        sampleUvValue, \
        depthValue, \
        mainCamera, \
        markClipmapDataBuffer[0].texelWorldSize, \
        markClipmapDataBuffer[0].directionalLodBias, \
        activeClipmapCount, \
        minClipmapIndex, \
        maxClipmapIndex)

    CLOD_ACCUMULATE_TILE_CLIPMAP(tileUvMin, minDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(float2(tileUvMax.x, tileUvMin.y), minDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(float2(tileUvMin.x, tileUvMax.y), minDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(tileUvMax, minDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(tileUvCenter, minDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(tileUvMin, maxDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(float2(tileUvMax.x, tileUvMin.y), maxDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(float2(tileUvMin.x, tileUvMax.y), maxDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(tileUvMax, maxDepth);
    CLOD_ACCUMULATE_TILE_CLIPMAP(tileUvCenter, maxDepth);

#undef CLOD_ACCUMULATE_TILE_CLIPMAP

    [loop]
    for (uint clipmapIndex = minClipmapIndex; clipmapIndex <= maxClipmapIndex; ++clipmapIndex)
    {
        const VsmMarkClipmapData clipmapData = markClipmapDataBuffer[clipmapIndex];
        if (!VsmMarkClipmapIsValid(clipmapData))
        {
            continue;
        }

        float2 shadowUvMin = float2(1.0e30f, 1.0e30f);
        float2 shadowUvMax = float2(-1.0e30f, -1.0e30f);
        float minProjectedZ = 1.0e30f;
        float maxProjectedZ = -1.0e30f;
        bool hasClipmapSample = false;

#define CLOD_ACCUMULATE_TILE_BOUNDS(sampleUvValue, depthValue) \
        CLodVirtualShadowAccumulateTileProjectedBoundsForClipmap( \
            sampleUvValue, \
            depthValue, \
            clipmapIndex, \
            mainCamera, \
            markClipmapDataBuffer[0].texelWorldSize, \
            markClipmapDataBuffer[0].directionalLodBias, \
            activeClipmapCount, \
            clipmapData.shadowViewProjection, \
            shadowUvMin, \
            shadowUvMax, \
            minProjectedZ, \
            maxProjectedZ, \
            hasClipmapSample)

        CLOD_ACCUMULATE_TILE_BOUNDS(tileUvMin, minDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(float2(tileUvMax.x, tileUvMin.y), minDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(float2(tileUvMin.x, tileUvMax.y), minDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(tileUvMax, minDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(tileUvCenter, minDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(tileUvMin, maxDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(float2(tileUvMax.x, tileUvMin.y), maxDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(float2(tileUvMin.x, tileUvMax.y), maxDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(tileUvMax, maxDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(tileUvCenter, maxDepth);
        CLOD_ACCUMULATE_TILE_BOUNDS(
            tileUvMin,
            CLodVirtualShadowRepresentativeDepthForClipmap(
                tileUvMin,
                minDepth,
                maxDepth,
                mainCamera,
                markClipmapDataBuffer[0].texelWorldSize,
                markClipmapDataBuffer[0].directionalLodBias,
                clipmapIndex));
        CLOD_ACCUMULATE_TILE_BOUNDS(
            float2(tileUvMax.x, tileUvMin.y),
            CLodVirtualShadowRepresentativeDepthForClipmap(
                float2(tileUvMax.x, tileUvMin.y),
                minDepth,
                maxDepth,
                mainCamera,
                markClipmapDataBuffer[0].texelWorldSize,
                markClipmapDataBuffer[0].directionalLodBias,
                clipmapIndex));
        CLOD_ACCUMULATE_TILE_BOUNDS(
            float2(tileUvMin.x, tileUvMax.y),
            CLodVirtualShadowRepresentativeDepthForClipmap(
                float2(tileUvMin.x, tileUvMax.y),
                minDepth,
                maxDepth,
                mainCamera,
                markClipmapDataBuffer[0].texelWorldSize,
                markClipmapDataBuffer[0].directionalLodBias,
                clipmapIndex));
        CLOD_ACCUMULATE_TILE_BOUNDS(
            tileUvMax,
            CLodVirtualShadowRepresentativeDepthForClipmap(
                tileUvMax,
                minDepth,
                maxDepth,
                mainCamera,
                markClipmapDataBuffer[0].texelWorldSize,
                markClipmapDataBuffer[0].directionalLodBias,
                clipmapIndex));
        CLOD_ACCUMULATE_TILE_BOUNDS(
            tileUvCenter,
            CLodVirtualShadowRepresentativeDepthForClipmap(
                tileUvCenter,
                minDepth,
                maxDepth,
                mainCamera,
                markClipmapDataBuffer[0].texelWorldSize,
                markClipmapDataBuffer[0].directionalLodBias,
                clipmapIndex));

#undef CLOD_ACCUMULATE_TILE_BOUNDS

        if (!hasClipmapSample)
        {
            continue;
        }

        if (maxProjectedZ < 0.0f || minProjectedZ > 1.0f)
        {
            continue;
        }

        const float2 pagePaddingUv = 0.5f / max((float)clipmapData.pageTableResolution, 1.0f);
        shadowUvMin = saturate(shadowUvMin - pagePaddingUv);
        shadowUvMax = saturate(shadowUvMax + pagePaddingUv);

        const uint2 logicalPageMin = VsmVirtualPageCoordsFromUv(shadowUvMin, clipmapData);
        const uint2 logicalPageMax = VsmVirtualPageCoordsFromUv(shadowUvMax, clipmapData);
        for (uint pageY = logicalPageMin.y; pageY <= logicalPageMax.y; ++pageY)
        {
            for (uint pageX = logicalPageMin.x; pageX <= logicalPageMax.x; ++pageX)
            {
                CLodMarkVirtualShadowWrappedPage(
                    VsmWrappedPageCoords(uint2(pageX, pageY), clipmapData),
                    clipmapData.pageTableLayer,
                    clipmapData.pageTableResolution,
                    CLOD_VIRTUAL_SHADOW_MARK_MAX_REQUEST_COUNT,
                    activeClipmapCount,
                    VsmPackAbsolutePageTag(
                        uint2(pageX, pageY),
                        clipmapData.unwrappedPageOffsetX,
                        clipmapData.unwrappedPageOffsetY),
                    allocationRequests,
                    allocationCountBuffer,
                    pageTable,
                    dirtyFlags,
                    directionalPageViewInfo,
                    statsBuffer);
            }
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CLodVirtualShadowInvalidateBoundsCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    ConstantBuffer<VsmFrameConstants> perFrameBuffer = VsmHostFrameConstants();
    StructuredBuffer<VsmCompactShadowCameraInfo> shadowCameras =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::CompactShadowCameras)];
    StructuredBuffer<VsmClipmapInfo> clipmapInfos =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_CLIPMAP_INFO_DESCRIPTOR_INDEX];
    RWTexture2DArray<uint> pageTable = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> dirtyFlags = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_DIRTY_FLAGS_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint4> pageMetadata = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_PAGE_METADATA_DESCRIPTOR_INDEX];
    RWStructuredBuffer<float4> directionalPageViewInfo = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_PAGE_VIEW_INFO_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_STATS_DESCRIPTOR_INDEX];

    const uint inputIndex = dispatchThreadId.x;
    const uint clipmapCount = min(CLOD_VIRTUAL_SHADOW_INVALIDATE_CLIPMAP_COUNT, kVsmClipmapCount);
    if (CLOD_VIRTUAL_SHADOW_INVALIDATE_ALL_ACTIVE_CLIPMAPS != 0u)
    {
        const uint pagesPerClip = CLOD_VIRTUAL_SHADOW_INVALIDATE_PAGE_TABLE_RESOLUTION * CLOD_VIRTUAL_SHADOW_INVALIDATE_PAGE_TABLE_RESOLUTION;
        const uint clipmapIndex = inputIndex / pagesPerClip;
        if (clipmapIndex >= clipmapCount || !VsmClipmapIsValid(clipmapInfos[clipmapIndex]))
        {
            return;
        }
        const uint localPageIndex = inputIndex % pagesPerClip;
        const uint2 pageCoords = uint2(
            localPageIndex % CLOD_VIRTUAL_SHADOW_INVALIDATE_PAGE_TABLE_RESOLUTION,
            localPageIndex / CLOD_VIRTUAL_SHADOW_INVALIDATE_PAGE_TABLE_RESOLUTION);
        const VsmClipmapInfo clipmapInfo = clipmapInfos[clipmapIndex];
        CLodInvalidateVirtualShadowWrappedPage(
            pageCoords,
            clipmapInfo.pageTableLayer,
            clipmapInfo.pageTableResolution,
            VsmHostFrameIndex(perFrameBuffer),
            CLodDirectionalShadowPageViewRow(shadowCameras[clipmapIndex]),
            pageTable,
            dirtyFlags,
            pageMetadata,
            directionalPageViewInfo,
            statsBuffer,
            kCLodVirtualShadowInvalidationStatsReasonCurrentBounds);
        return;
    }

    if (inputIndex >= CLOD_VIRTUAL_SHADOW_INVALIDATE_BOUNDS_COUNT)
    {
        return;
    }
    StructuredBuffer<CLodVirtualShadowBoundsInvalidationInput> boundsInputs =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_BOUNDS_DESCRIPTOR_INDEX];
    const CLodVirtualShadowBoundsInvalidationInput input = boundsInputs[inputIndex];
    CLodInvalidateVirtualShadowSphere(
        input.centerRadius.xyz,
        input.centerRadius.w,
        clipmapCount,
        input.clipmapMask,
        VsmHostFrameIndex(perFrameBuffer),
        kCLodVirtualShadowInvalidationStatsReasonCurrentBounds,
        shadowCameras,
        clipmapInfos,
        pageTable,
        dirtyFlags,
        pageMetadata,
        directionalPageViewInfo,
        statsBuffer);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CLodVirtualShadowBuildPageListsCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    Texture2DArray<uint> pageTable = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_BUILD_PAGE_LISTS_PAGE_TABLE_DESCRIPTOR_INDEX];
    StructuredBuffer<uint4> pageMetadata = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_BUILD_PAGE_LISTS_PAGE_METADATA_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> freePhysicalPages = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_BUILD_PAGE_LISTS_FREE_PAGES_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> reusablePhysicalPages = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_BUILD_PAGE_LISTS_REUSABLE_PAGES_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint4> pageListHeader = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_BUILD_PAGE_LISTS_HEADER_DESCRIPTOR_INDEX];
    StructuredBuffer<uint> allocationCount =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_BUILD_PAGE_LISTS_ALLOCATION_COUNT_DESCRIPTOR_INDEX];

    if (dispatchThreadId.x == 0u)
    {
        pageListHeader[0] = uint4(0u, 0u, 0u, 0u);
    }
    GroupMemoryBarrierWithGroupSync();
    if (allocationCount[0] == 0u)
    {
        return;
    }

    for (uint physicalPageIndex = dispatchThreadId.x;
        physicalPageIndex < CLOD_VIRTUAL_SHADOW_BUILD_PAGE_LISTS_PHYSICAL_PAGE_COUNT;
        physicalPageIndex += 64u)
    {
        const uint4 meta = pageMetadata[physicalPageIndex];
        const uint metaFlags = meta.z;
        const bool appendFree = (metaFlags & kVsmPhysicalPageResidentFlag) == 0u;
        if (appendFree)
        {
            uint freeIndex = 0u;
            bool freeIndexValid = false;
            CLodVirtualShadowWaveReservePageListSlot(
                pageListHeader,
                0u,
                CLOD_VIRTUAL_SHADOW_BUILD_PAGE_LISTS_PHYSICAL_PAGE_COUNT,
                true,
                freeIndex,
                freeIndexValid);
            if (freeIndexValid)
            {
                freePhysicalPages[freeIndex] = physicalPageIndex;
            }

            continue;
        }

        const uint ownerVirtualAddress = meta.x;
        const uint ownerClipmapIndex = meta.w;
        const uint ownerPageX = ownerVirtualAddress % CLOD_VIRTUAL_SHADOW_BUILD_PAGE_LISTS_PAGE_TABLE_RESOLUTION;
        const uint ownerPageY = ownerVirtualAddress / CLOD_VIRTUAL_SHADOW_BUILD_PAGE_LISTS_PAGE_TABLE_RESOLUTION;
        bool visitedThisFrame = false;
        if (ownerClipmapIndex < kVsmMaxSliceCount &&
            ownerPageY < CLOD_VIRTUAL_SHADOW_BUILD_PAGE_LISTS_PAGE_TABLE_RESOLUTION)
        {
            const uint pageEntry = pageTable.Load(int4(ownerPageX, ownerPageY, ownerClipmapIndex, 0));
            visitedThisFrame =
                (pageEntry & (kVsmAllocatedMask | kVsmVisitedMask)) ==
                    (kVsmAllocatedMask | kVsmVisitedMask) &&
                (pageEntry & kVsmPhysicalPageIndexMask) == physicalPageIndex;
        }

        const bool appendReusable = !visitedThisFrame;
        if (appendReusable)
        {
            uint reusableIndex = 0u;
            bool reusableIndexValid = false;
            CLodVirtualShadowWaveReservePageListSlot(
                pageListHeader,
                1u,
                CLOD_VIRTUAL_SHADOW_BUILD_PAGE_LISTS_PHYSICAL_PAGE_COUNT,
                true,
                reusableIndex,
                reusableIndexValid);
            if (reusableIndexValid)
            {
                reusablePhysicalPages[reusableIndex] = physicalPageIndex;
            }
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CLodVirtualShadowAllocatePagesCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    ConstantBuffer<VsmFrameConstants> perFrameBuffer = VsmHostFrameConstants();
    StructuredBuffer<uint4> allocationRequests = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ALLOCATE_REQUESTS_DESCRIPTOR_INDEX];
    StructuredBuffer<uint> allocationCountBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ALLOCATE_REQUEST_COUNT_DESCRIPTOR_INDEX];
    RWTexture2DArray<uint> pageTable = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ALLOCATE_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint4> pageMetadata = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ALLOCATE_PAGE_METADATA_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> dirtyFlags = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ALLOCATE_DIRTY_FLAGS_DESCRIPTOR_INDEX];
    StructuredBuffer<uint> freePhysicalPages = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ALLOCATE_FREE_PAGES_DESCRIPTOR_INDEX];
    StructuredBuffer<uint> reusablePhysicalPages = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ALLOCATE_REUSABLE_PAGES_DESCRIPTOR_INDEX];
    StructuredBuffer<uint4> pageListHeader = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ALLOCATE_PAGE_LIST_HEADER_DESCRIPTOR_INDEX];
    StructuredBuffer<VsmClipmapInfo> clipmapInfos = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ALLOCATE_CLIPMAP_INFO_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ALLOCATE_STATS_DESCRIPTOR_INDEX];

    const uint requestIndex = dispatchThreadId.x;
    const uint requestCount = allocationCountBuffer.Load(0);
    const uint totalBudget = CLOD_VIRTUAL_SHADOW_ALLOCATE_PAGE_RENDER_BUDGET;
    if (requestIndex == 0u)
    {
        statsBuffer[0].configuredPageRenderBudget = totalBudget;
    }
    if (requestIndex >= requestCount)
    {
        return;
    }
    const uint reportedFreePageCount = pageListHeader[0].x;
    const uint reportedReusablePageCount = pageListHeader[0].y;
    const uint freePageCount = reportedFreePageCount < CLOD_VIRTUAL_SHADOW_ALLOCATE_PHYSICAL_PAGE_COUNT
        ? reportedFreePageCount : CLOD_VIRTUAL_SHADOW_ALLOCATE_PHYSICAL_PAGE_COUNT;
    const uint reusablePageCount = reportedReusablePageCount < CLOD_VIRTUAL_SHADOW_ALLOCATE_PHYSICAL_PAGE_COUNT
        ? reportedReusablePageCount : CLOD_VIRTUAL_SHADOW_ALLOCATE_PHYSICAL_PAGE_COUNT;

    uint selectedPhysicalPageIndex = CLOD_VIRTUAL_SHADOW_ALLOCATE_PHYSICAL_PAGE_COUNT;
    if (requestIndex < freePageCount)
    {
        selectedPhysicalPageIndex = freePhysicalPages[requestIndex];
    }
    else if ((requestIndex - freePageCount) < reusablePageCount)
    {
        selectedPhysicalPageIndex = reusablePhysicalPages[requestIndex - freePageCount];
    }
    else
    {
        return;
    }

    const uint4 request = allocationRequests[requestIndex];
    const uint virtualAddress = request.x;
    const uint clipmapIndex = request.y;
    if (clipmapIndex >= CLOD_VIRTUAL_SHADOW_ALLOCATE_CLIPMAP_COUNT)
    {
        return;
    }

    const uint pageX = virtualAddress % CLOD_VIRTUAL_SHADOW_ALLOCATE_PAGE_TABLE_RESOLUTION;
    const uint pageY = virtualAddress / CLOD_VIRTUAL_SHADOW_ALLOCATE_PAGE_TABLE_RESOLUTION;
    if (pageY >= CLOD_VIRTUAL_SHADOW_ALLOCATE_PAGE_TABLE_RESOLUTION ||
        selectedPhysicalPageIndex >= CLOD_VIRTUAL_SHADOW_ALLOCATE_PHYSICAL_PAGE_COUNT)
    {
        return;
    }

    // A new mapping has no valid contents. Reserve its normal admission ticket
    // before changing either owner so every allocated page is guaranteed to be
    // cleared and rasterized in this frame. This also makes allocation and
    // retry admission share one normal budget instead of allowing allocation
    // to create deferred mappings whose physical contents belong to an old
    // virtual page.
    uint normalTicket = 0u;
    InterlockedAdd(statsBuffer[0].normalEligiblePageCount, 1u, normalTicket);
    if (totalBudget != 0u && normalTicket >= totalBudget)
    {
        InterlockedAdd(statsBuffer[0].normalDeferredPageCount, 1u);
        return;
    }

    const uint4 previousMeta = pageMetadata[selectedPhysicalPageIndex];
    if ((previousMeta.z & kVsmPhysicalPageResidentFlag) != 0u &&
        (previousMeta.x != virtualAddress || previousMeta.w != clipmapIndex))
    {
        const uint previousVirtualAddress = previousMeta.x;
        const uint previousClipmapIndex = previousMeta.w;
        const uint previousPageX = previousVirtualAddress % CLOD_VIRTUAL_SHADOW_ALLOCATE_PAGE_TABLE_RESOLUTION;
        const uint previousPageY = previousVirtualAddress / CLOD_VIRTUAL_SHADOW_ALLOCATE_PAGE_TABLE_RESOLUTION;
        if (previousPageY < CLOD_VIRTUAL_SHADOW_ALLOCATE_PAGE_TABLE_RESOLUTION &&
            previousClipmapIndex < CLOD_VIRTUAL_SHADOW_ALLOCATE_CLIPMAP_COUNT)
        {
            pageTable[uint3(previousPageX, previousPageY, previousClipmapIndex)] = 0u;
        }
    }

    const uint pageEntry = selectedPhysicalPageIndex |
        kVsmAllocatedMask |
        kVsmDirtyMask |
        kVsmVisitedMask |
        kVsmAdmittedThisFrameMask;
    pageTable[uint3(pageX, pageY, clipmapIndex)] = pageEntry;
    const uint nextAllocationGeneration =
        VsmPhysicalPageAllocationGeneration(previousMeta.z) + 1u;
    pageMetadata[selectedPhysicalPageIndex] = uint4(
        virtualAddress,
        0u,
        VsmPhysicalPageMetadataFlags(nextAllocationGeneration, true),
        clipmapIndex);
    InterlockedOr(dirtyFlags[selectedPhysicalPageIndex >> 5u], 1u << (selectedPhysicalPageIndex & 31u));
    InterlockedAdd(statsBuffer[0].admittedPageCount, 1u);
    InterlockedAdd(statsBuffer[0].normalAdmittedPageCount, 1u);
    InterlockedAdd(statsBuffer[0].newlyAllocatedPageCount, 1u);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CLodVirtualShadowApplyExactUpgradesCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    StructuredBuffer<CLodVirtualShadowUpgradeInvalidationInput> inputs =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_APPLY_UPGRADES_INPUTS_DESCRIPTOR_INDEX];
    RWTexture2DArray<uint> pageTable =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_APPLY_UPGRADES_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint4> pageMetadata =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_APPLY_UPGRADES_PAGE_METADATA_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> dirtyFlags =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_APPLY_UPGRADES_DIRTY_FLAGS_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_APPLY_UPGRADES_STATS_DESCRIPTOR_INDEX];
    const uint inputIndex = dispatchThreadId.x;
    const uint inputCount = CLOD_VIRTUAL_SHADOW_APPLY_UPGRADES_INPUT_COUNT;
    if (inputIndex == 0u)
    {
        InterlockedAdd(
            statsBuffer[0].upgradeInvalidationInputCount,
            inputCount);
        InterlockedAdd(
            statsBuffer[0].cumulativeUpgradeInvalidationInputCount,
            inputCount);
    }
    if (inputIndex >= inputCount)
    {
        return;
    }

    const CLodVirtualShadowUpgradeInvalidationInput input = inputs[inputIndex];
    if (input.physicalPageIndex >= kVsmMaxPhysicalPageCount ||
        input.ownerClipmapIndex >= CLOD_VIRTUAL_SHADOW_APPLY_UPGRADES_CLIPMAP_COUNT ||
        input.ownerVirtualAddress >=
            kVsmMaxPageTableResolution *
            kVsmMaxPageTableResolution)
    {
        InterlockedAdd(statsBuffer[0].upgradeInvalidationRejectedInputCount, 1u);
        return;
    }

    const uint4 meta = pageMetadata[input.physicalPageIndex];
    if ((meta.z & kVsmPhysicalPageResidentFlag) == 0u ||
        meta.x != input.ownerVirtualAddress ||
        meta.w != input.ownerClipmapIndex)
    {
        InterlockedAdd(statsBuffer[0].upgradeInvalidationRejectedInputCount, 1u);
        return;
    }
    if (VsmPhysicalPageAllocationGeneration(meta.z) !=
        input.allocationGeneration)
    {
        InterlockedAdd(statsBuffer[0].upgradeInvalidationRejectedInputCount, 1u);
        return;
    }
    const uint2 wrappedPageCoords = uint2(
        input.ownerVirtualAddress % kVsmMaxPageTableResolution,
        input.ownerVirtualAddress / kVsmMaxPageTableResolution);
    const uint3 pageCoords = uint3(wrappedPageCoords, input.ownerClipmapIndex);
    uint previousEntry = 0u;
    InterlockedOr(
        pageTable[pageCoords],
        kVsmDirtyMask | kVsmUpgradePendingMask,
        previousEntry);
    if ((previousEntry & (kVsmAllocatedMask |
            kVsmContentValidMask)) !=
        (kVsmAllocatedMask |
            kVsmContentValidMask) ||
        (previousEntry & kVsmPhysicalPageIndexMask) !=
            input.physicalPageIndex)
    {
        InterlockedAdd(statsBuffer[0].upgradeInvalidationRejectedInputCount, 1u);
        return;
    }
    InterlockedOr(
        dirtyFlags[input.physicalPageIndex >> 5u],
        1u << (input.physicalPageIndex & 31u));
    InterlockedAdd(statsBuffer[0].upgradeInvalidationAllocatedPageTouchCount, 1u);
    InterlockedAdd(
        statsBuffer[0].cumulativeUpgradeInvalidationAllocatedPageTouchCount,
        1u);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CLodVirtualShadowAdmitPagesCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint resolution = CLOD_VIRTUAL_SHADOW_ADMIT_PAGE_TABLE_RESOLUTION;
    const uint virtualAddress = dispatchThreadId.x;
    if (virtualAddress >= resolution * resolution)
    {
        return;
    }

    RWTexture2DArray<uint> pageTable =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ADMIT_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> dirtyFlags =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ADMIT_DIRTY_FLAGS_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ADMIT_STATS_DESCRIPTOR_INDEX];

    const uint2 pageCoords = uint2(virtualAddress % resolution, virtualAddress / resolution);
    const uint3 tableCoords = uint3(pageCoords, CLOD_VIRTUAL_SHADOW_ADMIT_CLIPMAP_INDEX);
    if (virtualAddress == 0u &&
        CLOD_VIRTUAL_SHADOW_ADMIT_CLIPMAP_INDEX == 0u &&
        CLOD_VIRTUAL_SHADOW_ADMIT_UPGRADE_PHASE != 0u)
    {
        // Admission always dispatches, unlike indirect allocation.  Publish
        // configured budgets here so idle frames do not misleadingly report
        // them as unlimited after the per-frame stats reset.
        statsBuffer[0].configuredPageRenderBudget =
            CLOD_VIRTUAL_SHADOW_ADMIT_NORMAL_BUDGET;
        statsBuffer[0].configuredUpgradePageRenderBudget =
            CLOD_VIRTUAL_SHADOW_ADMIT_UPGRADE_BUDGET;
    }
    const uint pageEntry = pageTable[tableCoords];
    if ((pageEntry & (kVsmAllocatedMask | kVsmDirtyMask)) !=
        (kVsmAllocatedMask | kVsmDirtyMask))
    {
        return;
    }
    // A wrapped table coordinate is only meaningful after the current mark
    // traversal has visited it and refreshed its absolute page tag/view row.
    // Admitting an old, unvisited dirty entry lets current-camera raster data
    // overwrite a cached page that still advertises its previous semantic tag.
    if ((pageEntry & kVsmVisitedMask) == 0u)
    {
        const uint physicalPageIndex =
            pageEntry & kVsmPhysicalPageIndexMask;
        InterlockedAnd(
            dirtyFlags[physicalPageIndex >> 5u],
            ~(1u << (physicalPageIndex & 31u)));
        return;
    }
    // Fresh mappings reserve their normal admission ticket during allocation.
    // Do not count or admit them a second time during the page-table scan.
    if ((pageEntry & kVsmAdmittedThisFrameMask) != 0u)
    {
        return;
    }

    const bool upgrade = (pageEntry & kVsmUpgradePendingMask) != 0u;
    if (upgrade != (CLOD_VIRTUAL_SHADOW_ADMIT_UPGRADE_PHASE != 0u))
    {
        return;
    }

    uint classTicket = 0u;
    if (upgrade)
    {
        // A page rendered within the cooldown waits, still pending, without taking a ticket: the refinements that
        // stream in meanwhile share its next render instead of each rendering it again.
        const uint cooldownFrames = CLOD_VIRTUAL_SHADOW_ADMIT_UPGRADE_COOLDOWN_FRAMES;
        if (cooldownFrames != 0u)
        {
            RWStructuredBuffer<uint4> pageMetadata =
                ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_ADMIT_PAGE_METADATA_DESCRIPTOR_INDEX];
            ConstantBuffer<VsmFrameConstants> perFrameBuffer =
                VsmHostFrameConstants();
            const uint physicalPageIndex = pageEntry & kVsmPhysicalPageIndexMask;
            // The frame the page was last cleared or rendered (CLodVirtualShadowClearPhysicalPagesCSMain, the stamp).
            const uint lastRenderFrame = pageMetadata[physicalPageIndex].y & ~kVsmClearEpochPendingMask;
            const uint currentFrame = VsmHostFrameIndex(perFrameBuffer) & ~kVsmClearEpochPendingMask;
            if (((currentFrame - lastRenderFrame) & ~kVsmClearEpochPendingMask) < cooldownFrames)
            {
                InterlockedAdd(statsBuffer[0].upgradeCooldownDeferredPageCount, 1u);
                InterlockedAnd(dirtyFlags[physicalPageIndex >> 5u], ~(1u << (physicalPageIndex & 31u)));
                return;
            }
        }
        InterlockedAdd(statsBuffer[0].upgradeEligiblePageCount, 1u, classTicket);
        if (CLOD_VIRTUAL_SHADOW_ADMIT_UPGRADE_BUDGET != 0u &&
            classTicket >= CLOD_VIRTUAL_SHADOW_ADMIT_UPGRADE_BUDGET)
        {
            InterlockedAdd(statsBuffer[0].upgradeDeferredPageCount, 1u);
            const uint physicalPageIndex = pageEntry & kVsmPhysicalPageIndexMask;
            InterlockedAnd(dirtyFlags[physicalPageIndex >> 5u], ~(1u << (physicalPageIndex & 31u)));
            return;
        }
    }
    else
    {
        InterlockedAdd(statsBuffer[0].normalEligiblePageCount, 1u, classTicket);
        if (CLOD_VIRTUAL_SHADOW_ADMIT_NORMAL_BUDGET != 0u &&
            classTicket >= CLOD_VIRTUAL_SHADOW_ADMIT_NORMAL_BUDGET)
        {
            InterlockedAdd(statsBuffer[0].normalDeferredPageCount, 1u);
            const uint physicalPageIndex = pageEntry & kVsmPhysicalPageIndexMask;
            InterlockedAnd(dirtyFlags[physicalPageIndex >> 5u], ~(1u << (physicalPageIndex & 31u)));
            return;
        }
    }

    uint ignored = 0u;
    InterlockedOr(pageTable[tableCoords], kVsmAdmittedThisFrameMask, ignored);
    // Budget deferral deliberately removes this bit so the clear pass preserves
    // the page's cached contents. Restore it whenever the page is admitted on a
    // later frame; otherwise rasterization depth-mins into those old contents.
    const uint admittedPhysicalPageIndex =
        pageEntry & kVsmPhysicalPageIndexMask;
    InterlockedOr(
        dirtyFlags[admittedPhysicalPageIndex >> 5u],
        1u << (admittedPhysicalPageIndex & 31u));
    InterlockedAdd(statsBuffer[0].admittedPageCount, 1u);
    if (upgrade)
    {
        InterlockedAdd(statsBuffer[0].upgradeAdmittedPageCount, 1u);
        InterlockedAdd(statsBuffer[0].cumulativeUpgradePageAdmittedCount, 1u);
    }
    else
    {
        InterlockedAdd(statsBuffer[0].normalAdmittedPageCount, 1u);
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CLodVirtualShadowBuildDirtyHierarchyCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (dispatchThreadId.z >= CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_CLIPMAP_COUNT)
    {
        return;
    }

    const uint dstResolution = (CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_SOURCE_IS_PAGE_TABLE != 0u)
        ? CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_SOURCE_RESOLUTION
        : max(CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_SOURCE_RESOLUTION >> 1u, 1u);
    if (dispatchThreadId.x >= dstResolution || dispatchThreadId.y >= dstResolution)
    {
        return;
    }

    RWTexture2DArray<uint> destTexture = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_DEST_DESCRIPTOR_INDEX];
    uint dirtyValue = 0u;

    if (CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_SOURCE_IS_PAGE_TABLE != 0u)
    {
        // The page table is stored in wrapped (toroidal) coordinate space, but the
        // dirty hierarchy must be in logical (camera-projected) space so that the
        // sphere-vs-hierarchy culling query, which uses camera-derived UVs, samples
        // the correct texels.  Map the logical thread position to wrapped page coords
        // before reading the page table (matching Timberdoodle's gen_dirty_bit_hiz).
        Texture2DArray<uint> sourceTexture = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_SOURCE_DESCRIPTOR_INDEX];
        StructuredBuffer<VsmClipmapInfo> clipmapInfos =
            ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_CLIPMAP_INFO_DESCRIPTOR_INDEX];
        const VsmClipmapInfo clipmapInfo = clipmapInfos[dispatchThreadId.z];
        const uint2 wrappedCoords = VsmWrappedPageCoords(dispatchThreadId.xy, clipmapInfo);
        const uint srcValue = sourceTexture.Load(int4(wrappedCoords, dispatchThreadId.z, 0));
        dirtyValue =
            (VsmPageEntryCanRaster(srcValue)
                ? kVsmHierarchyStaticMask : 0u) |
            (VsmPageEntryIsDynamicActive(srcValue)
                ? kVsmHierarchyDynamicMask : 0u);
    }
    else
    {
        RWTexture2DArray<uint> sourceTexture = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_SOURCE_DESCRIPTOR_INDEX];
        const uint2 srcBase = dispatchThreadId.xy * 2u;
        [unroll]
        for (uint offsetY = 0u; offsetY < 2u; ++offsetY)
        {
            [unroll]
            for (uint offsetX = 0u; offsetX < 2u; ++offsetX)
            {
                const uint srcX = min(srcBase.x + offsetX, CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_SOURCE_RESOLUTION - 1u);
                const uint srcY = min(srcBase.y + offsetY, CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_SOURCE_RESOLUTION - 1u);
                const uint srcValue = sourceTexture[uint3(srcX, srcY, dispatchThreadId.z)];
                dirtyValue |= srcValue;
            }
        }
    }

    destTexture[dispatchThreadId] = dirtyValue;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CLodVirtualShadowClearDirtyBitsCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (dispatchThreadId.z >= kVsmMaxSliceCount ||
        dispatchThreadId.x >= CLOD_VIRTUAL_SHADOW_CLEAR_DIRTY_BITS_PAGE_TABLE_RESOLUTION ||
        dispatchThreadId.y >= CLOD_VIRTUAL_SHADOW_CLEAR_DIRTY_BITS_PAGE_TABLE_RESOLUTION)
    {
        return;
    }

    RWTexture2DArray<uint> pageTable = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_CLEAR_DIRTY_BITS_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> dirtyFlags =
        ResourceDescriptorHeap[
            CLOD_VIRTUAL_SHADOW_CLEAR_DIRTY_BITS_DIRTY_FLAGS_DESCRIPTOR_INDEX];
    const uint3 pageCoords = dispatchThreadId;
    uint pageEntry = pageTable[pageCoords];
    if ((pageEntry & kVsmAllocatedMask) == 0u)
    {
        return;
    }

    uint ignoredPrev = 0u;
    if ((pageEntry & kVsmRerenderedThisFrameMask) == 0u)
    {
        // Admission is a one-frame raster permission.  A page that emitted no
        // depth remains dirty for retry, but must compete for the next frame's
        // budget instead of rasterizing indefinitely outside the scheduler.
        if ((pageEntry & kVsmAdmittedThisFrameMask) != 0u)
        {
            InterlockedAnd(
                pageTable[pageCoords],
                ~(kVsmAdmittedThisFrameMask |
                    kVsmContentValidMask),
                ignoredPrev);
        }
        return;
    }

    RWStructuredBuffer<VsmStats> statsBuffer =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_CLEAR_DIRTY_BITS_STATS_DESCRIPTOR_INDEX];
    const uint physicalPageIndex =
        pageEntry & kVsmPhysicalPageIndexMask;
    const uint retryBit =
        1u << (physicalPageIndex & 31u);
    const bool dependencyCaptureRetry =
        (dirtyFlags[physicalPageIndex >> 5u] & retryBit) != 0u;
    if ((pageEntry & kVsmUpgradePendingMask) != 0u)
    {
        InterlockedAdd(statsBuffer[0].upgradeRenderedPageCount, 1u);
        InterlockedAdd(statsBuffer[0].cumulativeUpgradePageRenderedCount, 1u);
    }
    else
    {
        InterlockedAdd(statsBuffer[0].normalRenderedPageCount, 1u);
    }
    const uint completedClearMask =
        kVsmAdmittedThisFrameMask |
        kVsmUpgradePendingMask |
        (dependencyCaptureRetry ? 0u : kVsmDirtyMask);
    InterlockedAnd(pageTable[pageCoords], ~completedClearMask, ignoredPrev);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CLodVirtualShadowBuildActiveBlocksCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint blockLinearIndex = dispatchThreadId.x;
    if (blockLinearIndex >= CLOD_VSM_BUILD_ACTIVE_BLOCKS_COUNT)
    {
        return;
    }

    uint2 blockCoord;
    uint clipmapIndex;
    VsmUnpackBlockLinearIndex(blockLinearIndex, blockCoord, clipmapIndex);

    RWStructuredBuffer<uint> output =
        ResourceDescriptorHeap[CLOD_VSM_BUILD_ACTIVE_BLOCKS_OUTPUT_DESCRIPTOR_INDEX];
    StructuredBuffer<VsmClipmapInfo> clipmapInfos =
        ResourceDescriptorHeap[CLOD_VSM_BUILD_ACTIVE_BLOCKS_CLIPMAP_INFO_DESCRIPTOR_INDEX];
    const VsmClipmapInfo clipmapInfo = clipmapInfos[clipmapIndex];
    const uint blocksPerAxis =
        (clipmapInfo.pageTableResolution + kVsmBlockPagesPerAxis - 1u) /
        kVsmBlockPagesPerAxis;
    if (!VsmClipmapIsValid(clipmapInfo) ||
        blockCoord.x >= blocksPerAxis ||
        blockCoord.y >= blocksPerAxis)
    {
        output[blockLinearIndex] = 0xFFFFFFFFu;
        return;
    }

    Texture2DArray<uint> pageTable =
        ResourceDescriptorHeap[CLOD_VSM_BUILD_ACTIVE_BLOCKS_PAGE_TABLE_DESCRIPTOR_INDEX];
    const uint2 blockOriginPageCoord =
        VsmBlockOriginFromBlockCoord(blockCoord);
    uint2 minLocalPageCoord = uint2(3u, 3u);
    uint2 maxLocalPageCoord = uint2(0u, 0u);
    bool anyActive = false;
    uint activePageMask = 0u;
    [unroll]
    for (uint localY = 0u; localY < kVsmBlockPagesPerAxis; ++localY)
    {
        [unroll]
        for (uint localX = 0u; localX < kVsmBlockPagesPerAxis; ++localX)
        {
            const uint2 localPageCoord = uint2(localX, localY);
            const uint2 pageCoord = blockOriginPageCoord + localPageCoord;
            if (pageCoord.x >= clipmapInfo.pageTableResolution ||
                pageCoord.y >= clipmapInfo.pageTableResolution)
            {
                continue;
            }
            const uint2 wrappedPageCoord =
                VsmWrappedPageCoords(pageCoord, clipmapInfo);
            const uint pageEntry =
                pageTable[uint3(wrappedPageCoord, clipmapInfo.pageTableLayer)];
            const bool pageActive = CLOD_VSM_BUILD_ACTIVE_BLOCKS_DYNAMIC != 0u
                ? VsmPageEntryIsDynamicActive(pageEntry)
                : VsmPageEntryCanRaster(pageEntry);
            if (pageActive)
            {
                anyActive = true;
                activePageMask |= 1u << (localY * kVsmBlockPagesPerAxis + localX);
                minLocalPageCoord = min(minLocalPageCoord, localPageCoord);
                maxLocalPageCoord = max(maxLocalPageCoord, localPageCoord);
            }
        }
    }
    output[blockLinearIndex] = anyActive
        ? (VsmPackBlockActiveRect(minLocalPageCoord, maxLocalPageCoord, false) |
            (activePageMask << kVsmBlockActivePageMaskShift))
        : 0xFFFFFFFFu;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CLodVirtualShadowGatherStatsCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    ConstantBuffer<VsmFrameConstants> perFrameBuffer = VsmHostFrameConstants();
    Texture2DArray<uint> pageTable = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_GATHER_STATS_PAGE_TABLE_DESCRIPTOR_INDEX];
    StructuredBuffer<uint> allocationCountBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_GATHER_STATS_ALLOCATION_COUNT_DESCRIPTOR_INDEX];
    StructuredBuffer<CLodReyesDispatchIndirectCommand> allocationIndirectArgsBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_GATHER_STATS_ALLOCATION_INDIRECT_ARGS_DESCRIPTOR_INDEX];
    StructuredBuffer<uint4> pageListHeaderBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_GATHER_STATS_PAGE_LIST_HEADER_DESCRIPTOR_INDEX];
    StructuredBuffer<uint4> pageMetadata = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_GATHER_STATS_PAGE_METADATA_DESCRIPTOR_INDEX];
    StructuredBuffer<VsmClipmapInfo> clipmapInfos = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_GATHER_STATS_CLIPMAP_INFO_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmStats> statsBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_GATHER_STATS_STATS_DESCRIPTOR_INDEX];
    const bool capturePreAllocateState = CLOD_VIRTUAL_SHADOW_GATHER_STATS_CAPTURE_PRE_ALLOCATE_STATE != 0u;

    if (dispatchThreadId.x == 0u && dispatchThreadId.y == 0u && dispatchThreadId.z == 0u)
    {
        if (capturePreAllocateState)
        {
            statsBuffer[0].activeClipmapCount = VsmHostDirectionalClipmapCount(perFrameBuffer) < CLOD_VIRTUAL_SHADOW_GATHER_STATS_CLIPMAP_COUNT
                ? VsmHostDirectionalClipmapCount(perFrameBuffer) : CLOD_VIRTUAL_SHADOW_GATHER_STATS_CLIPMAP_COUNT;
            statsBuffer[0].allocationRequestCount = allocationCountBuffer.Load(0);
            statsBuffer[0].allocationDispatchGroupCount = allocationIndirectArgsBuffer[0].dispatchX;

            const uint4 pageListHeader = pageListHeaderBuffer[0];
            statsBuffer[0].freePhysicalPageCount = pageListHeader.x;
            statsBuffer[0].reusablePhysicalPageCount = pageListHeader.y;

            uint validClipmapCount = 0u;
            [unroll]
            for (uint clipmapIndex = 0u; clipmapIndex < kVsmClipmapCount; ++clipmapIndex)
            {
                if (VsmClipmapIsValid(clipmapInfos[clipmapIndex]))
                {
                    validClipmapCount += 1u;
                }
            }
            statsBuffer[0].validClipmapCount = validClipmapCount;
        }
    }

    if (dispatchThreadId.z >= CLOD_VIRTUAL_SHADOW_GATHER_STATS_CLIPMAP_COUNT ||
        dispatchThreadId.x >= CLOD_VIRTUAL_SHADOW_GATHER_STATS_PAGE_TABLE_RESOLUTION ||
        dispatchThreadId.y >= CLOD_VIRTUAL_SHADOW_GATHER_STATS_PAGE_TABLE_RESOLUTION)
    {
        return;
    }

    const uint pageEntry = pageTable.Load(int4(dispatchThreadId, 0));
    if (pageEntry == 0u)
    {
        return;
    }

    const uint virtualAddress = dispatchThreadId.y * CLOD_VIRTUAL_SHADOW_GATHER_STATS_PAGE_TABLE_RESOLUTION + dispatchThreadId.x;
    const bool isAllocated = (pageEntry & kVsmAllocatedMask) != 0u;
    const bool isDirty = (pageEntry & kVsmDirtyMask) != 0u;
    const bool wasVisited = (pageEntry & kVsmVisitedMask) != 0u;
    if (isAllocated)
    {
        const uint physicalPageIndex =
            pageEntry & kVsmPhysicalPageIndexMask;
        bool ownerMatches = physicalPageIndex <
            kVsmMaxPhysicalPageCount;
        if (ownerMatches)
        {
            const uint4 meta = pageMetadata[physicalPageIndex];
            ownerMatches =
                (meta.z & kVsmPhysicalPageResidentFlag) != 0u &&
                meta.x == virtualAddress &&
                meta.w == dispatchThreadId.z;
        }
        if (!ownerMatches)
        {
            InterlockedAdd(statsBuffer[0].pageTableOwnerMismatchCount, 1u);
            if ((pageEntry & kVsmContentValidMask) != 0u)
            {
                InterlockedAdd(
                    statsBuffer[0].contentValidOwnerMismatchCount,
                    1u);
            }
        }
        else if (!capturePreAllocateState &&
            (pageEntry & kVsmContentValidMask) != 0u &&
            (pageMetadata[physicalPageIndex].y &
                kVsmClearEpochPendingMask) != 0u)
        {
            InterlockedAdd(
                statsBuffer[0].syntheticEmptyValidPageCount,
                1u);
        }
    }

    if (capturePreAllocateState)
    {
        CLodVirtualShadowStatsIncrementPreAllocateNonZero(statsBuffer, dispatchThreadId.z);
        if (isDirty)
        {
            CLodVirtualShadowStatsIncrementPreAllocateDirty(statsBuffer, dispatchThreadId.z);
        }
    }
    else
    {
        CLodVirtualShadowStatsIncrementNonZero(statsBuffer, dispatchThreadId.z);
        if (wasVisited)
        {
            CLodVirtualShadowStatsIncrementVisited(statsBuffer, dispatchThreadId.z);
            if (isDirty)
            {
                CLodVirtualShadowStatsIncrementVisitedDirty(statsBuffer, dispatchThreadId.z);
            }
        }
        if (isAllocated)
        {
            CLodVirtualShadowStatsIncrementAllocated(statsBuffer, dispatchThreadId.z);
        }
        if (isDirty)
        {
            CLodVirtualShadowStatsIncrementDirty(statsBuffer, dispatchThreadId.z);
        }
    }
}

// The VSM's own small utilities: a buffer fill and indirect dispatch arguments from a counter.
struct VsmDispatchIndirectCommand
{
    uint dispatchX;
    uint dispatchY;
    uint dispatchZ;
};

[shader("compute")]
[numthreads(64, 1, 1)]
void VsmClearUintBufferCSMain(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= VSM_CLEAR_UINT_BUFFER_COUNT)
    {
        return;
    }

    RWStructuredBuffer<uint> outBuffer = ResourceDescriptorHeap[VSM_CLEAR_UINT_BUFFER_DESCRIPTOR_INDEX];
    outBuffer[dtid.x] = VSM_CLEAR_UINT_BUFFER_VALUE;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void VsmBuildDispatchArgsCSMain()
{
    StructuredBuffer<uint> sourceCounterBuffer = ResourceDescriptorHeap[VSM_BUILD_DISPATCH_ARGS_SOURCE_COUNTER_DESCRIPTOR_INDEX];
    RWStructuredBuffer<VsmDispatchIndirectCommand> indirectArgsBuffer = ResourceDescriptorHeap[VSM_BUILD_DISPATCH_ARGS_OUTPUT_DESCRIPTOR_INDEX];

    const uint threadsPerGroup = max(VSM_BUILD_DISPATCH_ARGS_THREADS_PER_GROUP, 1u);
    const uint workItemCount = min(sourceCounterBuffer.Load(0), VSM_BUILD_DISPATCH_ARGS_MAX_WORK_ITEM_COUNT);
    indirectArgsBuffer[0].dispatchX = (workItemCount + threadsPerGroup - 1u) / threadsPerGroup;
    indirectArgsBuffer[0].dispatchY = 1u;
    indirectArgsBuffer[0].dispatchZ = 1u;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void VsmClearUint2BufferCSMain(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= VSM_CLEAR_UINT_BUFFER_COUNT)
    {
        return;
    }
    RWStructuredBuffer<uint2> outBuffer = ResourceDescriptorHeap[VSM_CLEAR_UINT_BUFFER_DESCRIPTOR_INDEX];
    outBuffer[dtid.x] = uint2(VSM_CLEAR_UINT_BUFFER_VALUE, VSM_CLEAR_UINT_BUFFER_VALUE);
}
