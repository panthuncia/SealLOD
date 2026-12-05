#pragma once

#include <cstdint>
#include <memory>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/RecordHelpers.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodInstances.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

struct CLodVirtualShadowInvalidateMovedInstancesBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken inputs, inputCount, clipmapInfo;
    org::DeclaredViewToken pageTable, dirtyFlags, pageMetadata, pageViewInfo, stats;
};

struct CLodVirtualShadowInvalidateMovedInstancesFrame {
    uint32_t pageTableResolution = 0;
    uint32_t pendingInputCount = 0;
};

// The CLod writer's preparation pass: invalidates the shadow pages under the casters that moved since last frame (their previous
// and current bounds, from CLod's scene tables), and marks them in the moved-instance bitset CLod's shadow culling reads to draw
// them again. It runs after the VSM frees wrapped pages and before the VSM's own invalidation (vsm::IWriter::GatherPreparation).
class CLodVirtualShadowInvalidateMovedInstancesPass final : public org::TypedRenderGraphPass<CLodVirtualShadowInvalidateMovedInstancesPass,
    CLodVirtualShadowInvalidateMovedInstancesFrame, CLodVirtualShadowInvalidateMovedInstancesBindings> {
public:
    CLodVirtualShadowInvalidateMovedInstancesPass(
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
        std::shared_ptr<const clod::ICLodInstanceChanges> instanceChanges);

    CLodVirtualShadowInvalidateMovedInstancesBindings Declare(org::PassBuilder& builder);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    CLodVirtualShadowInvalidateMovedInstancesFrame Prepare(const CLodVirtualShadowInvalidateMovedInstancesBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const CLodVirtualShadowInvalidateMovedInstancesBindings&,
        const CLodVirtualShadowInvalidateMovedInstancesFrame&, org::PassRecordContext&);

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
    std::shared_ptr<const clod::ICLodInstanceChanges> m_instanceChanges;
    uint32_t m_pendingInputCount = 0u;
};
