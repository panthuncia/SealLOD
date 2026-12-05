#pragma once

#include <memory>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/PassRevision.h>

namespace org { class Buffer; }

struct RasterBucketBlockOffsetsBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken offsets, blockSums, scannedBlockSums, totalCount;
};
struct RasterBucketBlockOffsetsFrame {
    uint32_t numBuckets = 0;
    uint32_t numBlocks = 0;
    uint32_t groups = 0;
    bool operator==(const RasterBucketBlockOffsetsFrame&) const = default;
};

class RasterBucketBlockOffsetsPass : public org::TypedRenderGraphPass<RasterBucketBlockOffsetsPass,
    RasterBucketBlockOffsetsFrame, RasterBucketBlockOffsetsBindings> {
public:
    RasterBucketBlockOffsetsPass(
        std::shared_ptr<org::Buffer> offsetsBuffer,
        std::shared_ptr<org::Buffer> blockSumsBuffer,
        std::shared_ptr<org::Buffer> scannedBlockSumsBuffer,
        std::shared_ptr<org::Buffer> totalCountBuffer,
        bool runWhenComputeSWRasterEnabledOnly = false);

    RasterBucketBlockOffsetsBindings Declare(org::PassBuilder& builder);
    RasterBucketBlockOffsetsFrame Prepare(const RasterBucketBlockOffsetsBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const RasterBucketBlockOffsetsBindings& bindings, const RasterBucketBlockOffsetsFrame& frame,
        org::PassRecordContext& context);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    // Kept recordings (M6 step 8): the frame's bucket count and software raster mode, taken from the host data before
    // Update (RenderGraphPass::TakeFrameValues) and returned by Prepare; Revision names them and the pipelines.
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override;
    void Revision(std::vector<uint64_t>& out) const;

private:
    RasterBucketBlockOffsetsFrame m_taken{};
    org::modules::PipelineRevisionSet m_pipelines;
    uint32_t m_blockSize = 1024;
    std::shared_ptr<org::Buffer> m_offsetsBuffer;
    std::shared_ptr<org::Buffer> m_blockSumsBuffer;
    std::shared_ptr<org::Buffer> m_scannedBlockSumsBuffer;
    std::shared_ptr<org::Buffer> m_totalCountBuffer;
    bool m_runWhenComputeSWRasterEnabledOnly = false;
    bool m_enabled = false;
    void SizeBuffers(uint32_t numBuckets);
};
