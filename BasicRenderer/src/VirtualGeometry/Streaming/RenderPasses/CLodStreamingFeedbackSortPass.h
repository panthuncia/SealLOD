#pragma once

#include <array>
#include <memory>
#include <vector>

#include <rhi.h>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }

struct StreamingFeedbackSortBindings {
    // Setup, count, reduce, scan, scan-add, scatter.
    std::array<org::modules::ModulePipeline, 6> pipelines;
    org::modules::ModuleCommandSignature signature;
    org::DeclaredViewToken requestCounter;
    std::array<org::DeclaredViewToken, 7> uavs;
    org::DeclaredViewToken countScatterUav, reduceScanUav;
    org::ResourceBindingToken countScatterIndirect, reduceScanIndirect;
};

class CLodStreamingFeedbackSortPass final : public org::TypedRenderGraphPass<CLodStreamingFeedbackSortPass,
    org::EmptyPassFrameData, StreamingFeedbackSortBindings> {
public:
    CLodStreamingFeedbackSortPass(
        std::shared_ptr<org::Buffer> requestKeys,
        std::shared_ptr<org::Buffer> requests,
        std::shared_ptr<org::Buffer> requestCounter,
        std::shared_ptr<org::Buffer> keyScratch,
        std::shared_ptr<org::Buffer> payloadScratch,
        std::shared_ptr<org::Buffer> sumTable,
        std::shared_ptr<org::Buffer> reduceTable,
        std::shared_ptr<org::Buffer> constants,
        std::shared_ptr<org::Buffer> countScatterArgs,
        std::shared_ptr<org::Buffer> reduceScanArgs);

    StreamingFeedbackSortBindings Declare(org::PassBuilder& builder);
    // Kept recordings (M6 step 5): a fixed sort; only its pipelines' builds name the recording.
    void Revision(std::vector<uint64_t>& out) const;
    static void Record(const StreamingFeedbackSortBindings& bindings, org::PassRecordContext& context);

private:
    std::shared_ptr<org::Buffer> m_requestKeys;
    std::shared_ptr<org::Buffer> m_requests;
    std::shared_ptr<org::Buffer> m_requestCounter;
    std::shared_ptr<org::Buffer> m_keyScratch;
    std::shared_ptr<org::Buffer> m_payloadScratch;
    std::shared_ptr<org::Buffer> m_sumTable;
    std::shared_ptr<org::Buffer> m_reduceTable;
    std::shared_ptr<org::Buffer> m_constants;
    std::shared_ptr<org::Buffer> m_countScatterArgs;
    std::shared_ptr<org::Buffer> m_reduceScanArgs;
    std::array<org::modules::ModulePipeline, 6> m_pipelines;
};
