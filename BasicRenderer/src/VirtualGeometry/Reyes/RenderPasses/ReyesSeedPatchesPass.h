#pragma once

#include <memory>

#include <rhi.h>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/PassRevision.h>

namespace org { class Buffer; }
namespace org { class ResourceGroup; }

struct ReyesSeedPatchesBindings {
    org::modules::ModulePipeline pipeline;
    org::modules::ModuleCommandSignature commandSignature;
    org::DeclaredViewToken visible;
    org::DeclaredViewToken owned;
    org::DeclaredViewToken ownedCounter;
    org::DeclaredViewToken splitQueue;
    org::DeclaredViewToken splitCounter;
    org::DeclaredViewToken splitOverflow;
    org::ResourceBindingToken indirectArgs;
    uint32_t capacity = 0, phase = 0;
};

class ReyesSeedPatchesPass final : public org::TypedRenderGraphPass<ReyesSeedPatchesPass,
    org::EmptyPassFrameData, ReyesSeedPatchesBindings> {
public:
    ReyesSeedPatchesPass(
        std::shared_ptr<org::Buffer> visibleClustersBuffer,
        std::shared_ptr<org::Buffer> ownedClustersBuffer,
        std::shared_ptr<org::Buffer> ownedClustersCounterBuffer,
        std::shared_ptr<org::Buffer> splitQueueBuffer,
        std::shared_ptr<org::Buffer> splitQueueCounterBuffer,
        std::shared_ptr<org::Buffer> splitQueueOverflowBuffer,
        std::shared_ptr<org::Buffer> indirectArgsBuffer,
        std::shared_ptr<org::ResourceGroup> slabResourceGroup,
        uint32_t maxSplitQueueEntries,
        uint32_t phaseIndex);

    ReyesSeedPatchesBindings Declare(org::PassBuilder& builder);
    static void Record(const ReyesSeedPatchesBindings& bindings, org::PassRecordContext& recording);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    // Kept recordings (M6 step 8): Record bakes only its bindings and its pipelines' builds.
    void Revision(std::vector<uint64_t>& out) const { m_pipelines.Append(out); }

private:
    org::modules::PipelineRevisionSet m_pipelines;
    std::shared_ptr<org::Buffer> m_visibleClustersBuffer;
    std::shared_ptr<org::Buffer> m_ownedClustersBuffer;
    std::shared_ptr<org::Buffer> m_ownedClustersCounterBuffer;
    std::shared_ptr<org::Buffer> m_splitQueueBuffer;
    std::shared_ptr<org::Buffer> m_splitQueueCounterBuffer;
    std::shared_ptr<org::Buffer> m_splitQueueOverflowBuffer;
    std::shared_ptr<org::Buffer> m_indirectArgsBuffer;
    std::shared_ptr<org::ResourceGroup> m_slabResourceGroup;
    uint32_t m_maxSplitQueueEntries = 0u;
    uint32_t m_phaseIndex = 0u;
};
