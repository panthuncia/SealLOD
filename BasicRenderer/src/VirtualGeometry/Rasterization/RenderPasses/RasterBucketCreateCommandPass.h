#pragma once

#include <memory>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/PassRevision.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>

namespace org { class Buffer; }

struct RasterBucketCreateCommandBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken visibleCount, indirectCommand, replayState, nodeInputs;
    uint32_t visibleCapacity = 0;
    bool patchReplay = false;
};
struct RasterBucketCreateCommandFrame {
    uint32_t numBuckets = 0;
    uint32_t groups = 0;
    bool operator==(const RasterBucketCreateCommandFrame&) const = default;
};

class RasterBucketCreateCommandPass : public org::TypedRenderGraphPass<RasterBucketCreateCommandPass,
    RasterBucketCreateCommandFrame, RasterBucketCreateCommandBindings> {
public:
    RasterBucketCreateCommandPass(
        std::shared_ptr<org::Buffer> visibleClustersCounterBuffer,
        std::shared_ptr<org::Buffer> histogramIndirectCommand,
        std::shared_ptr<org::Buffer> occlusionReplayStateBuffer,
        std::shared_ptr<org::Buffer> occlusionNodeGpuInputsBuffer,
        uint32_t visibleClustersCapacity,
        bool runWhenComputeSWRasterEnabledOnly = false,
        bool patchReplayNodeInputs = false);

    RasterBucketCreateCommandBindings Declare(org::PassBuilder& builder);
    RasterBucketCreateCommandFrame Prepare(const RasterBucketCreateCommandBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const RasterBucketCreateCommandBindings& bindings, const RasterBucketCreateCommandFrame& frame,
        org::PassRecordContext& context);
    // Kept recordings (M6 step 8): the frame's bucket count and software raster mode, taken from the host data
    // (RenderGraphPass::TakeFrameValues) and returned by Prepare; Revision names them and the pipeline.
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override;
    void Revision(std::vector<uint64_t>& out) const {
        m_pipelines.Append(out);
        out.push_back(m_taken.numBuckets | (uint64_t{m_taken.groups} << 32));
    }

private:
    RasterBucketCreateCommandFrame m_taken{};
    org::modules::PipelineRevisionSet m_pipelines;
    std::shared_ptr<org::Buffer> m_visibleClustersCounterBuffer;
    std::shared_ptr<org::Buffer> m_histogramIndirectCommand;
    std::shared_ptr<org::Buffer> m_occlusionReplayStateBuffer;
    std::shared_ptr<org::Buffer> m_occlusionNodeGpuInputsBuffer;
    uint32_t m_visibleClustersCapacity = 0;
    bool m_runWhenComputeSWRasterEnabledOnly = false;
    bool m_patchReplayNodeInputs = false;
};
