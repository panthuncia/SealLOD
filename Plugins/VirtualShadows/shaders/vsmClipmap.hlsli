// The virtual shadow map library's shaders: the page table, physical page and clipmap layout.
#ifndef VSM_CLIPMAP_HLSLI
#define VSM_CLIPMAP_HLSLI

static const uint kVsmClipmapValidFlag = 0x1u;
static const uint kVsmClipmapInvalidateFlag = 0x2u;
static const uint kVsmClipmapDynamicSkinnedFlag = 0x4u;
// The slice belongs to a spot or point light face (a perspective map), not the sun's clipmap.
static const uint kVsmClipmapLocalFlag = 0x8u;
// The local face is one of a cube's six (a point light, or a spot too wide for one face): +X, -X, +Y, -Y, +Z, -Z.
static const uint kVsmClipmapCubeFlag = 0x10u;
static const uint kVsmAllocatedMask = 0x80000000u;
static const uint kVsmDirtyMask = 0x40000000u;
static const uint kVsmContentValidMask = 0x20000000u;
static const uint kVsmVisitedMask = 0x10000000u;
static const uint kVsmRerenderedThisFrameMask = 0x08000000u;
static const uint kVsmAdmittedThisFrameMask = 0x04000000u;
static const uint kVsmUpgradePendingMask = 0x02000000u;
static const uint kVsmDynamicContentMask = 0x01000000u;
static const uint kVsmPhysicalPageIndexMask = 0x00FFFFFFu;
static const uint kVsmPhysicalPageResidentFlag = 0x1u;
static const uint kVsmPhysicalPageAllocationGenerationShift = 1u;
static const uint kVsmPhysicalPageAllocationGenerationMask = 0xFFFFFFFEu;
static const uint kVsmClearEpochPendingMask = 0x80000000u;

uint VsmPhysicalPageAllocationGeneration(uint metadataFlags)
{
    return metadataFlags >> kVsmPhysicalPageAllocationGenerationShift;
}

uint VsmPhysicalPageMetadataFlags(uint allocationGeneration, bool resident)
{
    return (allocationGeneration << kVsmPhysicalPageAllocationGenerationShift) |
        (resident ? kVsmPhysicalPageResidentFlag : 0u);
}
static const uint kVsmDefaultClipmapCount = 22u;
static const uint kVsmClipmapCount = 22u;
// Page-table slices. Each is a 16K canvas of 128x128 pages. The sun's clip i is slice i. Each spot or point light face
// owns two more after them: mip 0 fills the first, mips 1-7 are packed into the second
// (VsmLocalMipPageOrigin). Page bookkeeping (blocks, receiver masks, page metadata owners) works per
// slice: "clipmapIndex" there is a slice index.
static const uint kVsmMaxLocalFaceCount = 48u;
static const uint kVsmLocalSlicesPerFace = 2u;
static const uint kVsmLocalMipCount = 8u;
static const uint kVsmFirstLocalSlice = kVsmClipmapCount;
static const uint kVsmMaxSliceCount =
    kVsmClipmapCount + kVsmMaxLocalFaceCount * kVsmLocalSlicesPerFace;
// The view lookups' answer for a view that renders no slice.
static const uint kVsmInvalidSlice = kVsmMaxSliceCount;
// The clip info buffer holds one row per slice, then one view row per camera buffer index naming the slice that
// camera renders (VsmFindClipmapIndexForView).
static const uint kVsmMaxViewRowCount = 512u;
static const uint kVsmViewRowBase = kVsmMaxSliceCount;
static const uint kVsmClipInfoRowCount = kVsmViewRowBase + kVsmMaxViewRowCount;
static const uint VsmDefaultClipmapCount = kVsmDefaultClipmapCount;
static const uint VsmMaxSupportedClipmapCount = kVsmClipmapCount;
static const uint kVsmPhysicalPageSize = 128u;
static const uint kVsmFixedVirtualPageCountPerAxis = 128u;
static const uint kVsmFixedVirtualResolution =
    kVsmFixedVirtualPageCountPerAxis * kVsmPhysicalPageSize;
static const uint kVsmDefaultVirtualResolution = kVsmFixedVirtualResolution;
static const uint kVsmMaxVirtualResolution = kVsmFixedVirtualResolution;
static const uint kVsmDefaultPageTableResolution =
    kVsmDefaultVirtualResolution / kVsmPhysicalPageSize;
static const uint kVsmMaxPageTableResolution =
    kVsmMaxVirtualResolution / kVsmPhysicalPageSize;
static const uint kVsmDefaultPhysicalAtlasPagesWide = kVsmMaxPageTableResolution;
static const uint kVsmDefaultPhysicalAtlasPagesHigh = kVsmMaxPageTableResolution;
static const uint kVsmMaxPhysicalAtlasPagesWide = kVsmMaxPageTableResolution;
static const uint kVsmMaxPhysicalAtlasPagesHigh = kVsmMaxPageTableResolution;
static const uint kVsmDefaultPhysicalPageCount =
    kVsmDefaultPhysicalAtlasPagesWide * kVsmDefaultPhysicalAtlasPagesHigh;
static const uint kVsmMaxPhysicalPageCount =
    kVsmMaxPhysicalAtlasPagesWide * kVsmMaxPhysicalAtlasPagesHigh;
