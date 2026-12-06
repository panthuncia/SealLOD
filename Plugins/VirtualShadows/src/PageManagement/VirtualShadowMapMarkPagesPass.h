#pragma once

#include <VSM/VsmServices.h>
#include <VSM/VsmTypes.h>
#include <VSM/VsmFrame.h>

#include <memory>
#include <optional>
#include <array>
#include <vector>

#include <rhi.h>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <VSM/VsmRootConstants.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

namespace vsm {

struct VirtualShadowMarkFrameData {
    uint32_t screenWidth = 0, screenHeight = 0;
    uint32_t activeClipmapCount = 0;
    uint32_t receiverSubpageMode = 0;
    uint32_t localFaceCount = 0;
    uint32_t sliceCount = 0;
};

struct VirtualShadowMapMarkPagesBindings {
    org::modules::ModulePipeline markPipeline, clearPipeline, clearUint2Pipeline;
    org::modules::ModuleCommandSignature commandSignature;
    org::DeclaredViewToken tileWork, tileCount;
    org::ResourceBindingToken indirectArgs;
    org::DeclaredViewToken clipmapData;
    org::DeclaredViewToken mask, list, count;
    std::optional<org::DeclaredViewToken> receiverMask;
};

class VirtualShadowMapMarkPagesPass final : public org::TypedRenderGraphPass<VirtualShadowMapMarkPagesPass,
    VirtualShadowMarkFrameData, VirtualShadowMapMarkPagesBindings> {
public:
    VirtualShadowMapMarkPagesPass(
        vsm::Services services,
        // The VSM's state: this pass publishes or reads its frame counters.
        std::shared_ptr<vsm::State> state,
        std::shared_ptr<org::Buffer> tileWorkBuffer,
        std::shared_ptr<org::Buffer> tileCountBuffer,
        std::shared_ptr<org::Buffer> indirectArgsBuffer,
        std::shared_ptr<org::Buffer> markClipmapDataBuffer,
        std::shared_ptr<org::Buffer> markedBlocksMaskBuffer,
        std::shared_ptr<org::Buffer> markedBlocksListBuffer,
        std::shared_ptr<org::Buffer> markedBlocksCountBuffer,
        std::shared_ptr<org::Buffer> receiverSubpageMaskBuffer,
        std::shared_ptr<const vsm::IFrameSource> frameSource);

    VirtualShadowMapMarkPagesBindings Declare(org::PassBuilder& builder);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    VirtualShadowMarkFrameData Prepare(const VirtualShadowMapMarkPagesBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const VirtualShadowMapMarkPagesBindings&,
        const VirtualShadowMarkFrameData&, org::PassRecordContext&);

private:
    vsm::Services m_services;
    std::shared_ptr<vsm::State> m_state;

    std::shared_ptr<const vsm::IFrameSource> m_frameSource;
    std::shared_ptr<org::Buffer> m_tileWorkBuffer;
    std::shared_ptr<org::Buffer> m_tileCountBuffer;
    std::shared_ptr<org::Buffer> m_indirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_markClipmapDataBuffer;
    std::shared_ptr<org::Buffer> m_markedBlocksMaskBuffer;
    std::shared_ptr<org::Buffer> m_markedBlocksListBuffer;
    std::shared_ptr<org::Buffer> m_markedBlocksCountBuffer;
    std::shared_ptr<org::Buffer> m_receiverSubpageMaskBuffer;
    uint32_t m_activeClipmapCount = 0u;
    uint32_t m_receiverSubpageMode = 0u;
};

} // namespace vsm
