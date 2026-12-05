#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Interfaces/IResourceProvider.h"
#include "Render/RenderGraph/RenderGraphExtension.h"
#include "VirtualGeometry/GraphIntegration/CLodExtensionComponents.h"
#include <BasicRenderer/Extensions/ProducerPersistentState.h>
#include "VirtualGeometry/Streaming/CLodStreamingGraphBinding.h"

namespace org { class Buffer; }
namespace org { class PixelBuffer; }
namespace org { class RenderGraph; }
namespace org { class ResourceGroup; }
namespace br::render { class CLodRayTracingSystem; }
namespace clod { class CLodBuildContext; }
class CLodStreamingSystem;
class VirtualShadowCasterRegistry;
struct ProducerPersistentState;
struct CLodVariantTraits;
struct RenderPhase;

struct CLodExtensionOptions {
    bool enableReyes = true;
    bool enableVoxelRasterization = false;
    uint32_t voxelRasterWorkCapacity = 0u;
    std::shared_ptr<CLodStreamingSystem> streamingSystem;
    // On the variant that owns streaming: the CLOD_BRANCH_* its graph's views take, applied when the graph is attached.
    uint32_t streamingActiveBranches = 0u;
    // The build's caster set (FrameBuildOutputs::virtualShadowCasters): the shadow variant gathers their passes.
    std::shared_ptr<VirtualShadowCasterRegistry> virtualShadowCasters;
    std::shared_ptr<ProducerPersistentState> persistentState;
    // The shadow variant's persistent atlas, as the renderer made it for this build (CLodShadowVariant::EnsureDirectionalVsmAtlas).
    std::shared_ptr<const ProducerPersistentState::DirectionalVsmResources> directionalVsm;
    std::shared_ptr<org::ResourceGroup> slabResourceGroup;
    std::shared_ptr<br::render::CLodRayTracingSystem> rayTracingSystem;
    // Raster leaves the draws the BVH represents to RayTracedVisibilityPass.
    bool rayTracedPrimaryVisibility = false;
    // Path tracing replaces raster: the primary variant schedules streaming only, and the RT view drives it instead.
    bool pathTraced = false;
    // On the RT view, the mode RayTracedVisibilityPass runs in, or none.
    bool scheduleRayTracedVisibility = false;
    uint32_t rayTracedVisibilityMode = 0u;
    // On the primary raster variant, with rayTracingSystem: its culling is also the ray tracing view's (CLOD_UNIFIED_RT).
    // Phase 1 writes the ray tracing view's cluster list, and the scene build follows it. No RT view variant is registered.
    bool unifiedRayTracingCulling = false;
    // The build's CLod context (CLodBuildContext.h), shared by every CLod extension of the build: the streaming binding, the core's
    // exports, the primary buffers the host reads and the diagnostics records. Null: no build (nothing is recorded, publications
    // are made at once and there is no streaming binding).
    std::shared_ptr<clod::CLodBuildContext> buildContext;
};

// The buffers and sizes one CLod culling and raster pipeline makes. The variant extensions that run the pipeline read them
// through CLodRasterPipeline::Resources(). The member names are the ones the extension used before the split.
struct CLodPipelineResources {
    uint32_t m_visibleClusterCapacity = 0u;
    uint32_t m_reyesFullClusterOutputCapacity = 0u;
    uint32_t m_reyesOwnedClusterCapacity = 0u;
    uint32_t m_reyesSplitQueueCapacity = 0u;
    uint32_t m_reyesDiceQueueCapacity = 0u;
    uint32_t m_reyesDiceQueuePhysicalCapacity = 0u;
    uint32_t m_reyesRasterWorkCapacity = 0u;
    uint32_t m_reyesOwnershipBitsetWordCount = 0u;
    uint64_t m_reyesRequestedBudgetBytes = 0u;
    uint64_t m_reyesAllocatedBudgetBytes = 0u;
    bool m_reyesBudgetLimited = false;

