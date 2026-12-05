#pragma once

#include <array>
#include <memory>
#include <vector>

#include <rhi.h>

#include "Interfaces/IDynamicDeclaredResources.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "VirtualGeometry/GraphIntegration/CLodViewTables.h"
#include "Render/PreparedTablePublisher.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/PassRevision.h>
#include "Resources/PixelBuffer.h"
#include <ORGModuleServices/Modules/ModulePipelineService.h>

namespace org { class Buffer; }
namespace org { class ResourceGroup; }

struct VoxelRasterBindings {
    org::modules::ModulePipeline buildArgs;
    // Rigid then skinned, without and with telemetry.
    std::array<org::modules::ModulePipeline, 2> raster, telemetryRaster;
    org::modules::ModuleCommandSignature commandSignature;
    org::DeclaredViewToken visible, transforms, telemetry;
    std::array<org::DeclaredViewToken, 2> workRecords, workCounters, indirectArgs;
    org::DeclaredViewToken pageTable, clipmapInfo, physicalPages, dynamicPages;
    CLodViewRasterDeclaration viewRasterInfoLayout;
    uint32_t voxelWorkCapacity = 0;
    bool hasTelemetry = false, virtualShadow = false;
};
struct VoxelRasterFrame {
    uint32_t viewRasterInfoTable = 0;
    uint32_t pageTableResolution = 0, virtualResolution = 0;
    bool telemetry = false;
    bool operator==(const VoxelRasterFrame&) const = default;
};

class VoxelSoftwareRasterizationPass
    : public org::TypedRenderGraphPass<VoxelSoftwareRasterizationPass, VoxelRasterFrame, VoxelRasterBindings>,
      public org::IDynamicDeclaredResources {
public:
    VoxelSoftwareRasterizationPass(
        std::shared_ptr<org::Buffer> visibleClustersBuffer,
        std::shared_ptr<org::Buffer> visibleClusterTransformIndicesBuffer,
        std::shared_ptr<org::Buffer> rigidVoxelWorkRecordsBuffer,
        std::shared_ptr<org::Buffer> rigidVoxelWorkCounterBuffer,
        std::shared_ptr<org::Buffer> skinnedVoxelWorkRecordsBuffer,
        std::shared_ptr<org::Buffer> skinnedVoxelWorkCounterBuffer,
        std::shared_ptr<org::Buffer> rigidVoxelIndirectArgsBuffer,
        std::shared_ptr<org::Buffer> skinnedVoxelIndirectArgsBuffer,
        std::shared_ptr<org::Buffer> telemetryBuffer,
        CLodRasterOutputKind outputKind,
        std::shared_ptr<org::PixelBuffer> virtualShadowPageTableTexture,
        std::shared_ptr<org::PixelBuffer> virtualShadowPhysicalPagesTexture,
        std::shared_ptr<org::PixelBuffer> virtualShadowDynamicPagesTexture,
        std::shared_ptr<org::Buffer> virtualShadowClipmapInfoBuffer,
        std::shared_ptr<org::ResourceGroup> slabResourceGroup,
        uint32_t voxelWorkCapacity);
    ~VoxelSoftwareRasterizationPass() override;

    VoxelRasterBindings Declare(org::PassBuilder& builder);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    bool DeclaredResourcesChanged() const override;
    // Kept recordings (M6 step 8): the telemetry and virtual shadow settings, taken before Update
    // (RenderGraphPass::TakeFrameValues) and read by Prepare; Revision names them, the pipelines and the view rows Update
    // took.
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override;
    void Revision(std::vector<uint64_t>& out) const;
    VoxelRasterFrame Prepare(const VoxelRasterBindings&, const org::PassPrepareContext& preparation) const;
    static void Record(const VoxelRasterBindings& bindings, const VoxelRasterFrame& frame,
        org::PassRecordContext& context);

private:
    std::shared_ptr<org::Buffer> m_visibleClustersBuffer;
    std::shared_ptr<org::Buffer> m_visibleClusterTransformIndicesBuffer;
    std::array<std::shared_ptr<org::Buffer>, 2> m_voxelWorkRecordsBuffers;
    std::array<std::shared_ptr<org::Buffer>, 2> m_voxelWorkCounterBuffers;
    std::array<std::shared_ptr<org::Buffer>, 2> m_voxelIndirectArgsBuffers;
    std::shared_ptr<org::Buffer> m_telemetryBuffer;
    // The per-view table the shader reads; it embeds the visibility UAVs, so
    // it is published during preparation from the frame's bindings.
    org::PreparedTablePublisher m_viewRasterInfoPublisher{"CLod Voxel Raster View Raster Info"};
    CLodDeclaredViewRasterTable m_viewRasterInfoTable;
    std::shared_ptr<org::PixelBuffer> m_virtualShadowPageTableTexture;
    std::shared_ptr<org::PixelBuffer> m_virtualShadowPhysicalPagesTexture;
    std::shared_ptr<org::PixelBuffer> m_virtualShadowDynamicPagesTexture;
    std::shared_ptr<org::Buffer> m_virtualShadowClipmapInfoBuffer;
    std::shared_ptr<org::ResourceGroup> m_slabResourceGroup;
    CLodRasterOutputKind m_outputKind = CLodRasterOutputKind::VisibilityBuffer;
    uint32_t m_voxelWorkCapacity = 0u;
    bool m_declaredResourcesChanged = true;
    org::modules::PipelineRevisionSet m_pipelines;
    VoxelRasterFrame m_taken{};
};
