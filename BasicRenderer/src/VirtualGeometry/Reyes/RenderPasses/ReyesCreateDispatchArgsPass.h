#pragma once

#include <memory>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/PassRevision.h>

namespace org { class Buffer; }

struct ReyesCreateDispatchArgsBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken sourceCounter, indirectArgs, sourceBaseCounter;
    uint32_t threadsPerGroup = 0;
    uint32_t maxWorkItemCount = 0;
    bool hasSourceBaseCounter = false;
};

class ReyesCreateDispatchArgsPass final : public org::TypedRenderGraphPass<ReyesCreateDispatchArgsPass,
    org::EmptyPassFrameData, ReyesCreateDispatchArgsBindings> {
public:
    ReyesCreateDispatchArgsPass(
        std::shared_ptr<org::Buffer> sourceCounterBuffer,
        std::shared_ptr<org::Buffer> indirectArgsBuffer,
        std::shared_ptr<org::Buffer> sourceBaseCounterBuffer = nullptr,
        uint32_t threadsPerGroup = 64u,
        uint32_t maxWorkItemCount = 0xFFFFFFFFu);

    ReyesCreateDispatchArgsBindings Declare(org::PassBuilder& builder);
    void Initialize();
    static void Record(const ReyesCreateDispatchArgsBindings& bindings, org::PassRecordContext& recording);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    void ShutdownPass();
    // Kept recordings (M6 step 8): Record bakes only its bindings and its pipelines' builds.
    void Revision(std::vector<uint64_t>& out) const { m_pipelines.Append(out); }

private:
    org::modules::PipelineRevisionSet m_pipelines;
    std::shared_ptr<org::Buffer> m_sourceCounterBuffer;
    std::shared_ptr<org::Buffer> m_indirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_sourceBaseCounterBuffer;
    uint32_t m_threadsPerGroup = 64u;
    uint32_t m_maxWorkItemCount = 0xFFFFFFFFu;
};
