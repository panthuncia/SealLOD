#include "VirtualGeometry/Reyes/RenderPasses/ReyesSplitPass.h"
#include "Render/PassBuilders.h"

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "VirtualGeometry/Integration/CLodHost.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodShaderInterfaces.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "../shaders/PerPassRootConstants/clodReyesSplitRootConstants.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"

ReyesSplitPass::ReyesSplitPass(
    std::shared_ptr<org::Buffer> visibleClustersBuffer,
    std::shared_ptr<org::Buffer> inputSplitQueueBuffer,
    std::shared_ptr<org::Buffer> inputSplitQueueCounterBuffer,
    std::shared_ptr<org::Buffer> outputSplitQueueBuffer,
    std::shared_ptr<org::Buffer> outputSplitQueueCounterBuffer,
    std::shared_ptr<org::Buffer> outputSplitQueueOverflowBuffer,
    std::shared_ptr<org::Buffer> diceQueueBuffer,
    std::shared_ptr<org::Buffer> diceQueueCounterBuffer,
    std::shared_ptr<org::Buffer> diceQueueOverflowBuffer,
    std::shared_ptr<org::Buffer> tessTableConfigsBuffer,
    std::shared_ptr<org::Buffer> tessTableVerticesBuffer,
    std::shared_ptr<org::Buffer> tessTableTrianglesBuffer,
    std::shared_ptr<org::Buffer> shadowClipmapInfoBuffer,
    std::shared_ptr<org::PixelBuffer> shadowDirtyHierarchyTexture,
    std::shared_ptr<org::Buffer> indirectArgsBuffer,
    std::shared_ptr<org::Buffer> telemetryBuffer,
    uint32_t maxSplitQueueEntries,
    uint32_t splitPassIndex,
    uint32_t maxSplitPassCount,
    uint32_t phaseIndex,
    bool enableViewDepthOcclusion,
    std::shared_ptr<org::Buffer> replaySplitQueueBuffer,
    std::shared_ptr<org::Buffer> replaySplitQueueCounterBuffer,
    std::shared_ptr<org::Buffer> replaySplitQueueOverflowBuffer)
    : m_visibleClustersBuffer(std::move(visibleClustersBuffer))
    , m_inputSplitQueueBuffer(std::move(inputSplitQueueBuffer))
    , m_inputSplitQueueCounterBuffer(std::move(inputSplitQueueCounterBuffer))
    , m_outputSplitQueueBuffer(std::move(outputSplitQueueBuffer))
    , m_outputSplitQueueCounterBuffer(std::move(outputSplitQueueCounterBuffer))
    , m_outputSplitQueueOverflowBuffer(std::move(outputSplitQueueOverflowBuffer))
    , m_diceQueueBuffer(std::move(diceQueueBuffer))
    , m_diceQueueCounterBuffer(std::move(diceQueueCounterBuffer))
    , m_diceQueueOverflowBuffer(std::move(diceQueueOverflowBuffer))
    , m_tessTableConfigsBuffer(std::move(tessTableConfigsBuffer))
    , m_tessTableVerticesBuffer(std::move(tessTableVerticesBuffer))
    , m_tessTableTrianglesBuffer(std::move(tessTableTrianglesBuffer))
    , m_shadowClipmapInfoBuffer(std::move(shadowClipmapInfoBuffer))
    , m_shadowDirtyHierarchyTexture(std::move(shadowDirtyHierarchyTexture))
    , m_indirectArgsBuffer(std::move(indirectArgsBuffer))
    , m_telemetryBuffer(std::move(telemetryBuffer))
    , m_enableViewDepthOcclusion(enableViewDepthOcclusion)
    , m_replaySplitQueueBuffer(std::move(replaySplitQueueBuffer))
    , m_replaySplitQueueCounterBuffer(std::move(replaySplitQueueCounterBuffer))
    , m_replaySplitQueueOverflowBuffer(std::move(replaySplitQueueOverflowBuffer))
    , m_maxSplitQueueEntries(maxSplitQueueEntries)
    , m_splitPassIndex(splitPassIndex)
    , m_maxSplitPassCount(maxSplitPassCount)
    , m_phaseIndex(phaseIndex) {
}

