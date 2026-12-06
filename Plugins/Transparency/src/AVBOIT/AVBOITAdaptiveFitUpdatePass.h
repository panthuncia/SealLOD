#pragma once

#include <memory>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>

namespace org { class Buffer; }

struct AVBOITAdaptiveFitUpdateBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken config, histogram, state;
};
struct AVBOITAdaptiveFitUpdateFrame {
    uint32_t groupsX = 0, groupsY = 1;
};
class AVBOITAdaptiveFitUpdatePass final : public org::TypedRenderGraphPass<AVBOITAdaptiveFitUpdatePass, AVBOITAdaptiveFitUpdateFrame, AVBOITAdaptiveFitUpdateBindings> {
public:
    AVBOITAdaptiveFitUpdatePass(
        org::modules::IModulePipelineService& pipelines,
        std::shared_ptr<org::Buffer> configBuffer,
        std::shared_ptr<org::Buffer> occupancyHistogramBuffer,
        std::shared_ptr<org::Buffer> fitStateBuffer);

    AVBOITAdaptiveFitUpdateBindings Declare(org::PassBuilder& builder);
    AVBOITAdaptiveFitUpdateFrame Prepare(const AVBOITAdaptiveFitUpdateBindings&, const org::PassPrepareContext&) const;
    static void Record(const AVBOITAdaptiveFitUpdateBindings&, const AVBOITAdaptiveFitUpdateFrame&, org::PassRecordContext&);

private:
    org::modules::IModulePipelineService& m_pipelines;
    std::shared_ptr<org::Buffer> m_configBuffer;
    std::shared_ptr<org::Buffer> m_occupancyHistogramBuffer;
    std::shared_ptr<org::Buffer> m_fitStateBuffer;
};