    std::shared_ptr<org::Buffer> m_visibleClustersBuffer;
    std::shared_ptr<org::Buffer> m_visibleClusterTransformIndicesBuffer;
    std::shared_ptr<org::Buffer> m_visibleClustersCounterBuffer;
    // Unified culling: the ray tracing view's cluster list, side band and counter, which phase 1 writes.
    std::shared_ptr<org::Buffer> m_rtVisibleClustersBuffer, m_rtVisibleClusterTransformIndicesBuffer, m_rtVisibleClustersCounterBuffer;
    uint32_t m_rtVisibleClusterCapacity = 0u;
    std::shared_ptr<org::Buffer> m_workGraphTelemetryBuffer;
    std::shared_ptr<org::Buffer> m_occlusionReplayBuffer;
    std::shared_ptr<org::Buffer> m_occlusionReplayStateBuffer;
    std::shared_ptr<org::Buffer> m_occlusionNodeGpuInputsBuffer;

    std::shared_ptr<org::Buffer> m_histogramIndirectCommand;
    std::shared_ptr<org::Buffer> m_histogramIndirectCommandPhase2;
    std::shared_ptr<org::Buffer> m_histogramIndirectCommandSw;
    std::shared_ptr<org::Buffer> m_histogramIndirectCommandPhase2Sw;
    std::shared_ptr<org::Buffer> m_rasterBucketsHistogramBuffer;

    std::shared_ptr<org::Buffer> m_rasterBucketsOffsetsBuffer;
    std::shared_ptr<org::Buffer> m_rasterBucketsBlockSumsBuffer;
    std::shared_ptr<org::Buffer> m_rasterBucketsScannedBlockSumsBuffer;
    std::shared_ptr<org::Buffer> m_rasterBucketsTotalCountBuffer;
    std::shared_ptr<org::Buffer> m_rasterBucketsTotalCountBufferPhase1;
    std::shared_ptr<org::Buffer> m_rasterBucketsTotalCountBufferPhase1Sw;

    std::shared_ptr<org::Buffer> m_visibleClustersCounterBufferPhase2;
    std::shared_ptr<org::Buffer> m_rasterBucketsHistogramBufferPhase2;
    std::shared_ptr<org::Buffer> m_rasterBucketsWriteCursorBufferPhase2;
    std::shared_ptr<org::Buffer> m_rasterBucketsHistogramBufferSw;
    std::shared_ptr<org::Buffer> m_rasterBucketsHistogramBufferPhase2Sw;
    std::shared_ptr<org::Buffer> m_rasterBucketsWriteCursorBufferSw;
    std::shared_ptr<org::Buffer> m_rasterBucketsWriteCursorBufferPhase2Sw;

    std::shared_ptr<org::Buffer> m_compactedVisibleClustersBuffer;
    std::shared_ptr<org::Buffer> m_compactedVisibleClustersBufferSw;
    std::shared_ptr<org::Buffer> m_compactedVisibleClusterTransformIndicesBuffer;
    std::shared_ptr<org::Buffer> m_compactedVisibleClusterTransformIndicesBufferSw;
    // Phase 2 compacts into its own buffers: no pass reads phase 1's compacted entries after phase 1 rasterizes them,
    // so the two phases' copies alias with each other and with what lives between them. Null for one-phase variants.
    std::shared_ptr<org::Buffer> m_compactedVisibleClustersBufferPhase2;
    std::shared_ptr<org::Buffer> m_compactedVisibleClustersBufferPhase2Sw;
    std::shared_ptr<org::Buffer> m_compactedVisibleClusterTransformIndicesBufferPhase2;
    std::shared_ptr<org::Buffer> m_compactedVisibleClusterTransformIndicesBufferPhase2Sw;
    std::shared_ptr<org::Buffer> m_rasterBucketsWriteCursorBuffer;
    // TODO: Raster-bucket indirect args have exhibited invalid data when reused across otherwise separate
    // CLod rasterization paths. Until the root cause is understood, keep HW, compute SW, and SW page-job
    // indirect command streams on dedicated resources for each phase.
    std::shared_ptr<org::Buffer> m_rasterBucketsIndirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_rasterBucketsIndirectArgsBufferPhase2;
    std::shared_ptr<org::Buffer> m_rasterBucketsIndirectArgsBufferSw;
    std::shared_ptr<org::Buffer> m_rasterBucketsIndirectArgsBufferPhase2Sw;

