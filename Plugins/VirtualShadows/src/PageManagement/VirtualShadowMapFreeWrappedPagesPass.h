#pragma once

#include <VSM/VsmServices.h>
#include <memory>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

namespace vsm {

struct VirtualShadowMapFreeWrappedPagesBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken pageTable, pageMetadata, clipmapInfo, stats;
};

struct VirtualShadowMapFreeWrappedPagesFrame {
    uint32_t pageTableResolution = 0;
    uint32_t maxPhysicalPages = 0;
};

class VirtualShadowMapFreeWrappedPagesPass final : public org::TypedRenderGraphPass<VirtualShadowMapFreeWrappedPagesPass,
    VirtualShadowMapFreeWrappedPagesFrame, VirtualShadowMapFreeWrappedPagesBindings> {
public:
    VirtualShadowMapFreeWrappedPagesPass(
        vsm::Services services,
        std::shared_ptr<org::PixelBuffer> pageTableTexture,
        std::shared_ptr<org::Buffer> pageMetadataBuffer,
        std::shared_ptr<org::Buffer> clipmapInfoBuffer,
        std::shared_ptr<org::Buffer> statsBuffer);

    VirtualShadowMapFreeWrappedPagesBindings Declare(org::PassBuilder& builder);
    void Initialize();
    VirtualShadowMapFreeWrappedPagesFrame Prepare(const VirtualShadowMapFreeWrappedPagesBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const VirtualShadowMapFreeWrappedPagesBindings&,
        const VirtualShadowMapFreeWrappedPagesFrame&, org::PassRecordContext&);
    void ShutdownPass();

private:
    vsm::Services m_services;
    std::shared_ptr<org::PixelBuffer> m_pageTableTexture;
    std::shared_ptr<org::Buffer> m_pageMetadataBuffer;
    std::shared_ptr<org::Buffer> m_clipmapInfoBuffer;
    std::shared_ptr<org::Buffer> m_statsBuffer;
};

} // namespace vsm
