#pragma once

#include <VSM/VsmServices.h>
#include <memory>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/PassRevision.h>

namespace org { class Buffer; }

namespace vsm {

struct VirtualShadowMapBuildDispatchArgsBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken sourceCounter, indirectArgs;
    uint32_t threadsPerGroup = 0;
    uint32_t maxWorkItemCount = 0;
};

// Indirect dispatch arguments (vsm::DispatchIndirectCommand) for a count the GPU produced: min(count, max) work items in groups of
// threadsPerGroup.
class VirtualShadowMapBuildDispatchArgsPass final : public org::TypedRenderGraphPass<VirtualShadowMapBuildDispatchArgsPass,
    org::EmptyPassFrameData, VirtualShadowMapBuildDispatchArgsBindings> {
public:
    VirtualShadowMapBuildDispatchArgsPass(
        vsm::Services services,
        std::shared_ptr<org::Buffer> sourceCounterBuffer,
        std::shared_ptr<org::Buffer> indirectArgsBuffer,
        uint32_t threadsPerGroup,
        uint32_t maxWorkItemCount);

    VirtualShadowMapBuildDispatchArgsBindings Declare(org::PassBuilder& builder);
    static void Record(const VirtualShadowMapBuildDispatchArgsBindings& bindings, org::PassRecordContext& recording);
    // Kept recordings: Record bakes only its bindings and its pipeline's build.
    void Revision(std::vector<uint64_t>& out) const { m_pipelines.Append(out); }

private:
    vsm::Services m_services;
    org::modules::PipelineRevisionSet m_pipelines;
    std::shared_ptr<org::Buffer> m_sourceCounterBuffer;
    std::shared_ptr<org::Buffer> m_indirectArgsBuffer;
    uint32_t m_threadsPerGroup = 64u;
    uint32_t m_maxWorkItemCount = 0xFFFFFFFFu;
};

} // namespace vsm
