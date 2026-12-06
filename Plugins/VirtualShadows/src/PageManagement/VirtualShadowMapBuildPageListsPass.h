#pragma once

#include <VSM/VsmServices.h>
#include <memory>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

namespace vsm {

struct VirtualShadowMapBuildPageListsBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken pageTable, pageMetadata, allocationCount;
    org::DeclaredViewToken freePages, reusablePages, header;
};

struct VirtualShadowMapBuildPageListsFrame {
    uint32_t maxPhysicalPages = 0;
    uint32_t pageTableResolution = 0;
};

class VirtualShadowMapBuildPageListsPass final : public org::TypedRenderGraphPass<VirtualShadowMapBuildPageListsPass,
    VirtualShadowMapBuildPageListsFrame, VirtualShadowMapBuildPageListsBindings> {
public:
    VirtualShadowMapBuildPageListsPass(
        vsm::Services services,
        std::shared_ptr<org::PixelBuffer> pageTableTexture,
        std::shared_ptr<org::Buffer> pageMetadataBuffer,
        std::shared_ptr<org::Buffer> allocationCountBuffer,
        std::shared_ptr<org::Buffer> freePhysicalPagesBuffer,
        std::shared_ptr<org::Buffer> reusablePhysicalPagesBuffer,
        std::shared_ptr<org::Buffer> pageListHeaderBuffer);

    VirtualShadowMapBuildPageListsBindings Declare(org::PassBuilder& builder);
    void Initialize();
    VirtualShadowMapBuildPageListsFrame Prepare(const VirtualShadowMapBuildPageListsBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const VirtualShadowMapBuildPageListsBindings&,
        const VirtualShadowMapBuildPageListsFrame&, org::PassRecordContext&);
    void ShutdownPass();

private:
    vsm::Services m_services;
    std::shared_ptr<org::PixelBuffer> m_pageTableTexture;
    std::shared_ptr<org::Buffer> m_pageMetadataBuffer;
    std::shared_ptr<org::Buffer> m_allocationCountBuffer;
    std::shared_ptr<org::Buffer> m_freePhysicalPagesBuffer;
    std::shared_ptr<org::Buffer> m_reusablePhysicalPagesBuffer;
    std::shared_ptr<org::Buffer> m_pageListHeaderBuffer;
};

} // namespace vsm
