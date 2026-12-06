#pragma once

#include <VSM/VsmServices.h>
#include <VSM/VsmTypes.h>
#include <memory>

#include <rhi.h>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

namespace vsm {

struct VirtualShadowMapClearDirtyBitsBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken pageTable;
    org::DeclaredViewToken dirtyFlags;
    org::DeclaredViewToken stats;
};

struct VirtualShadowMapClearDirtyBitsFrame {
    uint32_t pageTableResolution = 0;
    uint32_t activeSliceCount = 0; // the page table slices in use: the clipmaps' and the active local faces'
};

class VirtualShadowMapClearDirtyBitsPass final : public org::TypedRenderGraphPass<VirtualShadowMapClearDirtyBitsPass,
    VirtualShadowMapClearDirtyBitsFrame, VirtualShadowMapClearDirtyBitsBindings> {
public:
    VirtualShadowMapClearDirtyBitsPass(
        vsm::Services services,
        // The VSM's state: the frame's active local light faces.
        std::shared_ptr<vsm::State> state,
        std::shared_ptr<org::PixelBuffer> pageTableTexture,
        std::shared_ptr<org::Buffer> allocationRequestsBuffer,
        std::shared_ptr<org::Buffer> allocationCountBuffer,
        std::shared_ptr<org::Buffer> indirectArgsBuffer,
        std::shared_ptr<org::Buffer> dirtyFlagsBuffer,
        std::shared_ptr<org::Buffer> statsBuffer);

    VirtualShadowMapClearDirtyBitsBindings Declare(org::PassBuilder& builder);
    void Initialize();
    VirtualShadowMapClearDirtyBitsFrame Prepare(const VirtualShadowMapClearDirtyBitsBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const VirtualShadowMapClearDirtyBitsBindings&,
        const VirtualShadowMapClearDirtyBitsFrame&, org::PassRecordContext&);
    void ShutdownPass();

private:
    vsm::Services m_services;
    std::shared_ptr<vsm::State> m_state;
    std::shared_ptr<org::PixelBuffer> m_pageTableTexture;
    std::shared_ptr<org::Buffer> m_dirtyFlagsBuffer;
    std::shared_ptr<org::Buffer> m_statsBuffer;
};

} // namespace vsm
