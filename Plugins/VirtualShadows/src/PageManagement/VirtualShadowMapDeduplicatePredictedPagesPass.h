#pragma once

#include <VSM/VsmServices.h>
#include <memory>
#include <vector>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

namespace vsm {

struct VirtualShadowMapDeduplicatePredictedPagesBindings {
    org::modules::ModulePipeline clearStatePipeline, deduplicatePipeline;
    org::DeclaredViewToken rawPages, rawCount, scratch, pages, pageCount;
    org::DeclaredViewToken stats, pageTable, pageMetadata, dirtyFlags;
    uint32_t physicalPageCount = 0;
};

class VirtualShadowMapDeduplicatePredictedPagesPass final : public org::TypedRenderGraphPass<VirtualShadowMapDeduplicatePredictedPagesPass,
    org::EmptyPassFrameData, VirtualShadowMapDeduplicatePredictedPagesBindings> {
public:
    VirtualShadowMapDeduplicatePredictedPagesPass(
        vsm::Services services,
        std::shared_ptr<org::Buffer> predictiveRawPagesBuffer,
        std::shared_ptr<org::Buffer> predictiveRawPageCountBuffer,
        std::shared_ptr<org::Buffer> predictedScratchBitsetBuffer,
        std::shared_ptr<org::Buffer> predictedPagesBuffer,
        std::shared_ptr<org::Buffer> predictedPageCountBuffer,
        std::shared_ptr<org::Buffer> statsBuffer,
        std::shared_ptr<org::PixelBuffer> pageTableTexture,
        std::shared_ptr<org::Buffer> pageMetadataBuffer,
        std::shared_ptr<org::Buffer> dirtyFlagsBuffer,
        uint32_t physicalPageCount);

    VirtualShadowMapDeduplicatePredictedPagesBindings Declare(org::PassBuilder& builder);
    static void Record(const VirtualShadowMapDeduplicatePredictedPagesBindings&, org::PassRecordContext&);

private:
    vsm::Services m_services;

    std::shared_ptr<org::Buffer> m_predictiveRawPagesBuffer;
    std::shared_ptr<org::Buffer> m_predictiveRawPageCountBuffer;
    std::shared_ptr<org::Buffer> m_predictedScratchBitsetBuffer;
    std::shared_ptr<org::Buffer> m_predictedPagesBuffer;
    std::shared_ptr<org::Buffer> m_predictedPageCountBuffer;
    std::shared_ptr<org::Buffer> m_statsBuffer;
    std::shared_ptr<org::PixelBuffer> m_pageTableTexture;
    std::shared_ptr<org::Buffer> m_pageMetadataBuffer;
    std::shared_ptr<org::Buffer> m_dirtyFlagsBuffer;
    uint32_t m_physicalPageCount = 0u;
};

} // namespace vsm
