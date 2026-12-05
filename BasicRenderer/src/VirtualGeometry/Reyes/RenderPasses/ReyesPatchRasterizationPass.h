#pragma once

#include <memory>
#include <vector>

#include <rhi.h>

#include "Interfaces/IDynamicDeclaredResources.h"
#include "Render/DeclaredTableLayout.h"
#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "VirtualGeometry/GraphIntegration/CLodViewTables.h"
#include "Render/PreparedTablePublisher.h"
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/PassRevision.h>
#include "Resources/PixelBuffer.h"

namespace org { class Buffer; }
namespace org { class ResourceGroup; }
struct UpdateContext;

struct ReyesPatchRasterBindings {
    org::modules::ModulePipeline pipeline;
    org::modules::ModuleCommandSignature commandSignature;
    org::DeclaredViewToken visible, transforms, diceQueue, diceCounter, work, workCounter;
    org::DeclaredViewToken tessConfigs, tessVertices, tessTriangles;
    org::ResourceBindingToken indirectArgs;
    org::DeclaredViewToken telemetry;
    CLodViewRasterDeclaration viewRasterInfoTable;
    uint32_t phase = 0, patchIndexBase = 0;
    bool enabled = false;
};

struct ReyesPatchRasterFrame {
    uint32_t viewRasterInfoTableIndex = 0xFFFFFFFFu;
    bool operator==(const ReyesPatchRasterFrame&) const = default;
};

class ReyesPatchRasterizationPass final : public org::TypedRenderGraphPass<ReyesPatchRasterizationPass,
    ReyesPatchRasterFrame, ReyesPatchRasterBindings>, public org::IDynamicDeclaredResources {
public:
    ReyesPatchRasterizationPass(
        std::shared_ptr<org::Buffer> visibleClustersBuffer,
        std::shared_ptr<org::Buffer> visibleClusterTransformIndicesBuffer,
        std::shared_ptr<org::Buffer> diceQueueBuffer,
        std::shared_ptr<org::Buffer> diceQueueCounterBuffer,
        std::shared_ptr<org::Buffer> rasterWorkBuffer,
        std::shared_ptr<org::Buffer> rasterWorkCounterBuffer,
        std::shared_ptr<org::Buffer> tessTableConfigsBuffer,
        std::shared_ptr<org::Buffer> tessTableVerticesBuffer,
        std::shared_ptr<org::Buffer> tessTableTrianglesBuffer,
        std::shared_ptr<org::Buffer> indirectArgsBuffer,
        std::shared_ptr<org::Buffer> telemetryBuffer,
        std::shared_ptr<org::ResourceGroup> slabResourceGroup,
        uint32_t maxDiceQueueEntries,
        uint32_t phaseIndex,
        uint32_t patchVisibilityIndexBase);

    ReyesPatchRasterBindings Declare(org::PassBuilder& builder);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    bool DeclaredResourcesChanged() const override;
    // Kept recordings (M6 step 8): beyond its bindings and pipeline, Record bakes the index of the view table Prepare
    // publishes, whose rows follow the views Update took.
    void Revision(std::vector<uint64_t>& out) const;
    ReyesPatchRasterFrame Prepare(const ReyesPatchRasterBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const ReyesPatchRasterBindings& bindings, const ReyesPatchRasterFrame& frame,
        org::PassRecordContext& recording);

private:
    std::shared_ptr<org::Buffer> m_visibleClustersBuffer;
    std::shared_ptr<org::Buffer> m_visibleClusterTransformIndicesBuffer;
    std::shared_ptr<org::Buffer> m_diceQueueBuffer;
    std::shared_ptr<org::Buffer> m_diceQueueCounterBuffer;
    std::shared_ptr<org::Buffer> m_rasterWorkBuffer;
    std::shared_ptr<org::Buffer> m_rasterWorkCounterBuffer;
    std::shared_ptr<org::Buffer> m_tessTableConfigsBuffer;
    std::shared_ptr<org::Buffer> m_tessTableVerticesBuffer;
    std::shared_ptr<org::Buffer> m_tessTableTrianglesBuffer;
    org::PreparedTablePublisher m_viewRasterInfoPublisher{"CLod Reyes Patch Raster View Raster Info"};
    std::shared_ptr<org::Buffer> m_indirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_telemetryBuffer;
    std::shared_ptr<org::ResourceGroup> m_slabResourceGroup;
    uint32_t m_maxDiceQueueEntries = 0u;
    uint32_t m_phaseIndex = 0u;
    uint32_t m_patchVisibilityIndexBase = 0u;
    struct ViewInput {
        uint32_t cameraIndex = 0;
        std::shared_ptr<org::PixelBuffer> visibility;
        bool operator==(const ViewInput&) const = default;
    };
    std::vector<ViewInput> m_viewInputs;
    std::vector<CLodViewRasterInfo> m_viewRasterInfos;
    std::vector<uint32_t> ViewInputCameras() const;
    // Takes this frame's views; returns whether what the pass declares changed.
    bool UpdateViews(const UpdateContext& context);
    bool m_declaredResourcesChanged = true;
    org::modules::PipelineRevisionSet m_pipelines;
};