    std::shared_ptr<org::Buffer> m_reyesFullClusterOutputsBuffer;
    std::shared_ptr<org::Buffer> m_reyesFullClusterOutputsCounterBuffer;
    std::shared_ptr<org::Buffer> m_reyesOwnedClustersBuffer;
    std::shared_ptr<org::Buffer> m_reyesOwnedClustersCounterBuffer;
    std::shared_ptr<org::Buffer> m_reyesOwnershipBitsetBuffer;
    std::shared_ptr<org::Buffer> m_reyesOwnershipBitsetBufferPhase2;
    std::shared_ptr<org::Buffer> m_reyesClassifyIndirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_reyesClassifyIndirectArgsBufferPhase2;
    std::shared_ptr<org::Buffer> m_reyesSplitIndirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_reyesSplitIndirectArgsBufferPhase2;
    std::shared_ptr<org::Buffer> m_reyesSplitQueueBufferA;
    std::shared_ptr<org::Buffer> m_reyesSplitQueueCounterBufferA;
    std::shared_ptr<org::Buffer> m_reyesSplitQueueOverflowBufferA;
    std::shared_ptr<org::Buffer> m_reyesSplitQueueBufferB;
    // Phase 2's seed starts the split queues over (ReyesQueueResetPass), so it splits in its own pair.
    std::shared_ptr<org::Buffer> m_reyesSplitQueueBufferAPhase2;
    std::shared_ptr<org::Buffer> m_reyesSplitQueueBufferBPhase2;
    std::shared_ptr<org::Buffer> m_reyesSplitQueueCounterBufferB;
    std::shared_ptr<org::Buffer> m_reyesSplitQueueOverflowBufferB;
    std::shared_ptr<org::Buffer> m_reyesReplaySplitQueueBuffer;
    std::shared_ptr<org::Buffer> m_reyesReplaySplitQueueCounterBuffer;
    std::shared_ptr<org::Buffer> m_reyesReplaySplitQueueOverflowBuffer;
    std::shared_ptr<org::Buffer> m_reyesDiceQueueBuffer;
    std::shared_ptr<org::Buffer> m_reyesDiceQueueCounterBuffer;
    std::shared_ptr<org::Buffer> m_reyesDiceQueuePhase1CountBuffer;
    std::shared_ptr<org::Buffer> m_reyesDiceQueueOverflowBuffer;
    std::shared_ptr<org::Buffer> m_reyesReplayDiceQueueBuffer;
    std::shared_ptr<org::Buffer> m_reyesReplayDiceQueueCounterBuffer;
    std::shared_ptr<org::Buffer> m_reyesReplayDiceQueueOverflowBuffer;
    std::shared_ptr<org::Buffer> m_reyesRasterWorkBuffer;
    std::shared_ptr<org::Buffer> m_reyesRasterWorkCounterBuffer;
    std::shared_ptr<org::Buffer> m_reyesRasterWorkIndirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_reyesTessTableConfigsBuffer;
    std::shared_ptr<org::Buffer> m_reyesTessTableVerticesBuffer;
    std::shared_ptr<org::Buffer> m_reyesTessTableTrianglesBuffer;
    std::shared_ptr<org::Buffer> m_reyesDiceIndirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_reyesDiceIndirectArgsBufferPhase2;
    std::shared_ptr<org::Buffer> m_reyesRasterWorkBufferPhase2;
    std::shared_ptr<org::Buffer> m_reyesRasterWorkCounterBufferPhase2;
    std::shared_ptr<org::Buffer> m_reyesRasterWorkIndirectArgsBufferPhase2;
    std::shared_ptr<org::Buffer> m_reyesTelemetryBufferPhase1;
    std::shared_ptr<org::Buffer> m_reyesTelemetryBufferPhase2;
    // Whether the Reyes buffers are in the CLod resource directory (SyncReyesResourceEntities).
    bool m_reyesResourcesPublished = false;