ReyesSplitBindings ReyesSplitPass::Declare(org::PassBuilder& declaration)
{
    // A new graph's first declaration: from the views its build started with, as the first Update will see them.
    if (const auto* seed = br::render::BuildUpdateContext(); seed && m_enableViewDepthOcclusion)
        (void)m_viewDepthTable.Update(CLodViews(*seed), m_phaseIndex == 1u);
    declaration.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
    auto* builder = &declaration;
    builder->ShaderResource(
            CLodIn::Scene::MeshTemplates,
            CLodIn::Scene::DrawRecords,
            CLodIn::Scene::InstanceTransforms,
            CLodIn::Scene::ObjectTransforms,
            CLodIn::Scene::MeshRecords, CLod::MaterialPalettes, CLod::AssemblyMaterialBases,
            CLodIn::View::CullingCameras,
            CLodIn::View::Cameras);
    // The displacement material, and the material reads of clodResolveCommon.hlsli.
    clod::DeclareCLodShaderInterfaces(*builder, { clod::kShaderInterfaceMaterialDisplacement, clod::kShaderInterfaceMaterialResolve });
    ReyesSplitBindings bindings;
    bindings.clearCountersPipeline = br::render::CLodPipelineService().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/ClusterLOD/clodUtil.hlsl",
        L"ClearReyesSplitOutputCountersCSMain", "CLod.ReyesSplit.ClearCounters.PSO"));
    bindings.pipeline = br::render::CLodPipelineService().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/ClusterLOD/reyesSplit.hlsl",
        L"ReyesSplitCS", "CLod.ReyesSplit.PSO"));
    bindings.commandSignature = br::render::CLodPipelineService().DeclareCommandSignature(org::modules::RawDispatchCommandSignature());
    bindings.visible = builder->ShaderResource(m_visibleClustersBuffer).View();
    bindings.inputQueue = builder->ShaderResource(m_inputSplitQueueBuffer).View();
    bindings.inputCounter = builder->ShaderResource(m_inputSplitQueueCounterBuffer).View();
    bindings.outputQueue = builder->UnorderedAccess(m_outputSplitQueueBuffer).View();
    bindings.outputCounter = builder->UnorderedAccess(m_outputSplitQueueCounterBuffer).View();
    bindings.outputOverflow = builder->UnorderedAccess(m_outputSplitQueueOverflowBuffer).View();
    bindings.diceQueue = builder->UnorderedAccess(m_diceQueueBuffer).View();
    bindings.diceCounter = builder->UnorderedAccess(m_diceQueueCounterBuffer).View();
    bindings.diceOverflow = builder->UnorderedAccess(m_diceQueueOverflowBuffer).View();
    bindings.tessConfigs = builder->ShaderResource(m_tessTableConfigsBuffer).View();
    bindings.tessVertices = builder->ShaderResource(m_tessTableVerticesBuffer).View();
    bindings.tessTriangles = builder->ShaderResource(m_tessTableTrianglesBuffer).View();
    bindings.indirectArgs = builder->IndirectArguments(m_indirectArgsBuffer);
    bindings.telemetry = builder->UnorderedAccess(m_telemetryBuffer).View();
    if (m_enableViewDepthOcclusion) {
        m_viewDepthTable.Declare(*builder);
        bindings.viewDepthLayout = m_viewDepthTable.Layout();
        bindings.hasViewDepth = true;
    }
    if (m_replaySplitQueueBuffer) {
        bindings.replayQueue = builder->UnorderedAccess(m_replaySplitQueueBuffer).View(); bindings.hasReplayQueue = true;
    }
    if (m_replaySplitQueueCounterBuffer) {
        bindings.replayCounter = builder->UnorderedAccess(m_replaySplitQueueCounterBuffer).View(); bindings.hasReplayCounter = true;
    }
    if (m_replaySplitQueueOverflowBuffer) {
        bindings.replayOverflow = builder->UnorderedAccess(m_replaySplitQueueOverflowBuffer).View(); bindings.hasReplayOverflow = true;
    }
    if (m_shadowClipmapInfoBuffer) {
        bindings.shadowClipmap = builder->ShaderResource(m_shadowClipmapInfoBuffer).View();
        builder->ShaderResource(CLodVsm::CompactShadowCameras);
        bindings.hasShadowClipmap = true;
    }
    if (m_shadowDirtyHierarchyTexture) {
        bindings.shadowDirty = builder->ShaderResource(m_shadowDirtyHierarchyTexture, org::SrvView{static_cast<uint32_t>(org::SRVViewType::Texture2DArrayFull)}).View(); bindings.hasShadowDirty = true;
    }

    builder->ConstantBuffer(CLodIn::View::FrameConstants);
    bindings.capacity = m_maxSplitQueueEntries;
    bindings.maxPassCount = m_maxSplitPassCount;
    bindings.phase = m_phaseIndex;
    bindings.useAabbOcclusion = br::render::CLodTryGetBoolSetting(CLodReyesUseAabbOcclusionSettingName).value();
    m_pipelines.Clear();
    m_pipelines.Add(bindings.clearCountersPipeline);
    m_pipelines.Add(bindings.pipeline);
    return bindings;
}