static const float kVsmDefaultDirectionalLodBias = 0.0f;
static const uint kVsmMovedInstanceBitCapacity = 1u << 20;
static const uint kVsmMovedInstanceBitWordCount =
    (kVsmMovedInstanceBitCapacity + 31u) / 32u;
static const uint kInvalidShadowCameraIndex = 0xFFFFFFFFu;
static const uint kVsmMarkTileSize = 16u;
static const uint kVsmBlockPagesPerAxis = 4u;
static const uint kVsmReceiverSubpagesPerAxis = 4u;
static const uint kVsmMaxReceiverPageCount =
    kVsmMaxPageTableResolution *
    kVsmMaxPageTableResolution *
    kVsmMaxSliceCount;
static const uint kVsmBlockPackedPhysicalPageIndexCount =
    (kVsmBlockPagesPerAxis * kVsmBlockPagesPerAxis) / 2u;
static const uint kVsmMaxBlocksPerAxis =
    (kVsmMaxPageTableResolution + kVsmBlockPagesPerAxis - 1u) / kVsmBlockPagesPerAxis;
static const uint kVsmMaxBlocksPerClipmap =
    kVsmMaxBlocksPerAxis * kVsmMaxBlocksPerAxis;
static const uint kVsmMaxMarkedBlockCount =
    kVsmMaxBlocksPerClipmap * kVsmMaxSliceCount;

struct VsmClipmapInfo
{
    float worldOriginX;
    float worldOriginY;
    float worldOriginZ;
    float texelWorldSize;
    uint pageOffsetX;
    uint pageOffsetY;
    uint pageTableLayer;
    uint shadowCameraBufferIndex;
    uint clipLevel;
    uint flags;
    int clearOffsetX;
    int clearOffsetY;
    float directionalLodBias;
    uint virtualResolution;
    uint pageTableResolution;
    uint physicalAtlasPagesWide;
    uint physicalAtlasPagesHigh;
    int unwrappedPageOffsetX;
    int unwrappedPageOffsetY;
    float depthNear;
    float depthRange;
};

struct VsmMainCameraInfo
{
    float4 positionWorldSpace;
    row_major matrix viewInverse;
    row_major matrix projectionInverse;
    // The camera that rendered the linear depth page marking reads. Marking runs
    // before this frame writes that depth, so these are the previous frame's.
    row_major matrix markDepthViewInverse;
    row_major matrix markDepthProjectionInverse;
};

// Page marking reconstructs receivers from the primary linear depth, which still
// holds the previous frame when marking runs. Rays must come from the camera that
// rendered that depth; clip selection keeps the current camera position, as the
// receivers that sample this frame do.
VsmMainCameraInfo VsmMarkDepthCamera(VsmMainCameraInfo camera)
{
    VsmMainCameraInfo result = camera;
    result.viewInverse = camera.markDepthViewInverse;
    result.projectionInverse = camera.markDepthProjectionInverse;
    return result;
}

struct VsmCompactShadowCameraInfo
{
    row_major matrix view;
    row_major matrix projection;
    row_major matrix viewProjection;
    uint isOrtho;
    uint3 pad;
};

struct VsmMarkClipmapData
{
    float texelWorldSize;
    uint pageOffsetX;
    uint pageOffsetY;
    uint pageTableLayer;
    uint flags;
    uint virtualResolution;
    uint pageTableResolution;
    uint physicalAtlasPagesWide;
    uint physicalAtlasPagesHigh;
    float directionalLodBias;
    int unwrappedPageOffsetX;
    int unwrappedPageOffsetY;
    row_major matrix shadowViewProjection;
};

struct VsmMarkTileWorkItem
{
    uint tileCoordX;
    uint tileCoordY;
    uint minDepthBits;
    uint maxDepthBits;
};

struct VsmRuntimeState
{
    uint clipmapCount;
    uint supportedClipmapCount;
    uint virtualResolution;
    uint pageTableResolution;
    uint physicalAtlasPagesWide;
    uint physicalAtlasPagesHigh;
    uint maxPhysicalPages;
    uint maxAllocationRequests;
    float directionalLodBias;
};

bool VsmCompactCameraIsOrtho(VsmCompactShadowCameraInfo cameraInfo)
{
    return cameraInfo.isOrtho != 0u;
}

bool VsmMarkClipmapIsValid(VsmMarkClipmapData clipmapData)
{
    return (clipmapData.flags & kVsmClipmapValidFlag) != 0u;
}

