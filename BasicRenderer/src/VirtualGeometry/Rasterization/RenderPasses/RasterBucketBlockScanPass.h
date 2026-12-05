#pragma once

#include <memory>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/PassRevision.h>
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>

namespace org { class Buffer; }

struct RasterBucketBlockScanBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken histogram, offsets, blockSums;
};
struct RasterBucketBlockScanFrame {
    uint32_t numBuckets = 0;
    uint32_t groups = 0;
    bool operator==(const RasterBucketBlockScanFrame&) const = default;
};

class RasterBucketBlockScanPass : public org::TypedRenderGraphPass<RasterBucketBlockScanPass,
    RasterBucketBlockScanFrame, RasterBucketBlockScanBindings> {
public:
    RasterBucketBlockScanPass(
        std::shared_ptr<org::Buffer> histogramBuffer,
        std::shared_ptr<org::Buffer> offsetsBuffer,
        std::shared_ptr<org::Buffer> blockSumsBuffer,
        bool runWhenComputeSWRasterEnabledOnly = false);

    RasterBucketBlockScanBindings Declare(org::PassBuilder& builder);
    RasterBucketBlockScanFrame Prepare(const RasterBucketBlockScanBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const RasterBucketBlockScanBindings& bindings, const RasterBucketBlockScanFrame& frame,
        org::PassRecordContext& context);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    // Kept recordings (M6 step 8): the frame's bucket count and software raster mode, taken from the host data before
    // Update (RenderGraphPass::TakeFrameValues) and returned by Prepare; Revision names them and the pipelines.
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override;
    void Revision(std::vector<uint64_t>& out) const;

private:
    RasterBucketBlockScanFrame m_taken{};
    org::modules::PipelineRevisionSet m_pipelines;
    uint32_t m_blockSize = 1024;
    std::shared_ptr<org::Buffer> m_histogramBuffer;
    std::shared_ptr<org::Buffer> m_offsetsBuffer;
    std::shared_ptr<org::Buffer> m_blockSumsBuffer;
    bool m_runWhenComputeSWRasterEnabledOnly = false;
    bool m_enabled = false;
    void SizeBuffers(uint32_t numBuckets);
};
