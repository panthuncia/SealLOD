#pragma once

#include <memory>
#include <vector>

#include <rhi.h>

#include "Interfaces/IDynamicDeclaredResources.h"
#include "VirtualGeometry/GraphIntegration/CLodViewTables.h"
#include "Render/PreparedTablePublisher.h"
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "Render/ShaderAPI.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/PassRevision.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

struct ReyesSplitFrameData {
    uint32_t viewDepthTableIndex = 0xFFFFFFFFu;
    bool operator==(const ReyesSplitFrameData&) const = default;
};

struct ReyesSplitBindings {
    org::modules::ModulePipeline clearCountersPipeline;
    org::modules::ModulePipeline pipeline;
    org::modules::ModuleCommandSignature commandSignature;
    org::DeclaredViewToken visible, inputQueue, inputCounter, outputQueue, outputCounter, outputOverflow;
    org::DeclaredViewToken diceQueue, diceCounter, diceOverflow, tessConfigs, tessVertices, tessTriangles;
    org::DeclaredViewToken shadowClipmap, shadowDirty, telemetry;
    org::ResourceBindingToken indirectArgs;
    org::DeclaredViewToken replayQueue, replayCounter, replayOverflow;
    org::DeclaredTableLayout<CLodViewDepthSRVIndex> viewDepthLayout;
    uint32_t capacity = 0, maxPassCount = 0, phase = 0;
    bool hasShadowClipmap = false, hasShadowDirty = false;
    bool hasViewDepth = false, hasReplayQueue = false, hasReplayCounter = false, hasReplayOverflow = false;
    bool useAabbOcclusion = false;
};

class ReyesSplitPass final : public org::TypedRenderGraphPass<ReyesSplitPass,
    ReyesSplitFrameData, ReyesSplitBindings>, public org::IDynamicDeclaredResources {
public:
    ReyesSplitPass(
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
        bool enableViewDepthOcclusion = false,
        std::shared_ptr<org::Buffer> replaySplitQueueBuffer = nullptr,
        std::shared_ptr<org::Buffer> replaySplitQueueCounterBuffer = nullptr,
        std::shared_ptr<org::Buffer> replaySplitQueueOverflowBuffer = nullptr);

    ReyesSplitBindings Declare(org::PassBuilder& builder);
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
    ReyesSplitFrameData Prepare(const ReyesSplitBindings&, const org::PassPrepareContext& preparation) const;
    static void Record(const ReyesSplitBindings&, const ReyesSplitFrameData&, org::PassRecordContext&);

private:
    org::modules::PipelineRevisionSet m_pipelines;
    std::shared_ptr<org::Buffer> m_visibleClustersBuffer;
    std::shared_ptr<org::Buffer> m_inputSplitQueueBuffer;
    std::shared_ptr<org::Buffer> m_inputSplitQueueCounterBuffer;
    std::shared_ptr<org::Buffer> m_outputSplitQueueBuffer;
    std::shared_ptr<org::Buffer> m_outputSplitQueueCounterBuffer;
    std::shared_ptr<org::Buffer> m_outputSplitQueueOverflowBuffer;
    std::shared_ptr<org::Buffer> m_diceQueueBuffer;
    std::shared_ptr<org::Buffer> m_diceQueueCounterBuffer;
    std::shared_ptr<org::Buffer> m_diceQueueOverflowBuffer;
    std::shared_ptr<org::Buffer> m_indirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_tessTableConfigsBuffer;
    std::shared_ptr<org::Buffer> m_tessTableVerticesBuffer;
    std::shared_ptr<org::Buffer> m_tessTableTrianglesBuffer;
    std::shared_ptr<org::Buffer> m_shadowClipmapInfoBuffer;
    std::shared_ptr<org::PixelBuffer> m_shadowDirtyHierarchyTexture;
    std::shared_ptr<org::Buffer> m_telemetryBuffer;
    bool m_enableViewDepthOcclusion = false;
    // Linear-depth SRV per view for patch occlusion; it embeds descriptors, so
    // it is published during preparation from the frame's bindings. Phase 1
    // tests against history depth, as the phase-1 culling pass does.
    org::PreparedTablePublisher m_viewDepthPublisher{"CLod Reyes Split View Depth SRV Indices"};
    CLodDeclaredViewDepthTable m_viewDepthTable;
    bool m_declaredResourcesChanged = true;
    std::shared_ptr<org::Buffer> m_replaySplitQueueBuffer;
    std::shared_ptr<org::Buffer> m_replaySplitQueueCounterBuffer;
    std::shared_ptr<org::Buffer> m_replaySplitQueueOverflowBuffer;
    uint32_t m_maxSplitQueueEntries = 0u;
    uint32_t m_splitPassIndex = 0u;
    uint32_t m_maxSplitPassCount = 0u;
    uint32_t m_phaseIndex = 0u;
};