struct VsmStats
{
    uint activeClipmapCount;
    uint validClipmapCount;
    uint allocationRequestCount;
    uint allocationDispatchGroupCount;
    uint freePhysicalPageCount;
    uint reusablePhysicalPageCount;
    uint setupResetApplied;
    uint markRequestOverflowCount;
    uint setupResetForced;
    uint setupResetNoPreviousState;
    uint setupResetStructureMismatch;
    uint setupResetLightDirectionChanged;
    float currentAllocationPercentage;
    float targetPressureLodBias;
    float smoothedPressureLodBias;
    uint framesSinceOverBudget;
    uint configuredPageRenderBudget;
    uint configuredUpgradePageRenderBudget;
    uint normalEligiblePageCount;
    uint normalAdmittedPageCount;
    uint normalDeferredPageCount;
    uint upgradeEligiblePageCount;
    uint upgradeAdmittedPageCount;
    uint upgradeDeferredPageCount;
    uint invalidUpgradeDependencyCount;
    uint admittedPageCount;
    uint normalRenderedPageCount;
    uint upgradeRenderedPageCount;
    uint upgradeCandidateInputCount;
    uint upgradeRawPageCount;
    uint upgradeRawPageOverflowCount;
    uint readyUpgradePageCount;
    uint readyUpgradePageOverflowCount;
    uint upgradeCandidateAppendOverflowCount;
    uint cumulativeUpgradePageAdmittedCount;
    uint cumulativeUpgradePageRenderedCount;
    uint cumulativeUpgradeCandidateAppendOverflowCount;
    uint cumulativeUpgradeQueueOverflowCount;
    uint upgradeInvalidationInputCount;
    uint upgradeInvalidationRejectedInputCount;
    uint upgradeInvalidationAllocatedPageTouchCount;
    uint cumulativeUpgradeInvalidationInputCount;
    uint cumulativeUpgradeInvalidationAllocatedPageTouchCount;
    uint pageTableOwnerMismatchCount;
    uint contentValidOwnerMismatchCount;
    uint newlyAllocatedPageCount;
    uint physicalPageClearCount;
    uint dynamicPageClearCount;
    uint composedPageCount;
    uint markResidentTagMismatchCount;
    uint renderedWithoutMatchingClearCount;
    uint syntheticEmptyValidPageCount;
    uint blockExpandedRequestedRecordCount;
    uint blockExpandedCommittedRecordCount;
    uint blockExpandedDroppedRecordCount;
    // Raster work dropped this frame (a cluster or voxel page that failed to load): no empty completion this frame.
    uint rasterWorkDroppedCount;
    // Admitted pages that every caster reaching them left without depth, completed as empty
    // (CLodVirtualShadowStampRenderedPageGenerationsCSMain).
    uint emptyAdmittedCompletedCount;
    // Upgrade pages waiting out CLOD_VIRTUAL_SHADOW_ADMIT_UPGRADE_COOLDOWN_FRAMES; still pending.
    uint upgradeCooldownDeferredPageCount;
    uint setupWrappedClearedPageTableEntries[kVsmClipmapCount];
    uint setupStaleDirtyClearedPageTableEntries[kVsmClipmapCount];
    uint markResidentCleanHits[kVsmClipmapCount];
    uint markResidentDirtyHits[kVsmClipmapCount];
    uint preAllocateNonZeroPageTableEntries[kVsmClipmapCount];
    uint preAllocateDirtyPageTableEntries[kVsmClipmapCount];
    uint selectedPixels[kVsmClipmapCount];
    uint projectionRejectedPixels[kVsmClipmapCount];
    uint requestedPages[kVsmClipmapCount];
    uint nonZeroPageTableEntries[kVsmClipmapCount];
    uint allocatedPageTableEntries[kVsmClipmapCount];
    uint dirtyPageTableEntries[kVsmClipmapCount];
    uint clearedUnwrittenDirtyPages[kVsmClipmapCount];
    uint visitedPageTableEntries[kVsmClipmapCount];
    uint visitedDirtyPageTableEntries[kVsmClipmapCount];
    uint predictiveInvalidatedPageTableEntries[kVsmClipmapCount];
    uint invalidatedCurrentBoundsPageTableEntries[kVsmClipmapCount];
    uint invalidatedPreviousBoundsPageTableEntries[kVsmClipmapCount];
    // Receiver-side outcome of the primary deferred pass's directional lookup,
    // counted per pixel (only while frame telemetry is enabled).
    uint receiverLookupPixels;
    uint receiverPreferredSampledPixels;
    uint receiverFallbackOnePixels;
    uint receiverFallbackTwoPixels;
    uint receiverNoSamplePixels;
    uint receiverPreferredUnallocatedPixels;
    uint receiverPreferredNotVisitedPixels;
    uint receiverPreferredNoContentPixels;
    uint receiverPreferredTagMismatchPixels;
    uint receiverPreferredDepthMissingPixels;
    uint receiverTexelClearedPixels;
    uint receiverShadowedPixels;
    // Reprojected against the previous frame (CLodReceiverHistory).
    uint receiverHistoryValidPixels;
    uint receiverFlipPixels;
    uint receiverHardFlipPixels;
    uint receiverFlipClipChangedPixels;
    uint receiverFlipSamePagePixels;
    uint receiverFlipPageChangedPixels;
    uint receiverHardFlipSamePagePixels;
    uint receiverSoftOnlyFlipPixels;
    uint receiverFlipToLitPixels;
    uint receiverFlipPageChangedByClip[kVsmClipmapCount];
    // Screen-centre probe: current/previous packed outcome and physical page.
    uint receiverProbe[4];
};

struct VsmBlockMeta
{
    uint packedVirtualBlockOrigin;
    uint packedWrappedBlockOrigin;
    uint activePageMask;
    uint packedActiveRectAndFlags;
    uint packedPhysicalPageIndices[kVsmBlockPackedPhysicalPageIndexCount];
};

bool VsmClipmapIsValid(VsmClipmapInfo clipmapInfo)
{
    return (clipmapInfo.flags & kVsmClipmapValidFlag) != 0u &&
        clipmapInfo.shadowCameraBufferIndex != kInvalidShadowCameraIndex;
}

