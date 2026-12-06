#pragma once

#include <VSM/VsmServices.h>
#include <memory>

#include <rhi.h>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

namespace vsm {

struct VirtualShadowMapAllocatePagesBindings {
    org::modules::ModulePipeline pipeline;
    org::modules::ModuleCommandSignature commandSignature;
    org::DeclaredViewToken requests, requestCount;
    org::ResourceBindingToken indirectArgs;
    org::DeclaredViewToken clipmapInfo, pageTable;
    org::DeclaredViewToken pageMetadata, dirtyFlags, freePages, reusablePages, header, stats;
};
struct VirtualShadowMapAllocatePagesFrame {
    uint32_t pageTableResolution = 0;
    uint32_t maxPhysicalPages = 0;
    uint32_t pageRenderBudget = 0; // Read each frame, so the setting applies without rebuilding the graph.
};

class VirtualShadowMapAllocatePagesPass final : public org::TypedRenderGraphPass<VirtualShadowMapAllocatePagesPass,
    VirtualShadowMapAllocatePagesFrame, VirtualShadowMapAllocatePagesBindings> {
public:
    VirtualShadowMapAllocatePagesPass(
        vsm::Services services,
        std::shared_ptr<org::Buffer> allocationRequestsBuffer,
        std::shared_ptr<org::Buffer> allocationCountBuffer,
        std::shared_ptr<org::Buffer> indirectArgsBuffer,
        std::shared_ptr<org::Buffer> clipmapInfoBuffer,
        std::shared_ptr<org::PixelBuffer> pageTableTexture,
        std::shared_ptr<org::Buffer> pageMetadataBuffer,
        std::shared_ptr<org::Buffer> dirtyPageFlagsBuffer,
        std::shared_ptr<org::Buffer> freePhysicalPagesBuffer,
        std::shared_ptr<org::Buffer> reusablePhysicalPagesBuffer,
        std::shared_ptr<org::Buffer> pageListHeaderBuffer,
        std::shared_ptr<org::Buffer> statsBuffer);

    VirtualShadowMapAllocatePagesBindings Declare(org::PassBuilder& builder);
    VirtualShadowMapAllocatePagesFrame Prepare(const VirtualShadowMapAllocatePagesBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const VirtualShadowMapAllocatePagesBindings&,
        const VirtualShadowMapAllocatePagesFrame&, org::PassRecordContext&);

private:
    vsm::Services m_services;
    std::shared_ptr<org::Buffer> m_allocationRequestsBuffer;
    std::shared_ptr<org::Buffer> m_allocationCountBuffer;
    std::shared_ptr<org::Buffer> m_indirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_clipmapInfoBuffer;
    std::shared_ptr<org::PixelBuffer> m_pageTableTexture;
    std::shared_ptr<org::Buffer> m_pageMetadataBuffer;
    std::shared_ptr<org::Buffer> m_dirtyPageFlagsBuffer;
    std::shared_ptr<org::Buffer> m_freePhysicalPagesBuffer;
    std::shared_ptr<org::Buffer> m_reusablePhysicalPagesBuffer;
    std::shared_ptr<org::Buffer> m_pageListHeaderBuffer;
    std::shared_ptr<org::Buffer> m_statsBuffer;
};

} // namespace vsm