void ReyesSplitPass::TakeFrameValues(const org::UpdateExecutionContext& executionContext) {
    const auto* context = executionContext.hostData ? executionContext.hostData->Get<UpdateContext>() : nullptr;
    if (!context || context->stagedRun == UINT32_MAX) return;
    m_declaredResourcesChanged = m_enableViewDepthOcclusion && m_viewDepthTable.Update(CLodViews(*context), m_phaseIndex == 1u);
}

void ReyesSplitPass::Update(const org::UpdateExecutionContext& executionContext) {
    const auto* context = executionContext.hostData->Get<UpdateContext>();
    m_declaredResourcesChanged = m_enableViewDepthOcclusion
        && m_viewDepthTable.Update(CLodViews(*context), m_phaseIndex == 1u);
}

ReyesSplitFrameData ReyesSplitPass::Prepare(const ReyesSplitBindings& bindings,
    const org::PassPrepareContext& preparation) const
{
    ReyesSplitFrameData data{};
    if (bindings.hasViewDepth) {
        data.viewDepthTableIndex = m_viewDepthTable.Publish(preparation, m_viewDepthPublisher, bindings.viewDepthLayout);
    }
    return data;
}

void ReyesSplitPass::Record(const ReyesSplitBindings& bindings, const ReyesSplitFrameData& data,
    org::PassRecordContext& recording) {
    org::modules::record::MiscConstants c{};
    const auto srv = [&](const org::DeclaredViewToken& token) { return recording.Index(token); };
    const auto uav = [&](const org::DeclaredViewToken& token) { return recording.Index(token); };
    c[CLOD_REYES_SPLIT_VISIBLE_CLUSTERS_BUFFER_DESCRIPTOR_INDEX] = srv(bindings.visible);
    c[CLOD_REYES_SPLIT_MAX_PASS_COUNT] = bindings.maxPassCount;
    c[CLOD_REYES_SPLIT_INPUT_QUEUE_DESCRIPTOR_INDEX] = srv(bindings.inputQueue);
    c[CLOD_REYES_SPLIT_INPUT_QUEUE_COUNTER_DESCRIPTOR_INDEX] = srv(bindings.inputCounter);
    c[CLOD_REYES_SPLIT_OUTPUT_SPLIT_QUEUE_DESCRIPTOR_INDEX] = uav(bindings.outputQueue);
    c[CLOD_REYES_SPLIT_OUTPUT_SPLIT_QUEUE_COUNTER_DESCRIPTOR_INDEX] = uav(bindings.outputCounter);
    c[CLOD_REYES_SPLIT_OUTPUT_SPLIT_QUEUE_OVERFLOW_DESCRIPTOR_INDEX] = uav(bindings.outputOverflow);
    c[CLOD_REYES_SPLIT_OUTPUT_DICE_QUEUE_DESCRIPTOR_INDEX] = uav(bindings.diceQueue);
    c[CLOD_REYES_SPLIT_OUTPUT_DICE_QUEUE_COUNTER_DESCRIPTOR_INDEX] = uav(bindings.diceCounter);
    c[CLOD_REYES_SPLIT_OUTPUT_DICE_QUEUE_OVERFLOW_DESCRIPTOR_INDEX] = uav(bindings.diceOverflow);
    c[CLOD_REYES_SPLIT_TESS_TABLE_CONFIGS_DESCRIPTOR_INDEX] = srv(bindings.tessConfigs);
    c[CLOD_REYES_SPLIT_TESS_TABLE_VERTICES_DESCRIPTOR_INDEX] = srv(bindings.tessVertices);
    c[CLOD_REYES_SPLIT_TESS_TABLE_TRIANGLES_DESCRIPTOR_INDEX] = srv(bindings.tessTriangles);
    c[CLOD_REYES_SPLIT_QUEUE_CAPACITY] = bindings.capacity;
    c[CLOD_REYES_SPLIT_TELEMETRY_DESCRIPTOR_INDEX] = uav(bindings.telemetry);
    c[CLOD_REYES_SPLIT_SHADOW_CLIPMAP_INFO_DESCRIPTOR_INDEX] = bindings.hasShadowClipmap ? srv(bindings.shadowClipmap) : 0xFFFFFFFFu;
    c[CLOD_REYES_SPLIT_SHADOW_DIRTY_HIERARCHY_DESCRIPTOR_INDEX] = bindings.hasShadowDirty ? srv(bindings.shadowDirty) : 0xFFFFFFFFu;
    c[CLOD_REYES_SPLIT_VIEW_DEPTH_SRV_INDICES_DESCRIPTOR_INDEX] = data.viewDepthTableIndex;
    c[CLOD_REYES_SPLIT_REPLAY_SPLIT_QUEUE_DESCRIPTOR_INDEX] = bindings.hasReplayQueue ? uav(bindings.replayQueue) : 0xFFFFFFFFu;
    c[CLOD_REYES_SPLIT_REPLAY_SPLIT_QUEUE_COUNTER_DESCRIPTOR_INDEX] = bindings.hasReplayCounter ? uav(bindings.replayCounter) : 0xFFFFFFFFu;
    c[CLOD_REYES_SPLIT_REPLAY_SPLIT_QUEUE_OVERFLOW_DESCRIPTOR_INDEX] = bindings.hasReplayOverflow ? uav(bindings.replayOverflow) : 0xFFFFFFFFu;
    c[CLOD_REYES_SPLIT_ENABLE_PATCH_OCCLUSION] = bindings.hasViewDepth && bindings.hasReplayQueue && bindings.hasReplayCounter && bindings.hasReplayOverflow;
    c[CLOD_REYES_SPLIT_PHASE_INDEX] = bindings.phase;
    c[CLOD_REYES_SPLIT_USE_AABB_OCCLUSION] = bindings.useAabbOcclusion ? 1u : 0u;

    org::modules::record::DispatchCompute(recording, bindings.clearCountersPipeline, c, 1);
    // Split atomics must observe the preceding counter reset.
    recording.BufferBarriers({bindings.outputCounter.Resource(), bindings.outputOverflow.Resource()},
        rhi::ResourceAccessType::UnorderedAccess, rhi::ResourceAccessType::UnorderedAccess);
    org::modules::record::DispatchComputeIndirect(recording, bindings.pipeline, c, bindings.commandSignature,
        bindings.indirectArgs);
}