// The view row of a camera buffer index: Valid in flags, and the first slice that camera renders in pageTableLayer
// (VirtualShadowMapSetupPass writes them). A local face's mips 1-7 render into the slice after that one.
uint VsmViewRowIndex(uint viewID)
{
    return kVsmViewRowBase + viewID;
}

uint VsmSliceFromViewRow(uint flags, uint pageTableLayer)
{
    return (flags & kVsmClipmapValidFlag) != 0u && pageTableLayer < kVsmMaxSliceCount
        ? pageTableLayer
        : kVsmInvalidSlice;
}

// The slice viewID renders (its first, for a local face), or kVsmInvalidSlice when it renders none.
uint VsmFindClipmapIndexForView(uint viewID, StructuredBuffer<VsmClipmapInfo> clipmapInfos)
{
    if (viewID >= kVsmMaxViewRowCount)
    {
        return kVsmInvalidSlice;
    }
    const uint row = VsmViewRowIndex(viewID);
    return VsmSliceFromViewRow(clipmapInfos[row].flags, clipmapInfos[row].pageTableLayer);
}

uint VsmFindClipmapIndexForView(uint viewID, RWStructuredBuffer<VsmClipmapInfo> clipmapInfos)
{
    if (viewID >= kVsmMaxViewRowCount)
    {
        return kVsmInvalidSlice;
    }
    const uint row = VsmViewRowIndex(viewID);
    return VsmSliceFromViewRow(clipmapInfos[row].flags, clipmapInfos[row].pageTableLayer);
}

bool VsmTryGetClipmapInfoForView(
    uint viewID,
    StructuredBuffer<VsmClipmapInfo> clipmapInfos,
    out VsmClipmapInfo clipmapInfo)
{
    const uint clipmapIndex = VsmFindClipmapIndexForView(viewID, clipmapInfos);
    if (clipmapIndex >= kVsmMaxSliceCount)
    {
        clipmapInfo = (VsmClipmapInfo)0;
        return false;
    }
    clipmapInfo = clipmapInfos[clipmapIndex];
    return true;
}

bool VsmPageEntryCanRaster(uint pageEntry)
{
    const uint requiredMask =
        kVsmAllocatedMask |
        kVsmDirtyMask |
        kVsmAdmittedThisFrameMask;
    return (pageEntry & requiredMask) == requiredMask;
}

bool VsmPageEntryIsDynamicActive(uint pageEntry)
{
    const uint requiredMask =
        kVsmAllocatedMask |
        kVsmVisitedMask;
    return (pageEntry & requiredMask) == requiredMask;
}

bool VsmPageEntryHasSampleableContent(uint pageEntry)
{
    // Lookups sample the transient composite atlas, not the persistent static
    // atlas. A page therefore becomes sampleable only after this frame's mark
    // pass visited it and the clear pass initialized its transient copy. Static
    // ContentValid alone is not enough: an unvisited fallback page can retain
    // arbitrary dynamic texels from an earlier frame or physical-page owner.
    // Dynamic-only pages remain supported once their current-frame raster sets
    // DynamicContent.
    return VsmPageEntryIsDynamicActive(pageEntry) &&
        (pageEntry &
            (kVsmContentValidMask |
             kVsmDynamicContentMask)) != 0u;
}

// The page hierarchy carries both raster domains in one R32_UINT texture.
// Keeping the domains as independent bits lets rigid/static and animated
// casters share the hierarchy build and traversal machinery without making
// every rigid caster visit every cached page each frame.
static const uint kVsmHierarchyStaticMask = 1u;
static const uint kVsmHierarchyDynamicMask = 2u;

bool VsmPageEntryCanRasterLayer(
    uint pageEntry,
    bool dynamicLayer)
{
    return dynamicLayer
        ? VsmPageEntryIsDynamicActive(pageEntry)
        : VsmPageEntryCanRaster(pageEntry);
}

uint VsmPackAbsolutePageTag(
    uint2 logicalPageCoords,
    int unwrappedPageOffsetX,
    int unwrappedPageOffsetY)
{
    const int2 absolutePageCoords =
        int2(logicalPageCoords) -
        int2(unwrappedPageOffsetX, unwrappedPageOffsetY);
    return
        (uint(absolutePageCoords.x) & 0xFFFFu) |
        ((uint(absolutePageCoords.y) & 0xFFFFu) << 16u);
}

uint VsmWrapPageCoord(uint coord, uint offset, uint pageTableResolution)
{
    const uint wrappedOffset = pageTableResolution > 0u ? (offset % pageTableResolution) : 0u;
    return pageTableResolution > 0u
        ? ((coord + pageTableResolution - wrappedOffset) % pageTableResolution)
        : 0u;
}

uint2 VsmVirtualPageCoordsFromUv(float2 shadowUv, uint pageTableResolution)
{
    const float2 clampedUv = saturate(shadowUv);
    return min(
        (uint2)(clampedUv * pageTableResolution),
        max(pageTableResolution, 1u) - 1u);
}

uint2 VsmVirtualPageCoordsFromUv(float2 shadowUv, VsmClipmapInfo clipmapInfo)
{
    return VsmVirtualPageCoordsFromUv(shadowUv, clipmapInfo.pageTableResolution);
}

