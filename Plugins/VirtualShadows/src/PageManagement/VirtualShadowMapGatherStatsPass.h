#pragma once

#include <VSM/VsmServices.h>
#include <VSM/VsmTypes.h>
#include <memory>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

namespace vsm {

struct VirtualShadowMapGatherStatsBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken pageTable, allocationCount, allocationArgs, header, pageMetadata, clipmapInfo, stats;
    bool capturePreAllocateState = false;
};

struct VirtualShadowMapGatherStatsFrame {
    uint32_t pageTableResolution = 0;
    uint32_t activeSliceCount = 0; // the page table slices in use: the clipmaps' and the active local faces'
};

class VirtualShadowMapGatherStatsPass final : public org::TypedRenderGraphPass<VirtualShadowMapGatherStatsPass,
    VirtualShadowMapGatherStatsFrame, VirtualShadowMapGatherStatsBindings> {
public:
    VirtualShadowMapGatherStatsPass(
        vsm::Services services,
        // The VSM's state: the frame's active local light faces.
        std::shared_ptr<vsm::State> state,
        std::shared_ptr<org::PixelBuffer> pageTableTexture,
        std::shared_ptr<org::Buffer> allocationCountBuffer,
        std::shared_ptr<org::Buffer> allocationIndirectArgsBuffer,
        std::shared_ptr<org::Buffer> pageListHeaderBuffer,
        std::shared_ptr<org::Buffer> pageMetadataBuffer,
        std::shared_ptr<org::Buffer> clipmapInfoBuffer,
        std::shared_ptr<org::Buffer> statsBuffer,
        bool capturePreAllocateState);

    VirtualShadowMapGatherStatsBindings Declare(org::PassBuilder& builder);
    void Initialize();
    VirtualShadowMapGatherStatsFrame Prepare(const VirtualShadowMapGatherStatsBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const VirtualShadowMapGatherStatsBindings&,
        const VirtualShadowMapGatherStatsFrame&, org::PassRecordContext&);
    void ShutdownPass();

private:
    vsm::Services m_services;
    std::shared_ptr<vsm::State> m_state;
    std::shared_ptr<org::PixelBuffer> m_pageTableTexture;
    std::shared_ptr<org::Buffer> m_allocationCountBuffer;
    std::shared_ptr<org::Buffer> m_allocationIndirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_pageListHeaderBuffer;
    std::shared_ptr<org::Buffer> m_pageMetadataBuffer;
    std::shared_ptr<org::Buffer> m_clipmapInfoBuffer;
    std::shared_ptr<org::Buffer> m_statsBuffer;
    bool m_capturePreAllocateState = false;
};

} // namespace vsm
