#pragma once

#include <memory>

#include <rhi.h>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/PassRevision.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>

namespace org { class Buffer; }

struct RasterBucketHistogramBindings {
    org::modules::ModulePipeline clearPipeline, histogramPipeline;
    org::modules::ModuleCommandSignature commandSignature;
    org::DeclaredViewToken visibleClusters, visibleCount;
    org::ResourceBindingToken indirectArguments;
    org::DeclaredViewToken histogram, reyesOwnership, telemetry, readBaseCounter, sideBand;
    uint32_t visibleCapacity = 0;
    bool readReverse = false;
    bool hasReyesOwnership = false;
    bool hasTelemetry = false;
    bool hasReadBaseCounter = false;
    bool hasSideBand = false;
};
struct RasterBucketHistogramFrame {
    uint32_t numBuckets = 0;
    bool enabled = false;
    bool telemetryEnabled = false;
    bool operator==(const RasterBucketHistogramFrame&) const = default;
};

class RasterBucketHistogramPass : public org::TypedRenderGraphPass<RasterBucketHistogramPass,
    RasterBucketHistogramFrame, RasterBucketHistogramBindings> {
public:
    RasterBucketHistogramPass(
        std::shared_ptr<org::Buffer> visibleClustersBuffer,
        std::shared_ptr<org::Buffer> visibleClustersCounterBuffer,
        std::shared_ptr<org::Buffer> histogramIndirectCommand,
        std::shared_ptr<org::Buffer> histogramBuffer,
        std::shared_ptr<org::Buffer> reyesOwnershipBitsetBuffer = nullptr,
        std::shared_ptr<org::Buffer> telemetryBuffer = nullptr,
        std::shared_ptr<org::Buffer> readBaseCounterBuffer = nullptr,
        bool readReverse = false,
        uint32_t visibleClustersCapacity = 0u,
        bool runWhenComputeSWRasterEnabledOnly = false);
    ~RasterBucketHistogramPass();

    RasterBucketHistogramBindings Declare(org::PassBuilder& builder);
    RasterBucketHistogramFrame Prepare(const RasterBucketHistogramBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const RasterBucketHistogramBindings&,
        const RasterBucketHistogramFrame&, org::PassRecordContext&);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    // Kept recordings (M6 step 8): the frame's bucket count and software raster mode, taken from the host data before
    // Update (RenderGraphPass::TakeFrameValues) and returned by Prepare; Revision names them and the pipelines.
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override;
    void Revision(std::vector<uint64_t>& out) const;
    // Per-visible-cluster (transform, palette index): roots bin clusters by their own material's raster bucket.
    void SetVisibleClusterSideBand(std::shared_ptr<org::Buffer> sideBand) { m_sideBandBuffer = std::move(sideBand); }

private:
    RasterBucketHistogramFrame m_taken{};
    org::modules::PipelineRevisionSet m_pipelines;
    std::shared_ptr<org::Buffer> m_sideBandBuffer;
    std::shared_ptr<org::Buffer> m_visibleClustersBuffer;
    std::shared_ptr<org::Buffer> m_visibleClustersCounterBuffer;
    std::shared_ptr<org::Buffer> m_histogramIndirectCommand;
    std::shared_ptr<org::Buffer> m_histogramBuffer;
    std::shared_ptr<org::Buffer> m_reyesOwnershipBitsetBuffer;
    std::shared_ptr<org::Buffer> m_telemetryBuffer;
    std::shared_ptr<org::Buffer> m_readBaseCounterBuffer;
    bool m_readReverse = false;
    uint32_t m_visibleClustersCapacity = 0u;
    bool m_runWhenComputeSWRasterEnabledOnly = false;
    bool m_enabled = false;
    void SizeBuffers(uint32_t numBuckets);
};
