#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapBuildDispatchArgsPass.h"
#include <VSM/VsmSettingNames.h>
#include "Render/PassBuilders.h"

#include <VSM/VsmRootConstants.h>
#include "Resources/Buffers/Buffer.h"
#include "../shaders/PerPassRootConstants/vsmBuildDispatchArgsRootConstants.h"

VirtualShadowMapBuildDispatchArgsPass::VirtualShadowMapBuildDispatchArgsPass(
    vsm::Services services,
    std::shared_ptr<org::Buffer> sourceCounterBuffer,
    std::shared_ptr<org::Buffer> indirectArgsBuffer,
    uint32_t threadsPerGroup,
    uint32_t maxWorkItemCount)
    : m_services(services)
    , m_sourceCounterBuffer(std::move(sourceCounterBuffer))
    , m_indirectArgsBuffer(std::move(indirectArgsBuffer))
    , m_threadsPerGroup(threadsPerGroup)
    , m_maxWorkItemCount(maxWorkItemCount)
{
}

VirtualShadowMapBuildDispatchArgsBindings VirtualShadowMapBuildDispatchArgsPass::Declare(org::PassBuilder& builder)
{
    builder.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
    VirtualShadowMapBuildDispatchArgsBindings bindings{
        m_services.Pipelines().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/VirtualShadows/vsmPageManagement.hlsl",
            L"VsmBuildDispatchArgsCSMain", "Vsm.BuildDispatchArgs.PSO")),
        builder.ShaderResource(m_sourceCounterBuffer),
        builder.UnorderedAccess(m_indirectArgsBuffer),
        m_threadsPerGroup,
        m_maxWorkItemCount};
    m_pipelines.Clear();
    m_pipelines.Add(bindings.pipeline);
    return bindings;
}

void VirtualShadowMapBuildDispatchArgsPass::Record(const VirtualShadowMapBuildDispatchArgsBindings& bindings,
    org::PassRecordContext& recording)
{
    org::modules::record::MiscConstants constants{};
    constants[VSM_BUILD_DISPATCH_ARGS_SOURCE_COUNTER_DESCRIPTOR_INDEX] = recording.Index(bindings.sourceCounter);
    constants[VSM_BUILD_DISPATCH_ARGS_OUTPUT_DESCRIPTOR_INDEX] = recording.Index(bindings.indirectArgs);
    constants[VSM_BUILD_DISPATCH_ARGS_THREADS_PER_GROUP] = bindings.threadsPerGroup;
    constants[VSM_BUILD_DISPATCH_ARGS_MAX_WORK_ITEM_COUNT] = bindings.maxWorkItemCount;
    org::modules::record::DispatchCompute(recording, bindings.pipeline, constants, 1);
}