    std::shared_ptr<org::Buffer> m_swVisibleClustersCounterBuffer;
    std::shared_ptr<org::Buffer> m_swVisibleClustersCounterBufferPhase2;
    std::shared_ptr<org::Buffer> m_voxelRasterWorkBuffer;
    std::shared_ptr<org::Buffer> m_voxelRasterWorkCounterBuffer;
    std::shared_ptr<org::Buffer> m_skinnedVoxelRasterWorkBuffer;
    std::shared_ptr<org::Buffer> m_skinnedVoxelRasterWorkCounterBuffer;
    std::shared_ptr<org::Buffer> m_voxelRasterIndirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_skinnedVoxelRasterIndirectArgsBuffer;
    uint32_t m_voxelRasterWorkCapacity = 0u;
    std::shared_ptr<org::Buffer> m_sortedToUnsortedMappingBuffer;
    std::shared_ptr<org::Buffer> m_sortedToUnsortedMappingBufferSw;
    std::shared_ptr<org::Buffer> m_sortedToUnsortedMappingBufferPhase2;
    std::shared_ptr<org::Buffer> m_sortedToUnsortedMappingBufferPhase2Sw;
    // Each culling pass clears the voxel queue counters, so phase 2 queues into its own buffers too.
    std::shared_ptr<org::Buffer> m_voxelRasterWorkBufferPhase2;
    std::shared_ptr<org::Buffer> m_skinnedVoxelRasterWorkBufferPhase2;
};

// The virtual shadow map that a shadow pipeline's culling and raster passes read and write. The clod-vsm extension owns these
// resources and hands them to its pipeline (CLodRasterPipeline::SetVirtualShadowTargets). Every other pipeline leaves them null.
struct CLodVirtualShadowTargets {
    std::shared_ptr<org::PixelBuffer> pageTable;
    std::shared_ptr<org::PixelBuffer> physicalPages;
    std::shared_ptr<org::PixelBuffer> staticPhysicalPages;
    std::shared_ptr<org::PixelBuffer> dirtyPageHierarchy;
    std::shared_ptr<org::Buffer> clipmapInfo;
    std::shared_ptr<org::Buffer> stats;
    std::shared_ptr<org::Buffer> activeBlockMetadata;
    std::shared_ptr<org::Buffer> dynamicActiveBlockMetadata;
    std::shared_ptr<org::Buffer> blockClusterCoverage;
    std::shared_ptr<org::Buffer> receiverSubpageMask;
    std::shared_ptr<org::Buffer> predictiveInvalidationCandidates;
    std::shared_ptr<org::Buffer> predictiveInvalidationCandidateCount;
    std::shared_ptr<org::Buffer> invalidationCount;
    std::shared_ptr<org::Buffer> invalidatedInstancesBitset;
    std::shared_ptr<org::Buffer> expandedVisibleClustersSw;
    std::shared_ptr<org::Buffer> expandedVisibleClusterTransformIndicesSw;
    uint32_t expandedRecordCapacity = 0u;
};

// What a variant extension adds to the shared culling and raster schedule of its pipeline. The pipeline calls these at fixed
// points of its pass list, so the variant's passes land in the same extension-local order they always had. The defaults add
// nothing.
class ICLodPipelineVariant {
public:
    virtual ~ICLodPipelineVariant() = default;

    // Passes ahead of phase-1 culling (the shadow variant's page management). Returns the pass phase-1 culling follows.
    // An empty name keeps the schedule's default anchor.
    virtual std::string AppendPrelude(const CLodVariantTraits&, std::vector<org::ExternalPassDesc>&) { return {}; }
    // The raster passes that consume one phase's diced Reyes patches. Returns the pass the shadow tail follows, or an empty
    // name to leave it as it is.
    virtual std::string AppendReyesRasterPasses(
        const CLodVariantTraits&, const std::shared_ptr<org::ResourceGroup>&, uint32_t, std::vector<org::ExternalPassDesc>&) {
        return {};
    }
    // Passes right after phase-1 raster bucket compaction, when phase 1 also writes the ray tracing view's cluster list.
    virtual void AppendAfterPhase1Compaction(const CLodVariantTraits&, std::vector<org::ExternalPassDesc>&) {}
    // Passes after the culling of a cull-only schedule (the ray tracing view's scene build).
    virtual void AppendCullOnlyTail(const CLodVariantTraits&, std::vector<org::ExternalPassDesc>&) {}
    // The single-pass deep visibility schedule's raster and resolve passes (the alpha variant).
    virtual void AppendSinglePassPasses(
        const CLodVariantTraits&,
        const std::shared_ptr<org::ResourceGroup>&,
        const RenderPhase&,
        bool /*useAVBOIT*/,
        bool /*useReyesForThisVariant*/,
        bool /*disableReyesTessellation*/,
        std::vector<org::ExternalPassDesc>&) {}
    // Passes after the last raster phase (the shadow casters). Returns the pass the structural tail follows.
    virtual std::string AppendCasterRasterPasses(
        const CLodVariantTraits&, std::vector<org::ExternalPassDesc>&, const std::string& afterPassName) {
        return afterPassName;
    }
    // The last passes of the schedule (the shadow variant's page finalization).
    virtual void AppendStructuralTail(
        const CLodVariantTraits&, std::vector<org::ExternalPassDesc>&, const std::string& /*afterPassName*/, bool /*reyesQueuesResetEachFrame*/) {}
};