uint2 VsmVirtualPageCoordsFromUv(float2 shadowUv, VsmMarkClipmapData clipmapData)
{
    return VsmVirtualPageCoordsFromUv(shadowUv, clipmapData.pageTableResolution);
}

bool VsmClipmapUsesDynamicSkinnedCasters(VsmClipmapInfo clipmapInfo)
{
    return (clipmapInfo.flags & kVsmClipmapDynamicSkinnedFlag) != 0u;
}

bool VsmClipmapIsLocal(VsmClipmapInfo clipmapInfo)
{
    return (clipmapInfo.flags & kVsmClipmapLocalFlag) != 0u;
}

// A fallback candidate's shadowClipmapIndex: the slice in the low bits and, for a local face, the coarsest mip whose
// pages need the refined group, plus one, in the high byte. Coarser mips' LOD threshold already accepts the group the
// candidate stood in with, so upgrading their pages would redraw them for nothing. Zero there means every mip.
static const uint kVsmCandidateSliceMask = 0x00FFFFFFu;
static const uint kVsmCandidateMipShift = 24u;

uint VsmPackCandidateSlice(uint slice, uint coarsestMip)
{
    return (slice & kVsmCandidateSliceMask) | ((min(coarsestMip, 7u) + 1u) << kVsmCandidateMipShift);
}

uint VsmCandidateSlice(uint packed)
{
    return packed & kVsmCandidateSliceMask;
}

uint VsmCandidateCoarsestMip(uint packed)
{
    const uint encoded = packed >> kVsmCandidateMipShift;
    return encoded == 0u ? 7u : encoded - 1u;
}

// Where a local face's mip lives: which of the face's two slices (0 or 1), and its page rectangle there. Mips 1-7 are
// packed into the second slice at origins that are multiples of their own size, so no 4x4-page block, and no texel of
// a dirty-hierarchy mip up to a mip's own top level, mixes two mips.
uint VsmLocalMipSliceOffset(uint mip)
{
    return mip == 0u ? 0u : 1u;
}

uint VsmLocalMipPagesPerAxis(uint mip)
{
    return kVsmMaxPageTableResolution >> min(mip, kVsmLocalMipCount - 1u);
}

uint2 VsmLocalMipPageOrigin(uint mip)
{
    if (mip <= 1u)
    {
        return uint2(0u, 0u);
    }
    if (mip >= kVsmLocalMipCount - 1u)
    {
        // At (126, 0) the last mip's single page would share mip 6's block at (124, 0).
        return uint2(kVsmMaxPageTableResolution - 4u, 4u);
    }
    return uint2(kVsmMaxPageTableResolution - (kVsmMaxPageTableResolution >> (mip - 1u)), 0u);
}

// The mip a page of a local face's slice belongs to, or kVsmLocalMipCount for a page no mip uses.
uint VsmLocalMipForSlicePage(uint sliceOffset, uint2 pageCoord)
{
    if (sliceOffset == 0u)
    {
        return 0u;
    }
    [unroll]
    for (uint mip = 1u; mip < kVsmLocalMipCount; ++mip)
    {
        const uint2 origin = VsmLocalMipPageOrigin(mip);
        const uint size = VsmLocalMipPagesPerAxis(mip);
        if (all(pageCoord >= origin) && all(pageCoord < origin + size))
        {
            return mip;
        }
    }
    return kVsmLocalMipCount;
}

// The mip of a local light face whose texels best match a receiver's screen pixel: the finest whose texel is at least
// the pixel's size, so marking and lookup ask for the same pages. pixelWorldSize is the receiver pixel's width in the
// world; faceTexelWorldSize is the face's mip 0 texel at the receiver's depth.
float VsmLocalContinuousMip(float pixelWorldSize, float faceTexelWorldSize, float lodBias)
{
    return log2(max(pixelWorldSize, 1.0e-8f) / max(faceTexelWorldSize, 1.0e-8f)) + lodBias;
}

uint VsmLocalSelectMip(float continuousMip)
{
    return (uint)clamp(floor(continuousMip), 0.0f, (float)(kVsmLocalMipCount - 1u));
}

// A face uv (0..1 across the face) as a uv across the slice canvas that holds mip.
float2 VsmLocalMipCanvasUv(float2 faceUv, uint mip)
{
    const float pages = (float)kVsmMaxPageTableResolution;
    // Just short of 1, so a uv on the face's far edge stays on the mip's last page, not the next mip's first.
    const float2 clampedUv = min(saturate(faceUv), 0.99999f.xx);
    return ((float2)VsmLocalMipPageOrigin(mip) +
        clampedUv * (float)VsmLocalMipPagesPerAxis(mip)) / pages;
}

uint2 VsmReceiverSubpageCoordsFromUv(float2 shadowUv, uint pageTableResolution)
{
    const uint resolution = max(pageTableResolution, 1u) *
        kVsmReceiverSubpagesPerAxis;
    return min((uint2)(saturate(shadowUv) * resolution), resolution - 1u);
}

uint2 VsmReceiverSubpageCoordsFromUv(
    float2 shadowUv,
    uint pageTableResolution,
    uint subpagesPerAxis)
{
    const uint resolution = max(pageTableResolution, 1u) * max(subpagesPerAxis, 1u);
    return min((uint2)(saturate(shadowUv) * resolution), resolution - 1u);
}

