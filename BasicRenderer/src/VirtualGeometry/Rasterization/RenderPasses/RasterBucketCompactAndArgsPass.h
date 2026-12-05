#pragma once

#include <memory>

#include <rhi.h>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/PassRevision.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>

namespace org { class Buffer; }

struct RasterBucketCompactAndArgsBindings {
    org::modules::ModulePipeline clearPipeline, compactPipeline;
    org::modules::ModuleCommandSignature commandSignature;
    org::DeclaredViewToken visibleClusters, visibleTransforms, visibleCount, compactedBaseCount, readBaseCount;
    org::ResourceBindingToken indirectCommand;
    org::DeclaredViewToken histogram, offsets, writeCursor, compactedClusters;
    org::DeclaredViewToken compactedTransforms, indirectArgs, sortedMapping, reyesOwnership, telemetry;
    uint32_t maxVisibleClusters = 0;
    bool appendToExisting = false;
    bool readReverse = false;
    bool buildSoftwareRasterDispatch = false;
    uint32_t softwareRasterClustersPerGroup = 0;
    bool hasReadBaseCount = false;
    bool hasReyesOwnership = false;
    bool hasTelemetry = false;
};
struct RasterBucketCompactAndArgsFrame {
    uint32_t numBuckets = 0;
    bool enabled = false;
    bool telemetryEnabled = false;
    bool operator==(const RasterBucketCompactAndArgsFrame&) const = default;
};

class RasterBucketCompactAndArgsPass : public org::TypedRenderGraphPass<RasterBucketCompactAndArgsPass,
    RasterBucketCompactAndArgsFrame, RasterBucketCompactAndArgsBindings> {
public:
    RasterBucketCompactAndArgsPass(
        std::shared_ptr<org::Buffer> visibleClustersBuffer,
        std::shared_ptr<org::Buffer> visibleClusterTransformIndicesBuffer,
        std::shared_ptr<org::Buffer> visibleClustersCounterBuffer,
        std::shared_ptr<org::Buffer> compactedBaseCounterBuffer,
        std::shared_ptr<org::Buffer> readBaseCounterBuffer,
        std::shared_ptr<org::Buffer> indirectCommand,
        std::shared_ptr<org::Buffer> histogramBuffer,
        std::shared_ptr<org::Buffer> offsetsBuffer,
        std::shared_ptr<org::Buffer> writeCursorBuffer,
        std::shared_ptr<org::Buffer> compactedClustersBuffer,
        std::shared_ptr<org::Buffer> compactedClusterTransformIndicesBuffer,
        std::shared_ptr<org::Buffer> indirectArgsBuffer,
        std::shared_ptr<org::Buffer> sortedToUnsortedMappingBuffer,
        std::shared_ptr<org::Buffer> reyesOwnershipBitsetBuffer,
        std::shared_ptr<org::Buffer> telemetryBuffer,
        uint64_t maxVisibleClusters,
        bool appendToExisting,
        bool readReverse = false,
        bool buildSoftwareRasterDispatch = false,
        bool runWhenComputeSWRasterEnabledOnly = false,
        uint32_t softwareRasterClustersPerGroup = 0); // CLodSoftwareRasterClustersPerGroup, with buildSoftwareRasterDispatch

    RasterBucketCompactAndArgsBindings Declare(org::PassBuilder& builder);
    RasterBucketCompactAndArgsFrame Prepare(const RasterBucketCompactAndArgsBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const RasterBucketCompactAndArgsBindings&,
        const RasterBucketCompactAndArgsFrame&, org::PassRecordContext&);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    // Kept recordings (M6 step 8): the frame's bucket count and software raster mode, taken from the host data before
    // Update (RenderGraphPass::TakeFrameValues) and returned by Prepare; Revision names them and the pipelines.
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override;
    void Revision(std::vector<uint64_t>& out) const;

private:
    RasterBucketCompactAndArgsFrame m_taken{};
    org::modules::PipelineRevisionSet m_pipelines;
    std::shared_ptr<org::Buffer> m_visibleClustersBuffer;
    std::shared_ptr<org::Buffer> m_visibleClusterTransformIndicesBuffer;
    std::shared_ptr<org::Buffer> m_visibleClustersCounterBuffer;
    std::shared_ptr<org::Buffer> m_compactedBaseCounterBuffer;
    std::shared_ptr<org::Buffer> m_readBaseCounterBuffer;
    std::shared_ptr<org::Buffer> m_indirectCommand;
    std::shared_ptr<org::Buffer> m_histogramBuffer;
    std::shared_ptr<org::Buffer> m_offsetsBuffer;
    std::shared_ptr<org::Buffer> m_writeCursorBuffer;
    std::shared_ptr<org::Buffer> m_compactedClustersBuffer;
    std::shared_ptr<org::Buffer> m_compactedClusterTransformIndicesBuffer;
    std::shared_ptr<org::Buffer> m_indirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_sortedToUnsortedMappingBuffer;
    std::shared_ptr<org::Buffer> m_reyesOwnershipBitsetBuffer;
    std::shared_ptr<org::Buffer> m_telemetryBuffer;

    uint64_t m_maxVisibleClusters = 0;
    bool m_appendToExisting = false;
    bool m_readReverse = false;
    bool m_buildSoftwareRasterDispatch = false;
    uint32_t m_softwareRasterClustersPerGroup = 0;
    bool m_runWhenComputeSWRasterEnabledOnly = false;
    void SizeBuffers(uint32_t numBuckets);
    uint32_t m_numBuckets = 0;
    bool m_enabled = false;
};
