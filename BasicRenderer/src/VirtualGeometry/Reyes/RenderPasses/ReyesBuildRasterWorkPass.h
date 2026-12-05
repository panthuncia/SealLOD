#pragma once

#include <memory>

#include <rhi.h>

#include "Interfaces/IDynamicDeclaredResources.h"
#include "VirtualGeometry/GraphIntegration/CLodViewTables.h"
#include "Render/PreparedTablePublisher.h"
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/PassRevision.h>

namespace org { class Buffer; }
namespace org { class ResourceGroup; }

struct ReyesBuildRasterWorkBindings {
    org::modules::ModulePipeline pipeline;
    org::modules::ModuleCommandSignature commandSignature;
    org::DeclaredViewToken diceQueue, diceCounter, readOffset, tessConfigs, output, outputCounter, telemetry;
    org::ResourceBindingToken indirectArgs;
    org::DeclaredViewToken visibleClusters, visibleTransforms, replayQueue, replayCounter, replayOverflow;
    org::DeclaredTableLayout<CLodViewDepthSRVIndex> viewDepthLayout;
    uint32_t capacity = 0, phase = 0, replayCapacity = 0;
    bool hasReadOffset = false, hasVisibleClusters = false, hasVisibleTransforms = false, hasViewDepthIndices = false;
    bool hasReplayQueue = false, hasReplayCounter = false, hasReplayOverflow = false, useAabbOcclusion = false;
};

struct ReyesBuildRasterWorkFrame {
    uint32_t viewDepthTableIndex = 0xFFFFFFFFu;
    bool operator==(const ReyesBuildRasterWorkFrame&) const = default;
};

class ReyesBuildRasterWorkPass final : public org::TypedRenderGraphPass<ReyesBuildRasterWorkPass,
    ReyesBuildRasterWorkFrame, ReyesBuildRasterWorkBindings>, public org::IDynamicDeclaredResources {
public:
    ReyesBuildRasterWorkPass(
        std::shared_ptr<org::Buffer> diceQueueBuffer,
        std::shared_ptr<org::Buffer> diceQueueCounterBuffer,
        std::shared_ptr<org::Buffer> diceQueueReadOffsetBuffer,
        std::shared_ptr<org::Buffer> tessTableConfigsBuffer,
        std::shared_ptr<org::Buffer> rasterWorkBuffer,
        std::shared_ptr<org::Buffer> rasterWorkCounterBuffer,
        std::shared_ptr<org::Buffer> indirectArgsBuffer,
        std::shared_ptr<org::Buffer> telemetryBuffer,
        uint32_t rasterWorkCapacity,
        uint32_t phaseIndex = 0u,
        std::shared_ptr<org::Buffer> visibleClustersBuffer = nullptr,
        std::shared_ptr<org::Buffer> visibleClusterTransformIndicesBuffer = nullptr,
        bool enableViewDepthOcclusion = false,
        std::shared_ptr<org::Buffer> replayDiceQueueBuffer = nullptr,
        std::shared_ptr<org::Buffer> replayDiceQueueCounterBuffer = nullptr,
        std::shared_ptr<org::Buffer> replayDiceQueueOverflowBuffer = nullptr,
        uint32_t replayDiceQueueCapacity = 0u,
        std::shared_ptr<org::ResourceGroup> slabResourceGroup = nullptr);

    ReyesBuildRasterWorkBindings Declare(org::PassBuilder& builder);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    // A staged recording's frame (clod::CLodFrame::stagedRun), whose Update does not run: the view depth table as its Update takes it.
    void TakeFrameValues(const org::UpdateExecutionContext& executionContext) override;
    bool DeclaredResourcesChanged() const override { return m_declaredResourcesChanged; }
    // Kept recordings (M6 step 8): beyond its bindings and pipelines, Record bakes the index of the view table Prepare
    // publishes, whose rows follow the views Update took.
    void Revision(std::vector<uint64_t>& out) const {
        m_pipelines.Append(out);
        m_viewDepthTable.AppendRevision(out);
    }
    ReyesBuildRasterWorkFrame Prepare(const ReyesBuildRasterWorkBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const ReyesBuildRasterWorkBindings& bindings, const ReyesBuildRasterWorkFrame& frame,
        org::PassRecordContext& recording);

private:
    org::modules::PipelineRevisionSet m_pipelines;
    std::shared_ptr<org::Buffer> m_diceQueueBuffer;
    std::shared_ptr<org::Buffer> m_diceQueueCounterBuffer;
    std::shared_ptr<org::Buffer> m_diceQueueReadOffsetBuffer;
    std::shared_ptr<org::Buffer> m_tessTableConfigsBuffer;
    std::shared_ptr<org::Buffer> m_rasterWorkBuffer;
    std::shared_ptr<org::Buffer> m_rasterWorkCounterBuffer;
    std::shared_ptr<org::Buffer> m_indirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_telemetryBuffer;
    std::shared_ptr<org::Buffer> m_visibleClustersBuffer;
    std::shared_ptr<org::Buffer> m_visibleClusterTransformIndicesBuffer;
    bool m_enableViewDepthOcclusion = false;
    // Linear-depth SRV per view for patch occlusion; it embeds descriptors, so
    // it is published during preparation from the frame's bindings. Phase 1
    // tests against history depth, as the phase-1 culling pass does.
    org::PreparedTablePublisher m_viewDepthPublisher{"CLod Reyes Build Raster Work View Depth SRV Indices"};
    CLodDeclaredViewDepthTable m_viewDepthTable;
    bool m_declaredResourcesChanged = true;
    std::shared_ptr<org::Buffer> m_replayDiceQueueBuffer;
    std::shared_ptr<org::Buffer> m_replayDiceQueueCounterBuffer;
    std::shared_ptr<org::Buffer> m_replayDiceQueueOverflowBuffer;
    std::shared_ptr<org::ResourceGroup> m_slabResourceGroup;
    uint32_t m_rasterWorkCapacity = 0u;
    uint32_t m_phaseIndex = 0u;
    uint32_t m_replayDiceQueueCapacity = 0u;
};
