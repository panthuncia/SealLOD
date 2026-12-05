#pragma once

#include <memory>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "BasicRenderer/Scene/RendererComponents.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodInstances.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }
namespace org { class DynamicBuffer; }
class VirtualShadowInvalidationQueue;

struct VirtualShadowMapInvalidatePagesBindings {
    org::modules::ModulePipeline pipeline, boundsPipeline;
    org::DeclaredViewToken inputs, inputCount, clipmapInfo, bounds;
    org::DeclaredViewToken pageTable, dirtyFlags, pageMetadata, pageViewInfo, stats;
};
struct VirtualShadowMapInvalidatePagesFrame {
    uint32_t pageTableResolution = 0;
    uint32_t pendingInputCount = 0, pendingBoundsCount = 0;
    bool invalidateAllActiveClipmaps = false;
};

class VirtualShadowMapInvalidatePagesPass final : public org::TypedRenderGraphPass<VirtualShadowMapInvalidatePagesPass,
    VirtualShadowMapInvalidatePagesFrame, VirtualShadowMapInvalidatePagesBindings> {
public:
    VirtualShadowMapInvalidatePagesPass(
        std::shared_ptr<org::Buffer> invalidationInputsBuffer,
        std::shared_ptr<org::Buffer> invalidationCountBuffer,
        std::shared_ptr<org::Buffer> invalidatedInstancesBitsetBuffer,
        std::shared_ptr<org::Buffer> clipmapInfoBuffer,
        std::shared_ptr<org::PixelBuffer> pageTableTexture,
        std::shared_ptr<org::Buffer> dirtyPageFlagsBuffer,
        std::shared_ptr<org::Buffer> pageMetadataBuffer,
        std::shared_ptr<org::Buffer> directionalPageViewInfoBuffer,
        std::shared_ptr<org::Buffer> statsBuffer,
        // The host's moved shadow casters this frame (BasicRenderer: br::render::BrCLodInstanceChanges). Null: none.
        std::shared_ptr<const clod::ICLodInstanceChanges> instanceChanges,
        std::shared_ptr<VirtualShadowInvalidationQueue> extensionInvalidations = nullptr);

    VirtualShadowMapInvalidatePagesBindings Declare(org::PassBuilder& builder);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    VirtualShadowMapInvalidatePagesFrame Prepare(const VirtualShadowMapInvalidatePagesBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const VirtualShadowMapInvalidatePagesBindings&,
        const VirtualShadowMapInvalidatePagesFrame&, org::PassRecordContext&);

private:
    std::shared_ptr<org::Buffer> m_invalidationInputsBuffer;
    std::shared_ptr<org::Buffer> m_invalidationCountBuffer;
    std::shared_ptr<org::Buffer> m_invalidatedInstancesBitsetBuffer;
    std::shared_ptr<org::Buffer> m_clipmapInfoBuffer;
    std::shared_ptr<org::PixelBuffer> m_pageTableTexture;
    std::shared_ptr<org::Buffer> m_dirtyPageFlagsBuffer;
    std::shared_ptr<org::Buffer> m_pageMetadataBuffer;
    std::shared_ptr<org::Buffer> m_directionalPageViewInfoBuffer;
    std::shared_ptr<org::Buffer> m_statsBuffer;
    std::shared_ptr<org::DynamicBuffer> m_boundsInvalidationBuffer;
    std::shared_ptr<VirtualShadowInvalidationQueue> m_extensionInvalidations;
    uint32_t m_pendingInputCount = 0u;
    uint32_t m_pendingBoundsCount = 0u;
    bool m_invalidateAllActiveClipmaps = false;
    std::shared_ptr<const clod::ICLodInstanceChanges> m_instanceChanges;
};
