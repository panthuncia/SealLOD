// The virtual shadow map library's shaders: vsm.writer.v1: how a writer draws a caster's depth into the pages.
// A writer includes this alone: it brings the page layout (vsmClipmap.hlsli) and the depth encoding (vsmDepth.hlsli).
#ifndef VSM_WRITER_V1_HLSLI
#define VSM_WRITER_V1_HLSLI

#include "include/vsm/vsmClipmap.hlsli"
#include "include/vsm/vsmDepth.hlsli"

// Public directional-VSM caster contract. Providers own their geometry,
// culling and command formats; this file owns layer selection and depth output.
static const uint kVsmWriterMobilityRigid = 0u;
static const uint kVsmWriterMobilitySkinnedOrDeformable = 1u;

bool VsmWriterUsesDynamicLayer(uint mobility, VsmClipmapInfo clipmapInfo)
{
    return mobility == kVsmWriterMobilitySkinnedOrDeformable &&
        (clipmapInfo.flags & kVsmClipmapDynamicSkinnedFlag) != 0u;
}

bool VsmWriterActiveBlockAcceptsPage(
    uint2 virtualPageCoords,
    uint2 blockCoord,
    uint packedActiveRect)
{
    if (any(VsmBlockCoordFromPageCoord(virtualPageCoords) != blockCoord))
    {
        return false;
    }
    const uint2 blockOrigin = blockCoord * kVsmBlockPagesPerAxis;
    return VsmBlockActiveRectContainsPage(
        packedActiveRect,
        virtualPageCoords - blockOrigin);
}

float4 VsmWriterBuildBlockClipDistances(
    float4 clipPosition,
    VsmClipmapInfo clipmapInfo,
    uint2 blockCoord,
    uint packedActiveRect)
{
    const uint2 blockOrigin = VsmBlockOriginFromBlockCoord(blockCoord);
    const uint2 rectMin = VsmUnpackBlockActiveRectMin(packedActiveRect);
    const uint2 rectMax = VsmUnpackBlockActiveRectMax(packedActiveRect);
    const float pageTableResolution = max((float)clipmapInfo.pageTableResolution, 1.0f);
    const float2 uvMin = float2(blockOrigin + rectMin) / pageTableResolution;
    const float2 uvMax = float2(blockOrigin + rectMax + 1u) / pageTableResolution;
    const float ndcMinX = uvMin.x * 2.0f - 1.0f;
    const float ndcMaxX = uvMax.x * 2.0f - 1.0f;
    const float ndcMaxY = 1.0f - uvMin.y * 2.0f;
    const float ndcMinY = 1.0f - uvMax.y * 2.0f;
    return float4(
        clipPosition.x - ndcMinX * clipPosition.w,
        ndcMaxX * clipPosition.w - clipPosition.x,
        ndcMaxY * clipPosition.w - clipPosition.y,
        clipPosition.y - ndcMinY * clipPosition.w);
}

bool VsmWriterWriteDepthAtVirtualTexel(
    uint2 virtualPageCoords,
    uint2 virtualTexelCoords,
    float linearDepth,
    VsmClipmapInfo clipmapInfo,
    bool dynamicLayer,
    uint pageTableDescriptor,
    uint staticPagesDescriptor,
    uint dynamicPagesDescriptor)
{
    const uint2 wrappedPageCoords = VsmWrappedPageCoords(virtualPageCoords, clipmapInfo);
    const uint3 pageCoords = uint3(wrappedPageCoords, clipmapInfo.pageTableLayer);
    RWTexture2DArray<uint> pageTable = ResourceDescriptorHeap[pageTableDescriptor];
    const uint pageEntry = pageTable[pageCoords];
    if (!VsmPageEntryCanRasterLayer(pageEntry, dynamicLayer))
    {
        return false;
    }

    const uint physicalPageIndex = pageEntry & kVsmPhysicalPageIndexMask;
    const uint2 atlasPixel = VsmPhysicalAtlasPixel(physicalPageIndex, virtualTexelCoords, clipmapInfo);
    RWTexture2D<uint> physicalPages = ResourceDescriptorHeap[
        dynamicLayer ? dynamicPagesDescriptor : staticPagesDescriptor];
    const float pageSpaceLinearDepth = dynamicLayer
        ? VsmDepthToCachedPageSpace(
            linearDepth,
            physicalPageIndex,
            clipmapInfo.shadowCameraBufferIndex)
        : linearDepth;
    if (!isfinite(pageSpaceLinearDepth) || pageSpaceLinearDepth <= 0.0f)
    {
        return false;
    }

    InterlockedMin(physicalPages[atlasPixel], VsmEncodeDepth(pageSpaceLinearDepth, clipmapInfo));

    // The bits are only ever set, so lanes whose entry already has them need neither the OR nor the
    // WaveMatch that elects one lane per page for it. After a page's first texels, that is almost all.
    const uint contentMask = dynamicLayer
        ? kVsmDynamicContentMask
        : kVsmContentValidMask | kVsmRerenderedThisFrameMask;
    if ((pageEntry & contentMask) != contentMask)
    {
        const uint packedPageCoords =
            (pageCoords.x & 0xFFFu) |
            ((pageCoords.y & 0xFFFu) << 12u) |
            ((pageCoords.z & 0xFFu) << 24u);
        const uint4 pageMatchMask = WaveMatch(packedPageCoords);
        uint pageLeaderLane = pageMatchMask.x != 0u ? firstbitlow(pageMatchMask.x) :
            pageMatchMask.y != 0u ? 32u + firstbitlow(pageMatchMask.y) :
            pageMatchMask.z != 0u ? 64u + firstbitlow(pageMatchMask.z) :
            96u + firstbitlow(pageMatchMask.w);
        if (WaveGetLaneIndex() == pageLeaderLane)
        {
            uint ignored = 0u;
            InterlockedOr(pageTable[pageCoords], contentMask, ignored);
        }
    }
    return true;
}

bool VsmWriterWriteDepth(
    float2 shadowUv,
    float linearDepth,
    VsmClipmapInfo clipmapInfo,
    bool dynamicLayer,
    uint pageTableDescriptor,
    uint staticPagesDescriptor,
    uint dynamicPagesDescriptor)
{
    return VsmWriterWriteDepthAtVirtualTexel(
        VsmVirtualPageCoordsFromUv(shadowUv, clipmapInfo),
        VsmVirtualTexelCoordsFromUv(shadowUv, clipmapInfo),
        linearDepth,
        clipmapInfo,
        dynamicLayer,
        pageTableDescriptor,
        staticPagesDescriptor,
        dynamicPagesDescriptor);
}

#endif
