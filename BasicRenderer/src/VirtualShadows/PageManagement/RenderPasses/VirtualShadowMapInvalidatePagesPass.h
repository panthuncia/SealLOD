#pragma once

#include <VSM/VsmServices.h>
#include <VSM/VsmTypes.h>
#include <memory>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }
namespace org { class DynamicBuffer; }
namespace vsm { class InvalidationQueue; }

struct VirtualShadowMapInvalidatePagesBindings {
    org::modules::ModulePipeline boundsPipeline;
    org::DeclaredViewToken clipmapInfo, bounds;
    org::DeclaredViewToken pageTable, dirtyFlags, pageMetadata, pageViewInfo, stats;
};
struct VirtualShadowMapInvalidatePagesFrame {
    uint32_t pageTableResolution = 0;
    uint32_t pendingBoundsCount = 0;
    bool invalidateAllActiveClipmaps = false;
    uint32_t activeLocalFaceCount = 0;
};

class VirtualShadowMapInvalidatePagesPass final : public org::TypedRenderGraphPass<VirtualShadowMapInvalidatePagesPass,
    VirtualShadowMapInvalidatePagesFrame, VirtualShadowMapInvalidatePagesBindings> {
public:
    VirtualShadowMapInvalidatePagesPass(
        vsm::Services services,
        // The VSM's state: this pass publishes or reads its frame counters.
        std::shared_ptr<vsm::State> state,
        std::shared_ptr<org::Buffer> clipmapInfoBuffer,
        std::shared_ptr<org::PixelBuffer> pageTableTexture,
        std::shared_ptr<org::Buffer> dirtyPageFlagsBuffer,
        std::shared_ptr<org::Buffer> pageMetadataBuffer,
        std::shared_ptr<org::Buffer> directionalPageViewInfoBuffer,
        std::shared_ptr<org::Buffer> statsBuffer,
        // The writers' invalidations (bounds a writer's casters moved within, or "everything"). Null: none.
        std::shared_ptr<vsm::InvalidationQueue> extensionInvalidations = nullptr);

    VirtualShadowMapInvalidatePagesBindings Declare(org::PassBuilder& builder);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    VirtualShadowMapInvalidatePagesFrame Prepare(const VirtualShadowMapInvalidatePagesBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const VirtualShadowMapInvalidatePagesBindings&,
        const VirtualShadowMapInvalidatePagesFrame&, org::PassRecordContext&);

private:
    vsm::Services m_services;
    std::shared_ptr<vsm::State> m_state;
    std::shared_ptr<org::Buffer> m_clipmapInfoBuffer;
    std::shared_ptr<org::PixelBuffer> m_pageTableTexture;
    std::shared_ptr<org::Buffer> m_dirtyPageFlagsBuffer;
    std::shared_ptr<org::Buffer> m_pageMetadataBuffer;
    std::shared_ptr<org::Buffer> m_directionalPageViewInfoBuffer;
    std::shared_ptr<org::Buffer> m_statsBuffer;
    std::shared_ptr<org::DynamicBuffer> m_boundsInvalidationBuffer;
    std::shared_ptr<vsm::InvalidationQueue> m_extensionInvalidations;
    uint32_t m_pendingBoundsCount = 0u;
    bool m_invalidateAllActiveClipmaps = false;
};