uint2 VsmReceiverMaskForPageRect(
    uint2 globalSubpageMin,
    uint2 globalSubpageMax,
    uint2 pageCoord,
    uint subpagesPerAxis)
{
    const uint2 pageOrigin = pageCoord * subpagesPerAxis;
    if (any(globalSubpageMax < pageOrigin) ||
        any(globalSubpageMin >= pageOrigin + subpagesPerAxis))
    {
        return uint2(0u, 0u);
    }
    const uint2 localMin = max(globalSubpageMin, pageOrigin) - pageOrigin;
    const uint2 localMax = min(globalSubpageMax, pageOrigin + subpagesPerAxis - 1u) - pageOrigin;
    const uint width = localMax.x - localMin.x + 1u;
    const uint rowBits = ((1u << width) - 1u) << localMin.x;
    uint2 result = uint2(0u, 0u);
    [unroll]
    for (uint y = 0u; y < 8u; ++y)
    {
        if (y < subpagesPerAxis && y >= localMin.y && y <= localMax.y)
        {
            const uint bitOffset = y * subpagesPerAxis;
            if (bitOffset < 32u)
            {
                result.x |= rowBits << bitOffset;
            }
            else
            {
                result.y |= rowBits << (bitOffset - 32u);
            }
        }
    }
    return result;
}

uint VsmReceiverPageLinearIndex(uint2 pageCoord, uint clipmapIndex)
{
    return clipmapIndex *
            (kVsmMaxPageTableResolution *
                kVsmMaxPageTableResolution) +
        pageCoord.y * kVsmMaxPageTableResolution +
        pageCoord.x;
}

uint VsmBlockMaskForPageRect(
    uint2 logicalPageMin,
    uint2 logicalPageMax,
    uint2 blockOriginPage)
{
    uint activeMask = 0u;
    [unroll]
    for (uint localPageY = 0u;
         localPageY < kVsmBlockPagesPerAxis;
         ++localPageY)
    {
        [unroll]
        for (uint localPageX = 0u;
             localPageX < kVsmBlockPagesPerAxis;
             ++localPageX)
        {
            const uint2 logicalPageCoord =
                blockOriginPage + uint2(localPageX, localPageY);
            if (all(logicalPageCoord >= logicalPageMin) &&
                all(logicalPageCoord <= logicalPageMax))
            {
                activeMask |= 1u <<
                    (localPageY * kVsmBlockPagesPerAxis +
                        localPageX);
            }
        }
    }
    return activeMask;
}

uint2 VsmWrappedPageCoords(
    uint2 virtualPageCoords,
    VsmClipmapInfo clipmapInfo)
{
    return uint2(
        VsmWrapPageCoord(virtualPageCoords.x, clipmapInfo.pageOffsetX, clipmapInfo.pageTableResolution),
        VsmWrapPageCoord(virtualPageCoords.y, clipmapInfo.pageOffsetY, clipmapInfo.pageTableResolution));
}

uint2 VsmWrappedPageCoords(
    uint2 virtualPageCoords,
    VsmMarkClipmapData clipmapData)
{
    return uint2(
        VsmWrapPageCoord(virtualPageCoords.x, clipmapData.pageOffsetX, clipmapData.pageTableResolution),
        VsmWrapPageCoord(virtualPageCoords.y, clipmapData.pageOffsetY, clipmapData.pageTableResolution));
}

uint2 VsmVirtualTexelCoordsFromUv(float2 shadowUv, uint virtualResolution)
{
    const float2 clampedUv = saturate(shadowUv);
    return min(
        (uint2)(clampedUv * virtualResolution),
        max(virtualResolution, 1u) - 1u);
}

uint2 VsmVirtualTexelCoordsFromUv(float2 shadowUv, VsmClipmapInfo clipmapInfo)
{
    return VsmVirtualTexelCoordsFromUv(shadowUv, clipmapInfo.virtualResolution);
}

uint2 VsmVirtualTexelCoordsFromUv(float2 shadowUv, VsmMarkClipmapData clipmapData)
{
    return VsmVirtualTexelCoordsFromUv(shadowUv, clipmapData.virtualResolution);
}

uint2 VsmVirtualPageCoordsFromPixel(uint2 pixel, VsmClipmapInfo clipmapInfo)
{
    const uint clampedResolution = max(clipmapInfo.virtualResolution, 1u);
    const uint clampedPageTableResolution = max(clipmapInfo.pageTableResolution, 1u);
    const uint2 clampedPixel = min(pixel, clampedResolution - 1u);
    return min(
        clampedPixel / kVsmPhysicalPageSize,
        clampedPageTableResolution - 1u);
}

uint2 VsmBlockCoordFromPageCoord(uint2 pageCoord)
{
    return pageCoord / kVsmBlockPagesPerAxis;
}

uint2 VsmBlockOriginFromBlockCoord(uint2 blockCoord)
{
    return blockCoord * kVsmBlockPagesPerAxis;
}

uint VsmBlockLinearIndex(uint2 blockCoord, uint clipmapIndex)
{
    return clipmapIndex * kVsmMaxBlocksPerClipmap +
        blockCoord.y * kVsmMaxBlocksPerAxis +
        blockCoord.x;
}

