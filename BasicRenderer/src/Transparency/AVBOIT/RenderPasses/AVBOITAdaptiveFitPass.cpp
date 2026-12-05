#include "Transparency/AVBOIT/RenderPasses/AVBOITAdaptiveFitPass.h"
#include "Render/PassBuilders.h"

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "VirtualGeometry/Integration/CLodHost.h"
#include "Resources/Buffers/Buffer.h"

#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include "../shaders/PerPassRootConstants/clodAVBOITAdaptiveFitRootConstants.h"

AVBOITAdaptiveFitPass::AVBOITAdaptiveFitPass(
    std::shared_ptr<org::Buffer> configBuffer,
    std::shared_ptr<org::Buffer> fitStateBuffer)
    : m_configBuffer(std::move(configBuffer))
    , m_fitStateBuffer(std::move(fitStateBuffer))
{
}

AVBOITAdaptiveFitBindings AVBOITAdaptiveFitPass::Declare(org::PassBuilder& builder)
{
    builder.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
    return {br::render::CLodPipelineService().DeclarePipeline(org::modules::ComputePipeline(L"shaders/ClusterLOD/AVBOITAdaptiveFit.hlsl", L"CLodAVBOITAdaptiveFitCS", "CLod.AVBOITAdaptiveFit.PSO")), builder.UnorderedAccess(m_configBuffer), builder.ShaderResource(m_fitStateBuffer)};
}

AVBOITAdaptiveFitFrame AVBOITAdaptiveFitPass::Prepare(
    const AVBOITAdaptiveFitBindings&, const org::PassPrepareContext&) const {
    if (!m_configBuffer || !m_fitStateBuffer) {
        return {};
    }

    return {1u, 1u};
}

void AVBOITAdaptiveFitPass::Record(const AVBOITAdaptiveFitBindings& bindings, const AVBOITAdaptiveFitFrame& frame, org::PassRecordContext& context) {
    if (!frame.groupsX || !frame.groupsY) return;
    org::modules::record::MiscConstants constants{};
    constants[CLOD_AVBOIT_VBOIT_ADAPTIVE_FIT_CONFIG_DESCRIPTOR_INDEX] = context.Index(bindings.config);
    constants[CLOD_AVBOIT_VBOIT_ADAPTIVE_FIT_STATE_DESCRIPTOR_INDEX] = context.Index(bindings.state);
    org::modules::record::DispatchCompute(context, bindings.pipeline, constants, frame.groupsX, frame.groupsY);
}
