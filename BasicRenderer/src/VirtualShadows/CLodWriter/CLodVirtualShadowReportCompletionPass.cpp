#include "VirtualShadows/CLodWriter/CLodVirtualShadowReportCompletionPass.h"
#include "Render/PassBuilders.h"

#include <algorithm>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "Resources/Buffers/Buffer.h"

#include "../shaders/PerPassRootConstants/clodVirtualShadowReportCompletionRootConstants.h"

CLodVirtualShadowReportCompletionPass::CLodVirtualShadowReportCompletionPass(
    std::shared_ptr<org::Buffer> replayStateBuffer,
    std::array<std::shared_ptr<org::Buffer>, 3> reyesOverflowBuffers,
    std::shared_ptr<org::Buffer> writersIncompleteBuffer)
    : m_replayStateBuffer(std::move(replayStateBuffer))
    , m_reyesOverflowBuffers(std::move(reyesOverflowBuffers))
    , m_writersIncompleteBuffer(std::move(writersIncompleteBuffer))
{
}

CLodVirtualShadowReportCompletionBindings CLodVirtualShadowReportCompletionPass::Declare(org::PassBuilder& builder)
{
    builder.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
    CLodVirtualShadowReportCompletionBindings bindings{
        br::render::CLodPipelineService().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/ClusterLOD/clodVsmWriter.hlsl",
            L"CLodVirtualShadowReportWriterCompletionCSMain", "CLod.VirtualShadow.ReportWriterCompletion.PSO")),
        builder.ShaderResource(m_replayStateBuffer),
        builder.UnorderedAccess(m_writersIncompleteBuffer)};
    bindings.hasReyesOverflows = std::ranges::all_of(m_reyesOverflowBuffers, [](const auto& buffer) { return buffer != nullptr; });
    if (bindings.hasReyesOverflows) {
        for (size_t i = 0; i < m_reyesOverflowBuffers.size(); ++i) {
            bindings.reyesOverflows[i] = builder.ShaderResource(m_reyesOverflowBuffers[i]);
        }
    }
    return bindings;
}

void CLodVirtualShadowReportCompletionPass::Record(const CLodVirtualShadowReportCompletionBindings& bindings, org::PassRecordContext& recording)
{
    org::modules::record::MiscConstants constants{};
    constants[CLOD_VIRTUAL_SHADOW_REPORT_COMPLETION_REPLAY_STATE_DESCRIPTOR_INDEX] = recording.Index(bindings.replayState);
    constants[CLOD_VIRTUAL_SHADOW_REPORT_COMPLETION_WRITERS_INCOMPLETE_DESCRIPTOR_INDEX] = recording.Index(bindings.writersIncomplete);
    const uint32_t reyesOverflowSlots[3] = {
        CLOD_VIRTUAL_SHADOW_REPORT_COMPLETION_REYES_SPLIT_OVERFLOW_A_DESCRIPTOR_INDEX,
        CLOD_VIRTUAL_SHADOW_REPORT_COMPLETION_REYES_SPLIT_OVERFLOW_B_DESCRIPTOR_INDEX,
        CLOD_VIRTUAL_SHADOW_REPORT_COMPLETION_REYES_DICE_OVERFLOW_DESCRIPTOR_INDEX};
    for (size_t i = 0; i < 3; ++i) {
        constants[reyesOverflowSlots[i]] = bindings.hasReyesOverflows ? recording.Index(bindings.reyesOverflows[i]) : 0xFFFFFFFFu;
    }
    org::modules::record::DispatchCompute(recording, bindings.pipeline, constants, 1u);
}