void VsmUnpackBlockLinearIndex(uint blockLinearIndex, out uint2 blockCoord, out uint clipmapIndex)
{
    clipmapIndex = blockLinearIndex / kVsmMaxBlocksPerClipmap;
    const uint blockIndexWithinClipmap = blockLinearIndex % kVsmMaxBlocksPerClipmap;
    blockCoord = uint2(
        blockIndexWithinClipmap % kVsmMaxBlocksPerAxis,
        blockIndexWithinClipmap / kVsmMaxBlocksPerAxis);
}

uint VsmBlockLocalPageIndex(uint2 localPageCoord)
{
    return localPageCoord.x + localPageCoord.y * kVsmBlockPagesPerAxis;
}

uint VsmPackBlockPageCoords(uint2 pageCoords)
{
    return (pageCoords.x & 0xFFFFu) | ((pageCoords.y & 0xFFFFu) << 16u);
}

uint2 VsmUnpackBlockPageCoords(uint packedPageCoords)
{
    return uint2(packedPageCoords & 0xFFFFu, (packedPageCoords >> 16u) & 0xFFFFu);
}

uint VsmPackBlockActiveRect(uint2 minLocalPageCoord, uint2 maxLocalPageCoord, bool overflowed)
{
    return
        ((minLocalPageCoord.x & 0x3u) << 0u) |
        ((minLocalPageCoord.y & 0x3u) << 2u) |
        ((maxLocalPageCoord.x & 0x3u) << 4u) |
        ((maxLocalPageCoord.y & 0x3u) << 6u) |
        ((overflowed ? 1u : 0u) << 8u);
}

uint2 VsmUnpackBlockActiveRectMin(uint packedActiveRect)
{
    return uint2((packedActiveRect >> 0u) & 0x3u, (packedActiveRect >> 2u) & 0x3u);
}

uint2 VsmUnpackBlockActiveRectMax(uint packedActiveRect)
{
    return uint2((packedActiveRect >> 4u) & 0x3u, (packedActiveRect >> 6u) & 0x3u);
}

bool VsmBlockActiveRectOverflowed(uint packedActiveRect)
{
    return ((packedActiveRect >> 8u) & 0x1u) != 0u;
}

// A block's active-block metadata also holds which of its pages are active, one bit per page (bit y * 4 + x) above
// bit 16: its active rect bounds them, but can hold inactive pages too.
static const uint kVsmBlockActivePageMaskShift = 16u;

uint VsmBlockActivePageMask(uint packedActiveBlock)
{
    return packedActiveBlock >> kVsmBlockActivePageMaskShift;
}

// The pages of a rect of a block's pages, as an active page mask.
uint VsmBlockPageRectMask(uint2 minLocalPageCoord, uint2 maxLocalPageCoord)
{
    const uint rowBits = ((1u << (maxLocalPageCoord.x + 1u)) - 1u) & ~((1u << minLocalPageCoord.x) - 1u);
    uint mask = 0u;
    [unroll]
    for (uint y = 0u; y < kVsmBlockPagesPerAxis; ++y)
    {
        if (y >= minLocalPageCoord.y && y <= maxLocalPageCoord.y)
        {
            mask |= rowBits << (y * kVsmBlockPagesPerAxis);
        }
    }
    return mask;
}

// The bounding rect of the pages in a non-empty page mask.
void VsmBlockPageMaskBounds(uint pageMask, out uint2 minLocalPageCoord, out uint2 maxLocalPageCoord)
{
    const uint columns = (pageMask | (pageMask >> 4u) | (pageMask >> 8u) | (pageMask >> 12u)) & 0xFu;
    const uint rows =
        ((pageMask & 0x000Fu) != 0u ? 1u : 0u) | ((pageMask & 0x00F0u) != 0u ? 2u : 0u) |
        ((pageMask & 0x0F00u) != 0u ? 4u : 0u) | ((pageMask & 0xF000u) != 0u ? 8u : 0u);
    minLocalPageCoord = uint2(firstbitlow(columns), firstbitlow(rows));
    maxLocalPageCoord = uint2(firstbithigh(columns), firstbithigh(rows));
}

bool VsmBlockActiveRectContainsPage(uint packedActiveRect, uint2 localPageCoord)
{
    const uint2 minLocalPageCoord = VsmUnpackBlockActiveRectMin(packedActiveRect);
    const uint2 maxLocalPageCoord = VsmUnpackBlockActiveRectMax(packedActiveRect);
    return all(localPageCoord >= minLocalPageCoord) && all(localPageCoord <= maxLocalPageCoord);
}

bool VsmAnyRenderablePageInPixelRect(
    uint2 minPixel,
    uint2 maxPixel,
    VsmClipmapInfo clipmapInfo,
    bool dynamicLayer,
    RWTexture2DArray<uint> pageTable)
{
    if (!VsmClipmapIsValid(clipmapInfo))
    {
        return false;
    }

    if (minPixel.x > maxPixel.x || minPixel.y > maxPixel.y)
    {
        return false;
    }

    const uint2 minPageCoords = VsmVirtualPageCoordsFromPixel(minPixel, clipmapInfo);
    const uint2 maxPageCoords = VsmVirtualPageCoordsFromPixel(maxPixel, clipmapInfo);

    [loop]
    for (uint pageY = minPageCoords.y; pageY <= maxPageCoords.y; ++pageY)
    {
        [loop]
        for (uint pageX = minPageCoords.x; pageX <= maxPageCoords.x; ++pageX)
        {
            const uint2 wrappedPageCoords = VsmWrappedPageCoords(uint2(pageX, pageY), clipmapInfo);
            const uint pageEntry = pageTable[uint3(wrappedPageCoords, clipmapInfo.pageTableLayer)];
            if (VsmPageEntryCanRasterLayer(pageEntry, dynamicLayer))
            {
                return true;
            }
        }
    }

    return false;
}

