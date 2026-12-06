#pragma once

#include <memory>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>

namespace org { class Buffer; }

struct AVBOITAdaptiveFitBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken config, state;
};
struct AVBOITAdaptiveFitFrame {
    uint32_t groupsX = 0, groupsY = 1;
};

class AVBOITAdaptiveFitPass final : public org::TypedRenderGraphPass<AVBOITAdaptiveFitPass,
    AVBOITAdaptiveFitFrame, AVBOITAdaptiveFitBindings> {
public:
    AVBOITAdaptiveFitPass(
        org::modules::IModulePipelineService& pipelines,
        std::shared_ptr<org::Buffer> configBuffer,
        std::shared_ptr<org::Buffer> fitStateBuffer);

    AVBOITAdaptiveFitBindings Declare(org::PassBuilder& builder);
    AVBOITAdaptiveFitFrame Prepare(const AVBOITAdaptiveFitBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const AVBOITAdaptiveFitBindings&, const AVBOITAdaptiveFitFrame&, org::PassRecordContext&);

private:
    org::modules::IModulePipelineService& m_pipelines;
    std::shared_ptr<org::Buffer> m_configBuffer;
    std::shared_ptr<org::Buffer> m_fitStateBuffer;
};
