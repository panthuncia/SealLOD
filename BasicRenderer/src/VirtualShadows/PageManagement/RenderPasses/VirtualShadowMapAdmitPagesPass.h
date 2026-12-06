#pragma once

#include <VSM/VsmServices.h>
#include <VSM/VsmTypes.h>
#include <functional>
#include <memory>
#include <vector>
#include <mutex>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "VirtualShadows/StreamingIntegration/VirtualShadowUpgradeService.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

struct VirtualShadowMapAdmitPagesBindings {
    org::modules::ModulePipeline admitPipeline, applyUpgradesPipeline;
    org::DeclaredViewToken pageTable, dirtyPageFlags, pageMetadata, clipmapInfo, compactShadowCameras, stats;
    std::vector<org::DeclaredViewToken> upgradeInputs;
};

struct VirtualShadowMapAdmitPagesFrame {
    struct Upgrade {
        uint32_t inputIndex = 0; // into VirtualShadowMapAdmitPagesBindings::upgradeInputs
        uint32_t inputCount = 0;
    };
    std::vector<Upgrade> upgrades;
    uint32_t pageTableResolution = 0;
    uint32_t activeSliceCount = 0; // the page table slices in use: the clipmaps' and the active local faces'
    // Read each frame, so the settings apply without rebuilding the graph.
    uint32_t normalBudget = 0;
    uint32_t upgradeBudget = 0;
    uint32_t upgradeCooldownFrames = 0;
};

class VirtualShadowMapAdmitPagesPass final : public org::TypedRenderGraphPass<VirtualShadowMapAdmitPagesPass,
    VirtualShadowMapAdmitPagesFrame, VirtualShadowMapAdmitPagesBindings> {
public:
    VirtualShadowMapAdmitPagesPass(
        vsm::Services services,
        // The VSM's state: the frame's active local light faces.
        std::shared_ptr<vsm::State> state,
        std::shared_ptr<org::PixelBuffer> pageTableTexture,
        std::shared_ptr<org::Buffer> dirtyPageFlagsBuffer,
        std::vector<std::shared_ptr<org::Buffer>> upgradeInputBuffers,
        std::shared_ptr<org::Buffer> pageMetadataBuffer,
        std::shared_ptr<org::Buffer> clipmapInfoBuffer,
        std::shared_ptr<org::Buffer> compactShadowCamerasBuffer,
        std::shared_ptr<org::Buffer> statsBuffer,
        VirtualShadowUpgradeQueue upgradeQueue);

    VirtualShadowMapAdmitPagesBindings Declare(org::PassBuilder& builder);
    VirtualShadowMapAdmitPagesFrame Prepare(const VirtualShadowMapAdmitPagesBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const VirtualShadowMapAdmitPagesBindings&,
        const VirtualShadowMapAdmitPagesFrame&, org::PassRecordContext&);

private:
    vsm::Services m_services;
    std::shared_ptr<vsm::State> m_state;
    std::shared_ptr<org::PixelBuffer> m_pageTableTexture;
    std::shared_ptr<org::Buffer> m_dirtyPageFlagsBuffer;
    std::vector<std::shared_ptr<org::Buffer>> m_upgradeInputBuffers;
    std::shared_ptr<org::Buffer> m_pageMetadataBuffer;
    std::shared_ptr<org::Buffer> m_clipmapInfoBuffer;
    std::shared_ptr<org::Buffer> m_compactShadowCamerasBuffer;
    std::shared_ptr<org::Buffer> m_statsBuffer;
    VirtualShadowUpgradeQueue m_upgradeQueue;
};
