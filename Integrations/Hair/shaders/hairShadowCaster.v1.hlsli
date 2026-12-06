#ifndef BR_HAIR_SHADOW_CASTER_V1_HLSLI
#define BR_HAIR_SHADOW_CASTER_V1_HLSLI

// BasicRenderer's hair.shadowcaster.v1 (Plugins/Hair/shaders/interfaces/hairShadowCaster.v1.hlsli): the virtual shadow
// map's clipmaps as views, its page lookups, and the depth encoding and atomic write of its writer contract (vsm.writer.v1,
// VsmShaders/vsmWriter.v1.hlsli). Hair is a deformable caster (kVsmWriterMobilitySkinnedOrDeformable). The descriptors
// arrive from the writer's context (vsm::WriterContext, VSM/VsmWriter.h) through hair's root constants, so the interface
// names no resources.

#include "HairHost/brHairHostCommon.hlsli"
#include "VsmShaders/vsmWriter.v1.hlsli"

#define HAIR_SHADOW_VIEW_COUNT kVsmClipmapCount

typedef VsmClipmapInfo HairShadowView;
typedef VsmCompactShadowCameraInfo HairShadowCamera;

HairShadowView HairShadowLoadView(uint views, uint viewIndex)
{
    StructuredBuffer<VsmClipmapInfo> clipmaps = ResourceDescriptorHeap[views];
    return clipmaps[viewIndex];
}

HairShadowCamera HairShadowLoadCamera(uint cameras, uint viewIndex)
{
    StructuredBuffer<VsmCompactShadowCameraInfo> shadowCameras = ResourceDescriptorHeap[cameras];
    return shadowCameras[viewIndex];
}

bool HairShadowViewIsValid(HairShadowView view)
{
    return VsmClipmapIsValid(view);
}

bool HairShadowViewIsLocal(HairShadowView view)
{
    return VsmClipmapIsLocal(view);
}

bool HairShadowViewUsesDynamicLayer(HairShadowView view)
{
    return VsmWriterUsesDynamicLayer(kVsmWriterMobilitySkinnedOrDeformable, view);
}

float HairShadowViewTexelWorldSize(HairShadowView view)
{
    return view.texelWorldSize;
}

uint HairShadowViewResolution(HairShadowView view)
{
    return view.virtualResolution;
}

float4x4 HairShadowCameraViewProjection(HairShadowCamera camera)
{
    return camera.viewProjection;
}

float4x4 HairShadowCameraView(HairShadowCamera camera)
{
    return camera.view;
}

// The pages a sphere covers in a clipmap. A clipmap is an orthographic view, so the sphere's extent there is its radius
// times the lengths of the view-projection's x and y columns.
bool BrHairShadowSpherePages(float3 center, float radius, VsmClipmapInfo clipmap,
    VsmCompactShadowCameraInfo camera, out uint2 minPage, out uint2 maxPage)
{
    minPage = 0u.xx;
    maxPage = 0u.xx;
    if (clipmap.pageTableResolution == 0u || clipmap.pageTableResolution > kVsmMaxPageTableResolution)
    {
        return false;
    }
    const float4 clipCenter = mul(float4(center, 1.0f), camera.viewProjection);
    if (!(abs(clipCenter.w) > 1.0e-6f))
    {
        return false;
    }
    const float2 uvCenter = clipCenter.xy / clipCenter.w * float2(0.5f, -0.5f) + 0.5f;
    const float2 uvRadius = 0.5f * radius / abs(clipCenter.w) * float2(
        length(float3(camera.viewProjection[0][0], camera.viewProjection[1][0], camera.viewProjection[2][0])),
        length(float3(camera.viewProjection[0][1], camera.viewProjection[1][1], camera.viewProjection[2][1])));
    const float2 uvMin = uvCenter - uvRadius;
    const float2 uvMax = uvCenter + uvRadius;
    // Written so a position that is not a number is rejected too.
    if (!(uvMax.x >= 0.0f && uvMax.y >= 0.0f && uvMin.x <= 1.0f && uvMin.y <= 1.0f))
    {
        return false;
    }
    minPage = VsmVirtualPageCoordsFromUv(saturate(uvMin), clipmap);
    maxPage = VsmVirtualPageCoordsFromUv(saturate(uvMax), clipmap);
    return true;
}

