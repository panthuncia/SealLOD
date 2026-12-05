#include "VirtualGeometry/Rasterization/RenderPasses/RasterBucketCreateCommandPass.h"
#include "Render/PassBuilders.h"

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include "../shaders/PerPassRootConstants/clodCreateCommandRootConstants.h"

RasterBucketCreateCommandPass::RasterBucketCreateCommandPass(
    std::shared_ptr<org::Buffer> visibleClustersCounterBuffer,
    std::shared_ptr<org::Buffer> histogramIndirectCommand,
    std::shared_ptr<org::Buffer> occlusionReplayStateBuffer,
    std::shared_ptr<org::Buffer> occlusionNodeGpuInputsBuffer,
    uint32_t visibleClustersCapacity,
    bool runWhenComputeSWRasterEnabledOnly,
    bool patchReplayNodeInputs)
    : m_visibleClustersCounterBuffer(std::move(visibleClustersCounterBuffer))
    , m_histogramIndirectCommand(std::move(histogramIndirectCommand))
    , m_occlusionReplayStateBuffer(std::move(occlusionReplayStateBuffer))
    , m_occlusionNodeGpuInputsBuffer(std::move(occlusionNodeGpuInputsBuffer))
    , m_visibleClustersCapacity(visibleClustersCapacity)
    , m_runWhenComputeSWRasterEnabledOnly(runWhenComputeSWRasterEnabledOnly)
    , m_patchReplayNodeInputs(patchReplayNodeInputs) {
}

RasterBucketCreateCommandBindings RasterBucketCreateCommandPass::Declare(org::PassBuilder& builder) {
    RasterBucketCreateCommandBindings bindings{
        br::render::CLodPipelineService().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/ClusterLOD/clodUtil.hlsl",
            L"CreateRasterBucketsHistogramCommandCSMain", "CLod_RasterBucketsCreateCommandPSO")),
        builder.ShaderResource(m_visibleClustersCounterBuffer),
        builder.UnorderedAccess(m_histogramIndirectCommand)};
    if (m_patchReplayNodeInputs) {
        bindings.replayState = builder.ShaderResource(m_occlusionReplayStateBuffer);
        bindings.nodeInputs = builder.UnorderedAccess(m_occlusionNodeGpuInputsBuffer);
    }
    builder.ConstantBuffer(CLodIn::View::FrameConstants);
    bindings.visibleCapacity = m_visibleClustersCapacity;
    bindings.patchReplay = m_patchReplayNodeInputs;
    m_pipelines.Clear();
    m_pipelines.Add(bindings.pipeline);
    return bindings;
}

RasterBucketCreateCommandFrame RasterBucketCreateCommandPass::Prepare(
    const RasterBucketCreateCommandBindings&, const org::PassPrepareContext&) const {
    return m_taken;
}

void RasterBucketCreateCommandPass::TakeFrameValues(const org::UpdateExecutionContext& execution) {
    const auto* context = execution.hostData ? execution.hostData->Get<UpdateContext>() : nullptr;
    const bool enabled = !m_runWhenComputeSWRasterEnabledOnly ||
        CLodSoftwareRasterUsesCompute(br::render::CLodTryGetEnumSetting<CLodSoftwareRasterMode>(CLodSoftwareRasterModeSettingName).value());
    m_taken = {context ? context->preparedRasterBucketCount : 0u, enabled ? 1u : 0u};
}

void RasterBucketCreateCommandPass::Record(const RasterBucketCreateCommandBindings& bindings,
    const RasterBucketCreateCommandFrame& frame, org::PassRecordContext& context) {
    org::modules::record::MiscConstants constants{};
    constants[CLOD_CREATE_VISIBLE_CLUSTERS_COUNTER_DESCRIPTOR_INDEX] = context.Index(bindings.visibleCount);
    constants[CLOD_CREATE_RASTER_BUCKET_HISTOGRAM_COMMAND_DESCRIPTOR_INDEX] = context.Index(bindings.indirectCommand);
    constants[CLOD_CREATE_OCCLUSION_REPLAY_STATE_DESCRIPTOR_INDEX] =
        bindings.patchReplay ? context.Index(bindings.replayState) : 0xFFFFFFFFu;
    constants[CLOD_CREATE_WORKGRAPH_NODE_INPUTS_DESCRIPTOR_INDEX] =
        bindings.patchReplay ? context.Index(bindings.nodeInputs) : 0xFFFFFFFFu;
    constants[CLOD_CREATE_NUM_RASTER_BUCKETS] = frame.numBuckets;
    constants[CLOD_CREATE_VISIBLE_CLUSTERS_CAPACITY] = bindings.visibleCapacity;
    org::modules::record::DispatchCompute(context, bindings.pipeline, constants, frame.groups);
}
