#pragma once

#include <VSM/VsmServices.h>
#include <array>
#include <memory>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

namespace vsm {

struct VirtualShadowMapExpandPredictedPagesBindings {
    org::modules::ModulePipeline stampContentGenerationPipeline, expandPipeline, resetCandidateCountPipeline;
    org::DeclaredViewToken candidates, candidateCount, rawPages, rawCount, clipmapInfo;
    org::DeclaredViewToken scratch, stats, pageTable, pageMetadata, pageViewInfo, writersIncomplete;
    uint32_t physicalPageCount = 0;
};

class VirtualShadowMapExpandPredictedPagesPass final : public org::TypedRenderGraphPass<VirtualShadowMapExpandPredictedPagesPass,
    org::EmptyPassFrameData, VirtualShadowMapExpandPredictedPagesBindings> {
public:
    VirtualShadowMapExpandPredictedPagesPass(
        vsm::Services services,
        std::shared_ptr<org::Buffer> predictiveCandidatesBuffer,
        std::shared_ptr<org::Buffer> predictiveCandidateCountBuffer,
        std::shared_ptr<org::Buffer> predictiveRawPagesBuffer,
        std::shared_ptr<org::Buffer> predictiveRawPageCountBuffer,
        std::shared_ptr<org::Buffer> clipmapInfoBuffer,
        std::shared_ptr<org::Buffer> scratchBitsetBuffer,
        std::shared_ptr<org::Buffer> statsBuffer,
        std::shared_ptr<org::PixelBuffer> pageTableTexture,
        std::shared_ptr<org::Buffer> pageMetadataBuffer,
        std::shared_ptr<org::Buffer> pageViewInfoBuffer,
        uint32_t physicalPageCount,
        // Nonzero when a writer could not draw everything this frame (Resources::writersIncomplete).
        std::shared_ptr<org::Buffer> writersIncompleteBuffer);

    VirtualShadowMapExpandPredictedPagesBindings Declare(org::PassBuilder& builder);
    static void Record(const VirtualShadowMapExpandPredictedPagesBindings&, org::PassRecordContext&);

private:
    vsm::Services m_services;
    std::shared_ptr<org::Buffer> m_predictiveCandidatesBuffer;
    std::shared_ptr<org::Buffer> m_predictiveCandidateCountBuffer;
    std::shared_ptr<org::Buffer> m_predictiveRawPagesBuffer;
    std::shared_ptr<org::Buffer> m_predictiveRawPageCountBuffer;
    std::shared_ptr<org::Buffer> m_clipmapInfoBuffer;
    std::shared_ptr<org::Buffer> m_scratchBitsetBuffer;
    std::shared_ptr<org::Buffer> m_statsBuffer;
    std::shared_ptr<org::PixelBuffer> m_pageTableTexture;
    std::shared_ptr<org::Buffer> m_pageMetadataBuffer;
    std::shared_ptr<org::Buffer> m_pageViewInfoBuffer;
    uint32_t m_physicalPageCount = 0u;
    std::shared_ptr<org::Buffer> m_writersIncompleteBuffer;
};

} // namespace vsm