// Whether any of those pages is one the clipmap draws this frame, in the layer hair writes there.
bool BrHairShadowAnyActivePage(uint2 minPage, uint2 maxPage, uint clipmapIndex, StructuredBuffer<uint> activeBlocks)
{
    const uint2 minBlock = VsmBlockCoordFromPageCoord(minPage);
    if (any(minBlock >= kVsmMaxBlocksPerAxis.xx))
    {
        return false;
    }
    const uint2 maxBlock = min(VsmBlockCoordFromPageCoord(maxPage), (kVsmMaxBlocksPerAxis - 1u).xx);
    for (uint blockY = minBlock.y; blockY <= maxBlock.y; ++blockY)
    {
        for (uint blockX = minBlock.x; blockX <= maxBlock.x; ++blockX)
        {
            const uint2 block = uint2(blockX, blockY);
            const uint activeRect = activeBlocks[VsmBlockLinearIndex(block, clipmapIndex)];
            if (activeRect == 0xFFFFFFFFu)
            {
                continue;
            }
            const uint2 origin = VsmBlockOriginFromBlockCoord(block);
            const uint2 localMin = max(minPage, origin) - origin;
            const uint2 localMax = min(maxPage, origin + kVsmBlockPagesPerAxis - 1u) - origin;
            if (!any(max(localMin, VsmUnpackBlockActiveRectMin(activeRect)) >
                min(localMax, VsmUnpackBlockActiveRectMax(activeRect))))
            {
                return true;
            }
        }
    }
    return false;
}

bool HairShadowSphereTouchesDrawnPage(float3 center, float radius, HairShadowView view, HairShadowCamera camera, uint viewIndex,
    uint drawnBlocks)
{
    StructuredBuffer<uint> activeBlocks = ResourceDescriptorHeap[drawnBlocks];
    uint2 minPage;
    uint2 maxPage;
    return BrHairShadowSpherePages(center, radius, view, camera, minPage, maxPage) &&
        BrHairShadowAnyActivePage(minPage, maxPage, viewIndex, activeBlocks);
}

void HairShadowLoadStatistics(uint statistics, out uint admittedPages, out uint invalidatedEntries)
{
    StructuredBuffer<VsmStats> statisticsBuffer = ResourceDescriptorHeap[statistics];
    const VsmStats shadowStats = statisticsBuffer[0];
    uint invalidated = 0u;
    for (uint clipmapIndex = 0u; clipmapIndex < kVsmClipmapCount; ++clipmapIndex)
    {
        invalidated += shadowStats.invalidatedCurrentBoundsPageTableEntries[clipmapIndex];
    }
    admittedPages = shadowStats.admittedPageCount;
    invalidatedEntries = invalidated;
}

bool HairShadowAnyDrawnPageInTexelRect(uint2 minTexel, uint2 maxTexel, HairShadowView view, bool dynamicLayer, uint pageTable)
{
    RWTexture2DArray<uint> pageTableTexture = ResourceDescriptorHeap[pageTable];
    return VsmAnyRenderablePageInPixelRect(minTexel, maxTexel, view, dynamicLayer, pageTableTexture);
}

bool HairShadowTexelTakesDepth(uint2 texel, HairShadowView view, bool dynamicLayer, uint pageTable)
{
    RWTexture2DArray<uint> pageTableTexture = ResourceDescriptorHeap[pageTable];
    const uint2 page = VsmVirtualPageCoordsFromPixel(texel, view);
    return VsmPageEntryCanRasterLayer(
        pageTableTexture[uint3(VsmWrappedPageCoords(page, view), view.pageTableLayer)], dynamicLayer);
}

bool HairShadowWriteDepth(uint2 texel, float depth, HairShadowView view, bool dynamicLayer, uint pageTable, uint staticPages,
    uint dynamicPages)
{
    const uint2 page = VsmVirtualPageCoordsFromPixel(texel, view);
    return VsmWriterWriteDepthAtVirtualTexel(page, texel, depth, view, dynamicLayer, pageTable, staticPages, dynamicPages);
}

#endif // BR_HAIR_SHADOW_CASTER_V1_HLSLI
