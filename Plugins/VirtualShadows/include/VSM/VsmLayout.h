#pragma once

// The virtual shadow map's fixed layout: its limits and sizes, the page table and physical page bit layouts, the helpers that
// derive sizes from them, and the GPU structs its buffers hold (each matches its HLSL twin; the static_asserts check the
// sizes). Constants and plain data only: no settings, globals or graph types. The names keep their CLodVirtualShadow prefix
// until the shaders that share them move with the VSM.

#include <algorithm>
#include <cmath>
#include <cstdint>

#include <DirectXMath.h>

#include "VSM/VsmTypes.h"

inline constexpr uint32_t CLodVirtualShadowMaxSupportedClipmapCount = vsm::kMaxDirectionalClipmapCount;
inline constexpr uint32_t CLodVirtualShadowDefaultClipmapCount = 22u;
// Page-table slices; mirrors clodVirtualShadowClipmap.hlsli. The sun's clip i is slice i. Each spot or point light face
// owns two more after them: mip 0 fills the first, mips 1-7 are packed into the second.
inline constexpr uint32_t CLodVirtualShadowMaxLocalFaceCount = 48u;
inline constexpr uint32_t CLodVirtualShadowLocalSlicesPerFace = 2u;
inline constexpr uint32_t CLodVirtualShadowLocalMipCount = 8u;
inline constexpr uint32_t CLodVirtualShadowFirstLocalSlice = CLodVirtualShadowMaxSupportedClipmapCount;
inline constexpr uint32_t CLodVirtualShadowMaxSliceCount =
    CLodVirtualShadowMaxSupportedClipmapCount + CLodVirtualShadowMaxLocalFaceCount * CLodVirtualShadowLocalSlicesPerFace;
inline constexpr uint32_t CLodVirtualShadowInvalidSlice = CLodVirtualShadowMaxSliceCount;
// The clip info buffer holds one row per slice, then one view row per camera buffer index naming the slice that camera
// renders. A shadow view with a camera buffer index at or past CLodVirtualShadowMaxViewRowCount renders nothing.
inline constexpr uint32_t CLodVirtualShadowMaxViewRowCount = 512u;
inline constexpr uint32_t CLodVirtualShadowViewRowBase = CLodVirtualShadowMaxSliceCount;
inline constexpr uint32_t CLodVirtualShadowClipInfoRowCount = CLodVirtualShadowViewRowBase + CLodVirtualShadowMaxViewRowCount;
inline constexpr uint32_t CLodVirtualShadowPhysicalPageSize = 128u;
inline constexpr uint32_t CLodVirtualShadowFixedVirtualPageCountPerAxis = 128u;
inline constexpr uint32_t CLodVirtualShadowFixedVirtualResolution =
    CLodVirtualShadowFixedVirtualPageCountPerAxis * CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowDefaultVirtualResolution = CLodVirtualShadowFixedVirtualResolution;
inline constexpr uint32_t CLodVirtualShadowMaxVirtualResolution = CLodVirtualShadowFixedVirtualResolution;
inline constexpr uint32_t CLodVirtualShadowDefaultPageTableResolution =
    CLodVirtualShadowDefaultVirtualResolution / CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowMaxPageTableResolution =
    CLodVirtualShadowMaxVirtualResolution / CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowMinBackingResolution = 4096u;
inline constexpr uint32_t CLodVirtualShadowMediumBackingResolution = 8192u;
inline constexpr uint32_t CLodVirtualShadowMaxBackingResolution = 16384u;
inline constexpr uint32_t CLodVirtualShadowDefaultBackingResolution = CLodVirtualShadowMaxBackingResolution;
inline constexpr uint32_t CLodVirtualShadowDefaultPhysicalAtlasPagesWide =
    CLodVirtualShadowDefaultBackingResolution / CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowDefaultPhysicalAtlasPagesHigh =
    CLodVirtualShadowDefaultBackingResolution / CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowMaxPhysicalAtlasPagesWide =
    CLodVirtualShadowMaxBackingResolution / CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowMaxPhysicalAtlasPagesHigh =
    CLodVirtualShadowMaxBackingResolution / CLodVirtualShadowPhysicalPageSize;
inline constexpr uint32_t CLodVirtualShadowDefaultPhysicalPageCount =
    CLodVirtualShadowDefaultPhysicalAtlasPagesWide * CLodVirtualShadowDefaultPhysicalAtlasPagesHigh;
inline constexpr uint32_t CLodVirtualShadowMaxPhysicalPageCount =
    CLodVirtualShadowMaxPhysicalAtlasPagesWide * CLodVirtualShadowMaxPhysicalAtlasPagesHigh;
