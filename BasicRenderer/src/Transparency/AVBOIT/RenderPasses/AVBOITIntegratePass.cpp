#include "Transparency/AVBOIT/RenderPasses/AVBOITIntegratePass.h"
#include "Render/PassBuilders.h"

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BuiltinResources.h"
#include "BasicRenderer/Extensions/Transparency/OitResourceNames.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"
#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include "../shaders/oit/rootConstants/avboitIntegrateRootConstants.h"

AVBOITIntegratePass::AVBOITIntegratePass(
    std::shared_ptr<org::Buffer> configBuffer,
    std::shared_ptr<org::Buffer> fitStateBuffer,
    std::shared_ptr<org::PixelBuffer> occupancyTexture,
    std::shared_ptr<org::PixelBuffer> coverageTexture,
    std::shared_ptr<org::PixelBuffer> occupancySliceMaskTexture,
    std::shared_ptr<org::PixelBuffer> scalarExtinctionTexture,
    std::shared_ptr<org::PixelBuffer> chromaticExtinctionTexture,
    std::shared_ptr<org::PixelBuffer> integratedTransmittanceTexture,
    std::shared_ptr<org::PixelBuffer> zeroTransmittanceSliceTexture)
    : m_configBuffer(std::move(configBuffer))
    , m_fitStateBuffer(std::move(fitStateBuffer))
    , m_occupancyTexture(std::move(occupancyTexture))
    , m_coverageTexture(std::move(coverageTexture))
    , m_occupancySliceMaskTexture(std::move(occupancySliceMaskTexture))
    , m_scalarExtinctionTexture(std::move(scalarExtinctionTexture))
    , m_chromaticExtinctionTexture(std::move(chromaticExtinctionTexture))
    , m_integratedTransmittanceTexture(std::move(integratedTransmittanceTexture))
    , m_zeroTransmittanceSliceTexture(std::move(zeroTransmittanceSliceTexture))
{
}

AVBOITIntegrateBindings AVBOITIntegratePass::Declare(org::PassBuilder& builder)
{
    builder.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
    AVBOITIntegrateBindings bindings{
        br::render::CLodPipelineService().DeclarePipeline(org::modules::ComputePipeline(L"shaders/oit/AVBOITIntegrate.hlsl", L"CLodAVBOITIntegrateCS", "CLod.AVBOITIntegrate.PSO")),
        builder.ShaderResource(m_configBuffer),
        builder.ShaderResource(m_fitStateBuffer),
        builder.UnorderedAccess(m_occupancyTexture) };

    builder.UnorderedAccess(
        oit::in::DebugTarget,
        m_coverageTexture,
        m_occupancySliceMaskTexture,
        m_scalarExtinctionTexture,
        m_chromaticExtinctionTexture,
        m_integratedTransmittanceTexture,
        m_zeroTransmittanceSliceTexture);

    builder.ConstantBuffer(oit::in::FrameConstants);
    return bindings;
}

void AVBOITIntegratePass::Update(const org::UpdateExecutionContext& executionContext)
{
    (void)executionContext;
}

AVBOITIntegrateFrame AVBOITIntegratePass::Prepare(
    const AVBOITIntegrateBindings& bindings, const org::PassPrepareContext& preparation) const {
    if (!m_configBuffer || !m_fitStateBuffer || !m_occupancyTexture || !m_coverageTexture ||
        !m_occupancySliceMaskTexture || !m_scalarExtinctionTexture || !m_chromaticExtinctionTexture ||
        !m_zeroTransmittanceSliceTexture) {
        return {};
    }

    const auto& occupancy = preparation.Describe(bindings.occupancy);
    const uint32_t groupCountX = (occupancy.texture.width + 7u) / 8u;
    const uint32_t groupCountY = (occupancy.texture.height + 7u) / 8u;
    return {groupCountX, groupCountY};
}

void AVBOITIntegratePass::Record(const AVBOITIntegrateBindings& bindings, const AVBOITIntegrateFrame& frame, org::PassRecordContext& context) {
    if (!frame.groupsX || !frame.groupsY) return;
    org::modules::record::MiscConstants constants{};
    constants[CLOD_AVBOIT_VBOIT_INTEGRATE_CONFIG_DESCRIPTOR_INDEX] = context.Index(bindings.config);
    constants[CLOD_AVBOIT_VBOIT_INTEGRATE_FIT_STATE_DESCRIPTOR_INDEX] = context.Index(bindings.state);
    org::modules::record::DispatchCompute(context, bindings.pipeline, constants, frame.groupsX, frame.groupsY);
}
