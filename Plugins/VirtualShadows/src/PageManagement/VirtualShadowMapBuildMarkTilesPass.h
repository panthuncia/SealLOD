#pragma once

#include <VSM/VsmServices.h>
#include <VSM/VsmFrame.h>

#include <memory>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }

namespace vsm {

struct VirtualShadowMapBuildMarkTilesBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken tileWork;
    org::DeclaredViewToken tileCount;
};
struct VirtualShadowMapBuildMarkTilesFrame {
    uint32_t screenWidth = 0;
    uint32_t screenHeight = 0;
};

class VirtualShadowMapBuildMarkTilesPass final : public org::TypedRenderGraphPass<VirtualShadowMapBuildMarkTilesPass,
    VirtualShadowMapBuildMarkTilesFrame, VirtualShadowMapBuildMarkTilesBindings> {
public:
    VirtualShadowMapBuildMarkTilesPass(
        vsm::Services services,
        std::shared_ptr<org::Buffer> tileWorkBuffer,
        std::shared_ptr<org::Buffer> tileCountBuffer,
        std::shared_ptr<const vsm::IFrameSource> frameSource);

    VirtualShadowMapBuildMarkTilesBindings Declare(org::PassBuilder& builder);
    void Initialize();
    void Update(const org::UpdateExecutionContext& executionContext) override;
    VirtualShadowMapBuildMarkTilesFrame Prepare(const VirtualShadowMapBuildMarkTilesBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const VirtualShadowMapBuildMarkTilesBindings&,
        const VirtualShadowMapBuildMarkTilesFrame&, org::PassRecordContext&);
    void ShutdownPass();

private:
    vsm::Services m_services;
    std::shared_ptr<org::Buffer> m_tileWorkBuffer;
    std::shared_ptr<org::Buffer> m_tileCountBuffer;
    std::shared_ptr<const vsm::IFrameSource> m_frameSource;
};

} // namespace vsm