inline constexpr float CLodVirtualShadowDefaultDirectionalLodBias = 1.2f;
inline constexpr float CLodVirtualShadowDefaultDirectionalSourceAngleDegrees = 6.0f;
inline constexpr uint32_t CLodVirtualShadowDefaultLocalMaxFaces = 24u;
inline constexpr float CLodVirtualShadowDefaultLocalLodBias = 0.0f;
inline constexpr float CLodVirtualShadowDefaultLocalMovingLodBias = 1.0f;
inline constexpr uint32_t CLodVirtualShadowLocalMovingHoldFrames = 30u;
inline constexpr uint32_t CLodVirtualShadowDefaultSmrtRayCountDirectional = 2u;
inline constexpr uint32_t CLodVirtualShadowDefaultSmrtSamplesPerRayDirectional = 3u;
inline constexpr float CLodVirtualShadowDefaultSmrtMaxRayAngleFromLightDegrees = 5.0f;
inline constexpr float CLodVirtualShadowDefaultSmrtRayLengthScaleDirectional = 1.0f;
inline constexpr float CLodVirtualShadowDefaultSmrtMaxTraceDistanceWorld = 1500.0f;
// SMRT rays are cut where their sideways drift from the receiver, in texels of the receiver's clipmap, reaches this. It
// keeps the trace inside the pages the receiver's neighborhood allocated whatever the world's scale: a world-unit length
// that suits one scene leaves the allocated pages in another, and a ray that reads an unallocated page is rejected.
inline constexpr float CLodVirtualShadowDefaultSmrtMaxLateralTexels = 32.0f;
inline constexpr bool CLodVirtualShadowDefaultReceiverTraceEnabled = true;
inline constexpr uint32_t CLodVirtualShadowDefaultReceiverTraceSampleCount = 8u;
inline constexpr float CLodVirtualShadowDefaultReceiverTraceMaxDistanceWorld = 256.0f;
inline constexpr float CLodVirtualShadowDefaultReceiverTraceUncertaintyScale = 1.5f;
inline constexpr float CLodVirtualShadowDefaultReceiverTraceDepthSafetyScale = 4.0f;
inline constexpr uint32_t CLodVirtualShadowMarkTileSize = 16u;
inline constexpr uint32_t CLodVirtualShadowBlockPagesPerAxis = 4u;
inline constexpr uint32_t CLodVirtualShadowReceiverSubpagesPerAxis = 4u;
inline constexpr uint32_t CLodVirtualShadowMaxReceiverPageCount =
    CLodVirtualShadowMaxPageTableResolution *
    CLodVirtualShadowMaxPageTableResolution *
    CLodVirtualShadowMaxSliceCount;
inline constexpr uint32_t CLodVirtualShadowBlockPackedPhysicalPageIndexCount =
    (CLodVirtualShadowBlockPagesPerAxis * CLodVirtualShadowBlockPagesPerAxis) / 2u;
inline constexpr uint32_t CLodVirtualShadowMaxBlocksPerAxis =
    (CLodVirtualShadowMaxPageTableResolution + CLodVirtualShadowBlockPagesPerAxis - 1u) / CLodVirtualShadowBlockPagesPerAxis;
inline constexpr uint32_t CLodVirtualShadowMaxBlocksPerClipmap =
    CLodVirtualShadowMaxBlocksPerAxis * CLodVirtualShadowMaxBlocksPerAxis;
inline constexpr uint32_t CLodVirtualShadowMaxMarkedBlockCount =
    CLodVirtualShadowMaxBlocksPerClipmap * CLodVirtualShadowMaxSliceCount;
inline constexpr uint32_t CLodVirtualShadowMaxMarkTileGridDimension = 512u;
inline constexpr uint32_t CLodVirtualShadowMaxMarkTileCount =
    CLodVirtualShadowMaxMarkTileGridDimension * CLodVirtualShadowMaxMarkTileGridDimension;
inline constexpr uint32_t CLodVirtualShadowMaxAllocationRequests = 1u << 16;
inline constexpr uint32_t CLodVirtualShadowMaxInvalidationInputs = 1u << 16;
inline constexpr uint32_t CLodVirtualShadowPredictiveCandidateCapacity = 1u << 16;
inline constexpr uint32_t CLodVirtualShadowPredictiveRawPageCapacity = 1u << 20;
inline constexpr uint32_t CLodVirtualShadowFallbackDependencyHashCapacity = 1u << 17;
inline constexpr uint32_t CLodVirtualShadowClipmapValidFlag = 0x1u;
inline constexpr uint32_t CLodVirtualShadowClipmapInvalidateFlag = 0x2u;
inline constexpr uint32_t CLodVirtualShadowClipmapDynamicSkinnedFlag = 0x4u;
inline constexpr uint32_t CLodVirtualShadowClipmapLocalFlag = 0x8u;
inline constexpr uint32_t CLodVirtualShadowClipmapCubeFlag = 0x10u;
inline constexpr uint32_t CLodVirtualShadowPageAllocatedMask = 0x80000000u;
inline constexpr uint32_t CLodVirtualShadowPageDirtyMask = 0x40000000u;
inline constexpr uint32_t CLodVirtualShadowPageContentValidMask = 0x20000000u;
inline constexpr uint32_t CLodVirtualShadowPageVisitedMask = 0x10000000u;
inline constexpr uint32_t CLodVirtualShadowPageRerenderedThisFrameMask = 0x08000000u;
inline constexpr uint32_t CLodVirtualShadowPageAdmittedThisFrameMask = 0x04000000u;
inline constexpr uint32_t CLodVirtualShadowDynamicContentMask = 0x01000000u;
inline constexpr uint32_t CLodVirtualShadowPhysicalPageIndexMask = 0x00FFFFFFu;
inline constexpr uint32_t CLodVirtualShadowPhysicalPageResidentFlag = 0x1u;
inline constexpr uint32_t CLodVirtualShadowPhysicalPageAllocationGenerationShift = 1u;
inline constexpr uint32_t CLodVirtualShadowInvalidationFlagUsePreviousBounds = 0x1u;
inline constexpr uint32_t CLodVirtualShadowInvalidationFlagUseCurrentBounds = 0x2u;

