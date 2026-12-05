#ifndef CLOD_CLUSTER_TYPES_HLSLI
#define CLOD_CLUSTER_TYPES_HLSLI

// CLod visible-cluster and REYES GPU types. structs.hlsli includes this at its original position, so declaration
// order is unchanged.

// TODO: packing?
/*
struct ClusterCandidateNode
{
    uint viewIndex;

    uint perMeshBufferIndex;
    uint perMeshInstanceBufferIndex;
    uint perObjectBufferIndex;

    uint rootGroupGlobal; // absolute group index in global groups buffer
    uint flags; // bits: fullyInside, skipFrustum, wasVisibleLastFrame, etc.
};*/

struct VisibleCluster
{
    unsigned int viewID;
    unsigned int instanceID;
    unsigned int localMeshletIndex;       // page-local meshlet index
    unsigned int groupID;
    unsigned int pageSlabDescriptorIndex; // pre-resolved page slab descriptor
    unsigned int pageSlabByteOffset;      // pre-resolved page slab byte offset
    unsigned int shadowClipmapIndex;
};

struct CLodReyesFullClusterOutput
{
    uint visibleClusterIndex;
    uint instanceID;
    uint materialIndex;
    uint flags;
};

struct CLodReyesOwnedClusterEntry
{
    uint visibleClusterIndex;
    uint instanceID;
    uint materialIndex;
    uint flags;
};

struct CLodReyesTessTableConfigEntry
{
    uint firstTriangle;
    uint firstVertex;
    uint numTriangles;
    uint numVertices;
};

struct CLodReyesSplitQueueEntry
{
    uint visibleClusterIndex;
    uint instanceID;
    uint localMeshletIndex;
    uint materialIndex;
    uint viewID;
    uint splitLevel;
    uint quantizedTessFactor;
    uint flags;
    uint sourcePrimitiveAndSplitConfig;
    float2 domainVertex0UV;
    float2 domainVertex1UV;
    float2 domainVertex2UV;
};

struct CLodReyesDiceQueueEntry
{
    uint visibleClusterIndex;
    uint instanceID;
    uint localMeshletIndex;
    uint materialIndex;
    uint viewID;
    uint splitLevel;
    uint quantizedTessFactor;
    uint flags;
    uint sourcePrimitiveAndSplitConfig;
    float2 domainVertex0UV;
    float2 domainVertex1UV;
    float2 domainVertex2UV;
    uint tessTableConfigIndex;
    uint reserved;
};

static const uint CLOD_REYES_FLAG_SKINNED = 1u << 0;
static const uint CLOD_REYES_FLAG_DISPLACEMENT_ENABLED = 1u << 1;
static const uint CLOD_REYES_FLAG_ROUTE_SHIFT = 8u;
static const uint CLOD_REYES_FLAG_ROUTE_MASK = 0x3u << CLOD_REYES_FLAG_ROUTE_SHIFT;
static const uint CLOD_REYES_ROUTE_VISIBILITY = 0u;
static const uint CLOD_REYES_ROUTE_FINE_MICROPOLY_VSM = 1u;

uint CLodReyesDecodeRouteKind(uint flags)
{
    return (flags & CLOD_REYES_FLAG_ROUTE_MASK) >> CLOD_REYES_FLAG_ROUTE_SHIFT;
}

struct CLodReyesDispatchIndirectCommand
{
    uint dispatchX;
    uint dispatchY;
    uint dispatchZ;
};

struct CLodReyesRasterWorkEntry
{
    uint diceQueueIndex;
    uint microTriangleOffset;
    uint microTriangleCount;
    uint rasterBucketIndex;
};

struct CLodReyesTelemetry
{
    uint visibleClusterInputCount;
    uint fullClusterOutputCount;
    uint ownedClusterOutputCount;
    uint immediateDiceQueueEntryCount;
    uint finalDiceQueueEntryCount;
    uint phaseIndex;
    uint deepestSplitLevelReached;
    uint configuredMaxSplitPassCount;
    uint patchRasterizedPatchCount;
    uint dicedPatchCount;
    uint dicedTriangleEstimateCount;
    uint dicedVertexEstimateCount;
    uint patchRasterizedMicroTriangleCount;
    uint rasterWorkEntryCount;
    uint splitInputCounts[4];
    uint splitChildOutputCounts[4];
    uint splitDiceOutputCounts[4];
    uint splitQueueOverflowCounts[4];
    uint diceQueueOverflowCounts[4];
    uint invalidSplitPatchDomainCount;
    uint invalidDicePatchDomainCount;
    uint splitCollapseFallbackDiceCount;
    uint rasterWorkOverflowPatchCount;
    uint rasterWorkOverflowBatchCount;
    uint canonicalFactorTieCount;
    uint flippedTessTableConfigCount;
    uint splitConfigTieCount;
    uint splitFrustumCullCount;
    uint splitShadowDirtyCullCount;
    uint splitChildCullCount;
    uint splitConfigSelectionCounts[4];
    uint canonicalRotationCounts[3];
    uint siblingSharedEdgeCheckCount;
    uint siblingSharedEdgeMismatchCount;
    uint rasterClipCullCount;
    uint rasterPreAreaCullCount;
    uint rasterWindingSwapCount;
    uint rasterPostSwapNonNegativeAreaCount;
    uint rasterEmptyBoundsCullCount;
    uint rasterZeroMicroTriangleCount;
    uint rasterMicroTriangleOverflowCount;
    uint rasterNearPlaneClippedQuadCount;
    uint rasterTinyTriangleFallbackCount;
    uint splitOcclusionTestCount;
    uint splitOcclusionDeferCount;
    uint splitOcclusionDropCount;
    uint diceOcclusionTestCount;
    uint diceOcclusionDeferCount;
    uint diceOcclusionDropCount;
    uint replaySplitQueueOverflowCount;
    uint replayDiceQueueOverflowCount;
    uint replaySplitMergeCount;
    uint replayDiceMergeCount;
    uint objectReyesAtlasDebugMaterialCount;
    uint objectReyesAtlasDebugDisplacementEnabledCount;
    uint objectReyesAtlasDebugZeroHeightDescriptorCount;
    uint objectReyesAtlasDebugSampleCount;
    uint objectReyesAtlasDebugMinMaterialSlot;
    uint objectReyesAtlasDebugMaxMaterialSlot;
    uint objectReyesAtlasDebugMinHeightDescriptor;
    uint objectReyesAtlasDebugMaxHeightDescriptor;
    uint objectReyesAtlasDebugMinSamplerDescriptor;
    uint objectReyesAtlasDebugMaxSamplerDescriptor;
    uint objectReyesAtlasDebugMinHeightValueU16;
    uint objectReyesAtlasDebugMaxHeightValueU16;
    uint objectReyesAtlasDebugPatchSampleCount;
    uint objectReyesAtlasDebugMinPatchHeightValueU16;
    uint objectReyesAtlasDebugMaxPatchHeightValueU16;
    uint objectReyesAtlasDebugMinPatchUvXU16;
    uint objectReyesAtlasDebugMaxPatchUvXU16;
    uint objectReyesAtlasDebugMinPatchUvYU16;
    uint objectReyesAtlasDebugMaxPatchUvYU16;
    uint objectReyesAtlasDebugInvalidHeightUvSetCount;
    uint objectReyesAtlasDebugMinPageUvSetCount;
    uint objectReyesAtlasDebugMaxPageUvSetCount;
    uint objectReyesAtlasDebugMinHeightUvSetIndex;
    uint objectReyesAtlasDebugMaxHeightUvSetIndex;
};

#endif // CLOD_CLUSTER_TYPES_HLSLI