// One CLod culling and raster pipeline: the buffers of one view kind (visibility buffer, deep visibility, virtual shadow,
// ray tracing view) and the passes that cull clusters, classify and dice Reyes patches, sort clusters into raster buckets
// and rasterize them. The CLod extensions each own one (the core extension, clod-vsm, clod-transparency and the ray tracing
// view of clod-rt) and add their own passes through ICLodPipelineVariant. It makes all its resources when it is
// constructed, sized from the build's settings.
class CLodRasterPipeline : private CLodPipelineResources {
public:
    CLodRasterPipeline(CLodExtensionType type, uint32_t maxVisibleClusters, CLodExtensionOptions options);
    ~CLodRasterPipeline();

    CLodRasterPipeline(const CLodRasterPipeline&) = delete;
    CLodRasterPipeline& operator=(const CLodRasterPipeline&) = delete;

    const CLodPipelineResources& Resources() const { return *this; }
    const CLodExtensionOptions& Options() const { return m_options; }
    CLodExtensionType Type() const { return m_type; }
    uint32_t MaxVisibleClusters() const { return m_maxVisibleClusters; }
    // The renderer's streaming service. It outlives the pipeline.
    const std::shared_ptr<CLodStreamingSystem>& StreamingSystem() const { return m_streamingSystem; }

    // The shadow variant's virtual shadow map, read by this pipeline's culling and raster passes. Set before the first gather.
    void SetVirtualShadowTargets(CLodVirtualShadowTargets targets) { m_vsm = std::move(targets); }
    // Usage hints for the memory introspection of the pipeline's buffers. The owning extension calls it after it made its own
    // resources, so the hints are set in the same order as before the split.
    void TagResourceUsages();

    // The schedule of one frame graph: streaming's frame head (on the variant that owns streaming), culling, Reyes, raster
    // bucket compaction and raster, with the variant's passes at their points.
    void GatherStructuralPasses(org::RenderGraph& rg, ICLodPipelineVariant& variant, std::vector<org::ExternalPassDesc>& outPasses);

private:
    bool IsReyesTessellationDisabled() const;
    uint32_t GetVisibleClusterCapacity() const;
    void InitializeCoreResources();
    void InitializeReyesResources();
    void SyncReyesResourceEntities(bool enabled);
    void AppendPhaseReyesStructuralPasses(
        ICLodPipelineVariant& variant,
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        const std::shared_ptr<org::Buffer>& reyesOwnershipBitsetBuffer,
        uint32_t reyesSplitQueueCapacity,
        uint32_t reyesDiceQueueCapacity,
        uint32_t reyesRasterWorkCapacity,
        uint32_t phaseIndex,
        bool uploadTessellationTable,
        bool preserveDiceCountForPhase2Replay,
        bool workGraphReyesVisibility,
        std::vector<org::ExternalPassDesc>& outPasses,
        std::string& shadowClearDirtyBitsAfterPassName);

    CLodExtensionType m_type;
    CLodExtensionOptions m_options;
    uint32_t m_maxVisibleClusters = 0u;
    std::shared_ptr<CLodStreamingSystem> m_streamingSystem;
    CLodVirtualShadowTargets m_vsm;
};

// The streaming binding of the build `context` belongs to, made by the first CLod extension that asks
// (CLodBuildContext::StreamingBinding). Null without a context or outside its build.
CLodStreamingGraphBinding* BuildCLodStreamingBinding(clod::CLodBuildContext* context);