constexpr uint32_t CLodVirtualShadowDirtyWordCount(uint32_t physicalPageCount)
{
    return (physicalPageCount + 31u) / 32u;
}

constexpr uint32_t CLodVirtualShadowBlockCountPerAxis(uint32_t pageTableResolution)
{
    return (pageTableResolution + CLodVirtualShadowBlockPagesPerAxis - 1u) / CLodVirtualShadowBlockPagesPerAxis;
}

constexpr uint32_t CLodVirtualShadowSanitizeBackingResolution(uint32_t backingResolution)
{
    if (backingResolution <= CLodVirtualShadowMinBackingResolution) {
        return CLodVirtualShadowMinBackingResolution;
    }

    if (backingResolution <= CLodVirtualShadowMediumBackingResolution) {
        return CLodVirtualShadowMediumBackingResolution;
    }

    return CLodVirtualShadowMaxBackingResolution;
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPageAxisLimitFromBackingResolution(uint32_t backingResolution)
{
    return CLodVirtualShadowSanitizeBackingResolution(backingResolution) / CLodVirtualShadowPhysicalPageSize;
}

constexpr uint32_t CLodVirtualShadowMaxPhysicalPageCountFromBackingResolution(uint32_t backingResolution)
{
    const uint32_t axisLimit = CLodVirtualShadowPhysicalAtlasPageAxisLimitFromBackingResolution(backingResolution);
    return axisLimit * axisLimit;
}

constexpr uint32_t CLodVirtualShadowPredictedPageListCapacity()
{
    return CLodVirtualShadowMaxInvalidationInputs;
}

constexpr uint32_t CLodVirtualShadowPredictedPageBitsetWordCount()
{
    return (CLodVirtualShadowPredictedPageListCapacity() + 31u) / 32u;
}

constexpr uint32_t CLodVirtualShadowSanitizeVirtualResolution(uint32_t virtualResolution)
{
    (void)virtualResolution;
    return CLodVirtualShadowFixedVirtualResolution;
}

constexpr uint32_t CLodVirtualShadowPageTableResolutionFromVirtualResolution(uint32_t virtualResolution)
{
    return CLodVirtualShadowSanitizeVirtualResolution(virtualResolution) / CLodVirtualShadowPhysicalPageSize;
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPagesWideFromPageCount(
    uint32_t maxPhysicalPages,
    uint32_t maxAtlasPagesWide = CLodVirtualShadowMaxPhysicalAtlasPagesWide)
{
    if (maxPhysicalPages == 0u) {
        return 0u;
    }

    const uint32_t sanitizedAtlasPagesWide = maxAtlasPagesWide > CLodVirtualShadowMaxPhysicalAtlasPagesWide
        ? CLodVirtualShadowMaxPhysicalAtlasPagesWide
        : maxAtlasPagesWide;

    return maxPhysicalPages < sanitizedAtlasPagesWide
        ? maxPhysicalPages
        : sanitizedAtlasPagesWide;
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPagesHighFromPageCount(uint32_t maxPhysicalPages, uint32_t atlasPagesWide)
{
    return atlasPagesWide == 0u ? 0u : ((maxPhysicalPages + atlasPagesWide - 1u) / atlasPagesWide);
}

constexpr uint32_t CLodVirtualShadowSanitizePhysicalPageCount(uint32_t maxPhysicalPages)
{
    return maxPhysicalPages > CLodVirtualShadowMaxPhysicalPageCount
        ? CLodVirtualShadowMaxPhysicalPageCount
        : maxPhysicalPages;
}

constexpr uint32_t CLodVirtualShadowSanitizePhysicalPageCount(uint32_t maxPhysicalPages, uint32_t maxSupportedPhysicalPages)
{
    const uint32_t sanitizedMaxSupportedPhysicalPages =
        maxSupportedPhysicalPages > CLodVirtualShadowMaxPhysicalPageCount
        ? CLodVirtualShadowMaxPhysicalPageCount
        : maxSupportedPhysicalPages;
    return maxPhysicalPages > sanitizedMaxSupportedPhysicalPages
        ? sanitizedMaxSupportedPhysicalPages
        : maxPhysicalPages;
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPagesWideFromPhysicalPageCount(uint32_t maxPhysicalPages)
{
    return CLodVirtualShadowPhysicalAtlasPagesWideFromPageCount(
        CLodVirtualShadowSanitizePhysicalPageCount(maxPhysicalPages));
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPagesWideFromPhysicalPageCount(
    uint32_t maxPhysicalPages,
    uint32_t backingResolution)
{
    const uint32_t sanitizedMaxPhysicalPages = CLodVirtualShadowSanitizePhysicalPageCount(
        maxPhysicalPages,
        CLodVirtualShadowMaxPhysicalPageCountFromBackingResolution(backingResolution));
    return CLodVirtualShadowPhysicalAtlasPagesWideFromPageCount(
        sanitizedMaxPhysicalPages,
        CLodVirtualShadowPhysicalAtlasPageAxisLimitFromBackingResolution(backingResolution));
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPagesHighFromPhysicalPageCount(uint32_t maxPhysicalPages)
{
    const uint32_t physicalPageCount = CLodVirtualShadowSanitizePhysicalPageCount(maxPhysicalPages);
    const uint32_t atlasPagesWide = CLodVirtualShadowPhysicalAtlasPagesWideFromPageCount(physicalPageCount);
    return CLodVirtualShadowPhysicalAtlasPagesHighFromPageCount(physicalPageCount, atlasPagesWide);
}

constexpr uint32_t CLodVirtualShadowPhysicalAtlasPagesHighFromPhysicalPageCount(
    uint32_t maxPhysicalPages,
    uint32_t backingResolution)
{
    const uint32_t physicalPageCount = CLodVirtualShadowSanitizePhysicalPageCount(
        maxPhysicalPages,
        CLodVirtualShadowMaxPhysicalPageCountFromBackingResolution(backingResolution));
    const uint32_t atlasPagesWide = CLodVirtualShadowPhysicalAtlasPagesWideFromPhysicalPageCount(
        physicalPageCount,
        backingResolution);
    return CLodVirtualShadowPhysicalAtlasPagesHighFromPageCount(physicalPageCount, atlasPagesWide);
}

constexpr uint32_t CLodVirtualShadowMaxDirectionalPageViewInfoEntryCount()
{
    return CLodVirtualShadowMaxSupportedClipmapCount *
        CLodVirtualShadowMaxPageTableResolution *
        CLodVirtualShadowMaxPageTableResolution;
}

struct CLodVirtualShadowResolutionConfig
{
    uint32_t virtualResolution = CLodVirtualShadowDefaultVirtualResolution;
    uint32_t pageTableResolution = CLodVirtualShadowDefaultPageTableResolution;
    uint32_t physicalAtlasPagesWide = CLodVirtualShadowDefaultPhysicalAtlasPagesWide;
    uint32_t physicalAtlasPagesHigh = CLodVirtualShadowDefaultPhysicalAtlasPagesHigh;
    uint32_t maxPhysicalPages = CLodVirtualShadowDefaultPhysicalPageCount;
    uint32_t maxAllocationRequests = (std::min)(CLodVirtualShadowDefaultPhysicalPageCount, CLodVirtualShadowMaxAllocationRequests);
    float directionalLodBias = CLodVirtualShadowDefaultDirectionalLodBias;
};

constexpr CLodVirtualShadowResolutionConfig CLodVirtualShadowBuildResolutionConfig(
    uint32_t virtualResolution,
    uint32_t maxPhysicalPages,
    float directionalLodBias = CLodVirtualShadowDefaultDirectionalLodBias,
    uint32_t backingResolution = CLodVirtualShadowDefaultBackingResolution)
{
    const uint32_t sanitizedVirtualResolution = CLodVirtualShadowSanitizeVirtualResolution(virtualResolution);
    const uint32_t maxSupportedPhysicalPages = CLodVirtualShadowMaxPhysicalPageCountFromBackingResolution(backingResolution);
    const uint32_t sanitizedMaxPhysicalPages = CLodVirtualShadowSanitizePhysicalPageCount(
        maxPhysicalPages,
        maxSupportedPhysicalPages);
    const uint32_t physicalAtlasPagesWide = CLodVirtualShadowPhysicalAtlasPagesWideFromPhysicalPageCount(
        sanitizedMaxPhysicalPages,
        backingResolution);

    return {
        .virtualResolution = sanitizedVirtualResolution,
        .pageTableResolution = CLodVirtualShadowPageTableResolutionFromVirtualResolution(sanitizedVirtualResolution),
        .physicalAtlasPagesWide = physicalAtlasPagesWide,
        .physicalAtlasPagesHigh = CLodVirtualShadowPhysicalAtlasPagesHighFromPageCount(sanitizedMaxPhysicalPages, physicalAtlasPagesWide),
        .maxPhysicalPages = sanitizedMaxPhysicalPages,
        .maxAllocationRequests = (std::min)(sanitizedMaxPhysicalPages, CLodVirtualShadowMaxAllocationRequests),
        .directionalLodBias = directionalLodBias,
    };
}

constexpr CLodVirtualShadowResolutionConfig CLodVirtualShadowBuildResolutionConfig(uint32_t virtualResolution)
{
    return CLodVirtualShadowBuildResolutionConfig(
        virtualResolution,
        CLodVirtualShadowDefaultPhysicalPageCount,
        CLodVirtualShadowDefaultDirectionalLodBias,
        CLodVirtualShadowDefaultBackingResolution);
}

constexpr CLodVirtualShadowResolutionConfig CLodVirtualShadowBuildResolutionConfig()
{
    return CLodVirtualShadowBuildResolutionConfig(
        CLodVirtualShadowFixedVirtualResolution,
        CLodVirtualShadowDefaultPhysicalPageCount,
        CLodVirtualShadowDefaultDirectionalLodBias,
        CLodVirtualShadowDefaultBackingResolution);
}

static_assert(
    (CLodVirtualShadowDefaultVirtualResolution % CLodVirtualShadowPhysicalPageSize) == 0u,
    "CLod virtual shadow resolution must be divisible by the page size");

static_assert(
    (CLodVirtualShadowMaxVirtualResolution % CLodVirtualShadowPhysicalPageSize) == 0u,
    "CLod max virtual shadow resolution must be divisible by the page size");

static_assert(
    CLodVirtualShadowDefaultClipmapCount <= CLodVirtualShadowMaxSupportedClipmapCount,
    "Default VSM clipmap count must not exceed the supported maximum");

static_assert(
    CLodVirtualShadowMaxPhysicalPageCount <= CLodVirtualShadowPhysicalPageIndexMask,
    "VSM physical page count must fit in the page table physical page index bits");
static_assert(
    CLodVirtualShadowMaxPhysicalPageCount <= (1u << 14u),
    "Packed VSM transient records reserve 14 bits for physical page indices");
static_assert(
    CLodVirtualShadowMaxPageTableResolution <= (1u << 7u),
    "Packed VSM page-job records reserve 7 bits per page coordinate");
static_assert(
    CLodVirtualShadowMaxSupportedClipmapCount <= (1u << 5u),
    "The visible-cluster VSM payload reserves 5 bits for a clip index");
static_assert(
    CLodVirtualShadowMaxSliceCount < (1u << 8u),
    "Packed VSM predicted pages reserve 8 bits for slice indices");

struct CLodVirtualShadowClipmapInfo
{
    float worldOriginX = 0.0f;
    float worldOriginY = 0.0f;
    float worldOriginZ = 0.0f;
    float texelWorldSize = 0.0f;
    uint32_t pageOffsetX = 0u;
    uint32_t pageOffsetY = 0u;
    uint32_t pageTableLayer = 0u;
    uint32_t shadowCameraBufferIndex = 0xFFFFFFFFu;
    uint32_t clipLevel = 0u;
    uint32_t flags = 0u;
    int32_t clearOffsetX = 0;
    int32_t clearOffsetY = 0;
    float directionalLodBias = CLodVirtualShadowDefaultDirectionalLodBias;
    uint32_t virtualResolution = CLodVirtualShadowDefaultVirtualResolution;
    uint32_t pageTableResolution = CLodVirtualShadowDefaultPageTableResolution;
    uint32_t physicalAtlasPagesWide = CLodVirtualShadowDefaultPhysicalAtlasPagesWide;
    uint32_t physicalAtlasPagesHigh = CLodVirtualShadowDefaultPhysicalAtlasPagesHigh;
    int32_t unwrappedPageOffsetX = 0;
    int32_t unwrappedPageOffsetY = 0;
    float depthNear = 0.0f;
    float depthRange = 1.0f;
};

static_assert(sizeof(CLodVirtualShadowClipmapInfo) == 84u, "CLodVirtualShadowClipmapInfo size must match HLSL");

struct CLodVirtualShadowMainCameraInfo
{
    DirectX::XMFLOAT4 positionWorldSpace{};
    DirectX::XMMATRIX viewInverse{};
    DirectX::XMMATRIX projectionInverse{};
    // The camera that rendered the linear depth page marking reads. Marking runs
    // before this frame writes that depth, so these are the previous frame's.
    DirectX::XMMATRIX markDepthViewInverse{};
    DirectX::XMMATRIX markDepthProjectionInverse{};
};

static_assert(sizeof(CLodVirtualShadowMainCameraInfo) == 272u, "CLodVirtualShadowMainCameraInfo size must match HLSL");

struct CLodVirtualShadowCompactShadowCameraInfo
{
    DirectX::XMMATRIX view{};
    DirectX::XMMATRIX projection{};
    DirectX::XMMATRIX viewProjection{};
    uint32_t isOrtho = 0u;
    uint32_t pad[3] = {};
};

static_assert(sizeof(CLodVirtualShadowCompactShadowCameraInfo) == 208u, "CLodVirtualShadowCompactShadowCameraInfo size must match HLSL");

struct CLodVirtualShadowMarkClipmapData
{
    float texelWorldSize = 0.0f;
    uint32_t pageOffsetX = 0u;
    uint32_t pageOffsetY = 0u;
    uint32_t pageTableLayer = 0u;
    uint32_t flags = 0u;
    uint32_t virtualResolution = CLodVirtualShadowDefaultVirtualResolution;
    uint32_t pageTableResolution = CLodVirtualShadowDefaultPageTableResolution;
    uint32_t physicalAtlasPagesWide = CLodVirtualShadowDefaultPhysicalAtlasPagesWide;
    uint32_t physicalAtlasPagesHigh = CLodVirtualShadowDefaultPhysicalAtlasPagesHigh;
    float directionalLodBias = CLodVirtualShadowDefaultDirectionalLodBias;
    int32_t unwrappedPageOffsetX = 0;
    int32_t unwrappedPageOffsetY = 0;
    DirectX::XMMATRIX shadowViewProjection{};
};

static_assert(sizeof(CLodVirtualShadowMarkClipmapData) == 112u, "CLodVirtualShadowMarkClipmapData size must match HLSL");

struct CLodVirtualShadowMarkTileWorkItem
{
    uint32_t tileCoordX = 0u;
    uint32_t tileCoordY = 0u;
    uint32_t minDepthBits = 0x7F7FFFFFu;
    uint32_t maxDepthBits = 0u;
};

static_assert(sizeof(CLodVirtualShadowMarkTileWorkItem) == 16u, "CLodVirtualShadowMarkTileWorkItem size must match HLSL");

struct CLodVirtualShadowBlockMeta
{
    uint32_t packedVirtualBlockOrigin = 0u;
    uint32_t packedWrappedBlockOrigin = 0u;
    uint32_t activePageMask = 0u;
    uint32_t packedActiveRectAndFlags = 0u;
    uint32_t packedPhysicalPageIndices[CLodVirtualShadowBlockPackedPhysicalPageIndexCount] = {};
};

static_assert(sizeof(CLodVirtualShadowBlockMeta) == 48u, "CLodVirtualShadowBlockMeta size must match HLSL");

struct CLodVirtualShadowPageAllocationRequest
{
    uint32_t virtualAddress = 0u;
    uint32_t clipmapIndex = 0u;
    uint32_t priority = 0u;
    uint32_t flags = 0u;
};

static_assert(sizeof(CLodVirtualShadowPageAllocationRequest) == 16u, "CLodVirtualShadowPageAllocationRequest size must match HLSL");

struct CLodVirtualShadowInvalidationInput
{
    uint32_t perMeshInstanceBufferIndex = 0u;
    uint32_t flags = 0u;
    uint32_t clipmapMask = 0xFFFFFFFFu;
    uint32_t pad1 = 0u;
};

static_assert(sizeof(CLodVirtualShadowInvalidationInput) == 16u, "CLodVirtualShadowInvalidationInput size must match HLSL");

struct CLodVirtualShadowPageToken
{
    uint32_t physicalPageIndex = 0xFFFFFFFFu;
    uint32_t allocationGeneration = 0u;
    uint32_t contentGeneration = 0u;
    uint32_t ownerClipmapIndex = 0xFFFFFFFFu;
    uint32_t ownerVirtualAddress = 0xFFFFFFFFu;
};

struct CLodVirtualShadowUpgradeInvalidationInput
{
    CLodVirtualShadowPageToken page{};
    uint32_t sourceGroupGlobalIndex = 0xFFFFFFFFu;
    uint32_t residencyGeneration = 0u;
    uint32_t pad0 = 0u;
};

static_assert(sizeof(CLodVirtualShadowUpgradeInvalidationInput) == 32u, "CLodVirtualShadowUpgradeInvalidationInput size must match HLSL");

struct CLodVirtualShadowPredictiveInvalidationCandidate
{
    DirectX::XMFLOAT4 worldCenterAndRadius{};
    uint32_t shadowClipmapIndex = 0xFFFFFFFFu;
    uint32_t sourceGroupGlobalIndex = 0xFFFFFFFFu;
    uint32_t perMeshInstanceBufferIndex = 0xFFFFFFFFu;
    uint32_t observedFrameIndex = 0u;
};

static_assert(sizeof(CLodVirtualShadowPredictiveInvalidationCandidate) == 32u, "CLodVirtualShadowPredictiveInvalidationCandidate size must match HLSL");

struct CLodVirtualShadowPredictedRawPage
{
    uint32_t sourceGroupGlobalIndex = 0xFFFFFFFFu;
    uint32_t physicalClipmapVirtualLow = 0u;
    uint32_t virtualHighAndInstance = 0u;
    uint32_t allocationGeneration = 0u;
    uint32_t contentGeneration = 0u;
};

static_assert(sizeof(CLodVirtualShadowPredictedRawPage) == 20u, "CLodVirtualShadowPredictedRawPage size must match HLSL");

struct CLodVirtualShadowPredictedPage
{
    uint32_t sourceGroupGlobalIndex = 0xFFFFFFFFu;
    uint32_t physicalClipmapVirtualLow = 0u;
    uint32_t virtualHighAndInstance = 0u;
    uint32_t allocationGeneration = 0u;
    uint32_t contentGeneration = 0u;

    [[nodiscard]] uint32_t PhysicalPageIndex() const noexcept {
        return physicalClipmapVirtualLow & 0x3FFFu;
    }
    // The slice: 5 bits here, the high 3 in virtualHighAndInstance bits 1-3.
    [[nodiscard]] uint32_t ClipmapIndex() const noexcept {
        return ((physicalClipmapVirtualLow >> 14u) & 0x1Fu) | (((virtualHighAndInstance >> 1u) & 0x7u) << 5u);
    }
    [[nodiscard]] uint32_t VirtualAddress() const noexcept {
        return ((physicalClipmapVirtualLow >> 19u) & 0x1FFFu) |
            ((virtualHighAndInstance & 1u) << 13u);
    }
};

static_assert(sizeof(CLodVirtualShadowPredictedPage) == 20u, "CLodVirtualShadowPredictedPage size must match HLSL");

struct CLodVirtualShadowPhysicalPageMeta
{
    uint32_t ownerVirtualAddress = 0u;
    uint32_t lastTouchedFrame = 0u;
    uint32_t flags = 0u;
    uint32_t ownerClipmapIndex = 0u;
};

static_assert(sizeof(CLodVirtualShadowPhysicalPageMeta) == 16u, "CLodVirtualShadowPhysicalPageMeta size must match HLSL");

constexpr bool CLodVirtualShadowPageTokenMatches(
    const CLodVirtualShadowPageToken& token,
    const CLodVirtualShadowPhysicalPageMeta& metadata,
    uint32_t pageEntry)
{
    return
        (metadata.flags & CLodVirtualShadowPhysicalPageResidentFlag) != 0u &&
        metadata.ownerVirtualAddress == token.ownerVirtualAddress &&
        metadata.ownerClipmapIndex == token.ownerClipmapIndex &&
        (metadata.flags >> CLodVirtualShadowPhysicalPageAllocationGenerationShift) ==
            token.allocationGeneration &&
        metadata.lastTouchedFrame == token.contentGeneration &&
        (pageEntry & (CLodVirtualShadowPageAllocatedMask |
            CLodVirtualShadowPageContentValidMask)) ==
            (CLodVirtualShadowPageAllocatedMask |
                CLodVirtualShadowPageContentValidMask) &&
        (pageEntry & CLodVirtualShadowPhysicalPageIndexMask) ==
            token.physicalPageIndex;
}

struct CLodVirtualShadowPageListHeader
{
    uint32_t freePageCount = 0u;
    uint32_t reusablePageCount = 0u;
    uint32_t pad0 = 0u;
    uint32_t pad1 = 0u;
};

static_assert(sizeof(CLodVirtualShadowPageListHeader) == 16u, "CLodVirtualShadowPageListHeader size must match HLSL");

struct CLodVirtualShadowRuntimeState
{
    uint32_t clipmapCount = 0u;
    uint32_t supportedClipmapCount = 0u;
    uint32_t virtualResolution = 0u;
    uint32_t pageTableResolution = 0u;
    uint32_t physicalAtlasPagesWide = 0u;
    uint32_t physicalAtlasPagesHigh = 0u;
    uint32_t maxPhysicalPages = 0u;
    uint32_t maxAllocationRequests = 0u;
    float directionalLodBias = CLodVirtualShadowDefaultDirectionalLodBias;
};

static_assert(sizeof(CLodVirtualShadowRuntimeState) == 36u, "CLodVirtualShadowRuntimeState size must match expected layout");

struct CLodVirtualShadowStats
{
    uint32_t activeClipmapCount = 0u;
    uint32_t validClipmapCount = 0u;
    uint32_t allocationRequestCount = 0u;
    uint32_t allocationDispatchGroupCount = 0u;
    uint32_t freePhysicalPageCount = 0u;
    uint32_t reusablePhysicalPageCount = 0u;
    uint32_t setupResetApplied = 0u;
    uint32_t markRequestOverflowCount = 0u;
    uint32_t setupResetForced = 0u;
    uint32_t setupResetNoPreviousState = 0u;
    uint32_t setupResetStructureMismatch = 0u;
    uint32_t setupResetLightDirectionChanged = 0u;
    float currentAllocationPercentage = 0.0f;
    float targetPressureLodBias = 0.0f;
    float smoothedPressureLodBias = 0.0f;
    uint32_t framesSinceOverBudget = 0u;
    uint32_t configuredPageRenderBudget = 0u;
    uint32_t configuredUpgradePageRenderBudget = 0u;
    uint32_t normalEligiblePageCount = 0u;
    uint32_t normalAdmittedPageCount = 0u;
    uint32_t normalDeferredPageCount = 0u;
    uint32_t upgradeEligiblePageCount = 0u;
    uint32_t upgradeAdmittedPageCount = 0u;
    uint32_t upgradeDeferredPageCount = 0u;
    uint32_t invalidUpgradeDependencyCount = 0u;
    uint32_t admittedPageCount = 0u;
    uint32_t normalRenderedPageCount = 0u;
    uint32_t upgradeRenderedPageCount = 0u;
    uint32_t upgradeCandidateInputCount = 0u;
    uint32_t upgradeRawPageCount = 0u;
    uint32_t upgradeRawPageOverflowCount = 0u;
    uint32_t readyUpgradePageCount = 0u;
    uint32_t readyUpgradePageOverflowCount = 0u;
    uint32_t upgradeCandidateAppendOverflowCount = 0u;
    uint32_t cumulativeUpgradePageAdmittedCount = 0u;
    uint32_t cumulativeUpgradePageRenderedCount = 0u;
    uint32_t cumulativeUpgradeCandidateAppendOverflowCount = 0u;
    uint32_t cumulativeUpgradeQueueOverflowCount = 0u;
    uint32_t upgradeInvalidationInputCount = 0u;
    uint32_t upgradeInvalidationRejectedInputCount = 0u;
    uint32_t upgradeInvalidationAllocatedPageTouchCount = 0u;
    uint32_t cumulativeUpgradeInvalidationInputCount = 0u;
    uint32_t cumulativeUpgradeInvalidationAllocatedPageTouchCount = 0u;
    uint32_t pageTableOwnerMismatchCount = 0u;
    uint32_t contentValidOwnerMismatchCount = 0u;
    uint32_t newlyAllocatedPageCount = 0u;
    uint32_t physicalPageClearCount = 0u;
    uint32_t dynamicPageClearCount = 0u;
    uint32_t composedPageCount = 0u;
    uint32_t markResidentTagMismatchCount = 0u;
    uint32_t renderedWithoutMatchingClearCount = 0u;
    uint32_t syntheticEmptyValidPageCount = 0u;
    uint32_t blockExpandedRequestedRecordCount = 0u;
    uint32_t blockExpandedCommittedRecordCount = 0u;
    uint32_t blockExpandedDroppedRecordCount = 0u;
    uint32_t rasterWorkDroppedCount = 0u;
    uint32_t emptyAdmittedCompletedCount = 0u;
    uint32_t upgradeCooldownDeferredPageCount = 0u;
    uint32_t setupWrappedClearedPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t setupStaleDirtyClearedPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t markResidentCleanHits[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t markResidentDirtyHits[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t preAllocateNonZeroPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t preAllocateDirtyPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t selectedPixels[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t projectionRejectedPixels[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t requestedPages[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t nonZeroPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t allocatedPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t dirtyPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t clearedUnwrittenDirtyPages[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t visitedPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t visitedDirtyPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t predictiveInvalidatedPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t invalidatedCurrentBoundsPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    uint32_t invalidatedPreviousBoundsPageTableEntries[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    // Receiver-side outcome of the primary deferred pass's directional lookup,
    // counted per pixel (only while frame telemetry is enabled).
    uint32_t receiverLookupPixels = 0u;
    uint32_t receiverPreferredSampledPixels = 0u;
    uint32_t receiverFallbackOnePixels = 0u;
    uint32_t receiverFallbackTwoPixels = 0u;
    uint32_t receiverNoSamplePixels = 0u;
    uint32_t receiverPreferredUnallocatedPixels = 0u;
    uint32_t receiverPreferredNotVisitedPixels = 0u;
    uint32_t receiverPreferredNoContentPixels = 0u;
    uint32_t receiverPreferredTagMismatchPixels = 0u;
    uint32_t receiverPreferredDepthMissingPixels = 0u;
    uint32_t receiverTexelClearedPixels = 0u;
    uint32_t receiverShadowedPixels = 0u;
    // Reprojected against the previous frame (CLodReceiverHistory).
    uint32_t receiverHistoryValidPixels = 0u;
    uint32_t receiverFlipPixels = 0u;
    uint32_t receiverHardFlipPixels = 0u;
    uint32_t receiverFlipClipChangedPixels = 0u;
    uint32_t receiverFlipSamePagePixels = 0u;
    uint32_t receiverFlipPageChangedPixels = 0u;
    uint32_t receiverHardFlipSamePagePixels = 0u;
    uint32_t receiverSoftOnlyFlipPixels = 0u;
    uint32_t receiverFlipToLitPixels = 0u;
    uint32_t receiverFlipPageChangedByClip[CLodVirtualShadowMaxSupportedClipmapCount] = {};
    // Screen-centre probe: current/previous packed outcome and physical page.
    uint32_t receiverProbe[4] = {};
};

static_assert(
    sizeof(CLodVirtualShadowStats) == (83u * sizeof(uint32_t)) + (19u * CLodVirtualShadowMaxSupportedClipmapCount * sizeof(uint32_t)),
    "CLodVirtualShadowStats size must match HLSL");

inline float CLodVirtualShadowAutomaticDirectionalLodBiasFromBudget(uint32_t maxPhysicalPages, float autoLodBiasScale)
{
    const uint32_t sanitizedMaxPhysicalPages = CLodVirtualShadowSanitizePhysicalPageCount(maxPhysicalPages);
    if (sanitizedMaxPhysicalPages == 0u) {
        return 0.0f;
    }

    const float pressureRatio =
        static_cast<float>(CLodVirtualShadowDefaultPhysicalPageCount) /
        static_cast<float>(sanitizedMaxPhysicalPages);
    const float positiveScale = (std::max)(autoLodBiasScale, 0.0f);
    return pressureRatio > 1.0f ? (std::log2(pressureRatio) * positiveScale) : 0.0f;
}

namespace vsm {

// Indirect dispatch arguments the VSM builds for its own count-driven passes (VsmDispatchIndirectCommand in HLSL).
struct DispatchIndirectCommand {
    uint32_t dispatchX = 0u;
    uint32_t dispatchY = 1u;
    uint32_t dispatchZ = 1u;
};
static_assert(sizeof(DispatchIndirectCommand) == 12u, "vsm::DispatchIndirectCommand size must match HLSL");

// The settings the page table and atlas sizes and the sun's level-of-detail bias come from, as read (VsmSettingNames.h).
struct ResolutionSettings {
    uint32_t maxBackingResolution = CLodVirtualShadowDefaultBackingResolution;
    uint32_t maxPhysicalPages = CLodVirtualShadowDefaultPhysicalPageCount;
    float lodBias = CLodVirtualShadowDefaultDirectionalLodBias;
    bool autoLodBias = false;
    float autoLodBiasScale = 1.0f;
};

inline uint32_t ConfiguredBackingResolution(const ResolutionSettings& settings)
{
    return CLodVirtualShadowSanitizeBackingResolution(settings.maxBackingResolution);
}

inline uint32_t ConfiguredMaxPhysicalPageCapacity(const ResolutionSettings& settings)
{
    return CLodVirtualShadowSanitizePhysicalPageCount(
        settings.maxPhysicalPages,
        CLodVirtualShadowMaxPhysicalPageCountFromBackingResolution(ConfiguredBackingResolution(settings)));
}

// The resolution configuration the settings give: the fixed virtual resolution, the physical page budget within what the
// backing resolution holds, and the sun's bias (the manual one, plus the budget-driven one when automatic bias is on).
inline CLodVirtualShadowResolutionConfig ResolveResolutionConfig(const ResolutionSettings& settings)
{
    float directionalLodBias = settings.lodBias;
    if (settings.autoLodBias) {
        directionalLodBias += CLodVirtualShadowAutomaticDirectionalLodBiasFromBudget(settings.maxPhysicalPages, settings.autoLodBiasScale);
    }
    return CLodVirtualShadowBuildResolutionConfig(
        CLodVirtualShadowFixedVirtualResolution,
        settings.maxPhysicalPages,
        directionalLodBias,
        ConfiguredBackingResolution(settings));
}

} // namespace vsm

// The slices the page table uses with this many local light faces holding slices: the directional clipmaps' and the faces'.
// Slice passes dispatch over this rather than every slice the page table has room for.
inline constexpr uint32_t CLodVirtualShadowActiveSliceCount(uint32_t activeLocalFaceCount) noexcept {
    return CLodVirtualShadowFirstLocalSlice +
        (activeLocalFaceCount < CLodVirtualShadowMaxLocalFaceCount ? activeLocalFaceCount : CLodVirtualShadowMaxLocalFaceCount) *
            CLodVirtualShadowLocalSlicesPerFace;
}