bool VsmAnyRenderablePageInPageRect(
    uint2 minPageCoords,
    uint2 maxPageCoords,
    VsmClipmapInfo clipmapInfo,
    bool dynamicLayer,
    RWTexture2DArray<uint> pageTable)
{
    if (!VsmClipmapIsValid(clipmapInfo))
    {
        return false;
    }

    if (minPageCoords.x > maxPageCoords.x || minPageCoords.y > maxPageCoords.y)
    {
        return false;
    }

    [loop]
    for (uint pageY = minPageCoords.y; pageY <= maxPageCoords.y; ++pageY)
    {
        [loop]
        for (uint pageX = minPageCoords.x; pageX <= maxPageCoords.x; ++pageX)
        {
            const uint2 wrappedPageCoords = VsmWrappedPageCoords(uint2(pageX, pageY), clipmapInfo);
            const uint pageEntry = pageTable[uint3(wrappedPageCoords, clipmapInfo.pageTableLayer)];
            if (VsmPageEntryCanRasterLayer(pageEntry, dynamicLayer))
            {
                return true;
            }
        }
    }

    return false;
}

uint2 VsmPhysicalAtlasPixel(uint physicalPageIndex, uint2 virtualTexelCoords, uint physicalAtlasPagesWide)
{
    const uint atlasPageX = physicalAtlasPagesWide > 0u ? (physicalPageIndex % physicalAtlasPagesWide) : 0u;
    const uint atlasPageY = physicalAtlasPagesWide > 0u ? (physicalPageIndex / physicalAtlasPagesWide) : 0u;
    return uint2(
        atlasPageX * kVsmPhysicalPageSize + (virtualTexelCoords.x % kVsmPhysicalPageSize),
        atlasPageY * kVsmPhysicalPageSize + (virtualTexelCoords.y % kVsmPhysicalPageSize));
}

uint2 VsmPhysicalAtlasPixel(uint physicalPageIndex, uint2 virtualTexelCoords, VsmClipmapInfo clipmapInfo)
{
    return VsmPhysicalAtlasPixel(physicalPageIndex, virtualTexelCoords, clipmapInfo.physicalAtlasPagesWide);
}

uint2 VsmPhysicalAtlasPixel(uint physicalPageIndex, uint2 virtualTexelCoords, VsmMarkClipmapData clipmapData)
{
    return VsmPhysicalAtlasPixel(physicalPageIndex, virtualTexelCoords, clipmapData.physicalAtlasPagesWide);
}

float VsmContinuousClipmapLevel(
    float3 positionWS,
    float3 cameraPositionWS,
    float clip0TexelWorldSize,
    float directionalLodBias,
    uint activeClipmapCount)
{
    if (activeClipmapCount == 0u)
    {
        return 0.0f;
    }

    const float pageCount = (float)kVsmFixedVirtualPageCountPerAxis;
    const float scaleRatio = pageCount > 0.0f ? max((pageCount - 2.0f) / pageCount, 0.0f) : 1.0f;
    const float clip0FrustumScale = 0.5f * max(clip0TexelWorldSize, 1.0e-5f) * (float)kVsmFixedVirtualResolution;
    const float baseScale = max(clip0FrustumScale * scaleRatio, 1.0e-5f);
    const float distanceFromCamera = length(positionWS - cameraPositionWS);
    // The configured bias is baked into clip0TexelWorldSize. Keeping the same
    // full (fractional) term here cancels that physical scale for clip ownership
    // while the selected clip's texel/page footprint changes continuously.
    const float clipLevel =
        log2(max(distanceFromCamera / baseScale, 1.0f)) +
        directionalLodBias;
    return clamp(
        clipLevel,
        0.0f,
        (float)(activeClipmapCount - 1u));
}

float VsmContinuousTexelWorldSize(
    float3 positionWS,
    float3 cameraPositionWS,
    float clip0TexelWorldSize,
    float directionalLodBias,
    uint activeClipmapCount)
{
    return max(clip0TexelWorldSize, 1.0e-5f) * exp2(
        VsmContinuousClipmapLevel(
            positionWS,
            cameraPositionWS,
            clip0TexelWorldSize,
            directionalLodBias,
            activeClipmapCount));
}

uint VsmSelectClipmapIndex(
    float3 positionWS,
    float3 cameraPositionWS,
    float clip0TexelWorldSize,
    float directionalLodBias,
    uint activeClipmapCount)
{
    if (activeClipmapCount == 0u)
    {
        return 0u;
    }

    const float clipLevel = ceil(
        VsmContinuousClipmapLevel(
            positionWS,
            cameraPositionWS,
            clip0TexelWorldSize,
            directionalLodBias,
            activeClipmapCount));
    return min((uint)clipLevel, activeClipmapCount - 1u);
}

#endif
