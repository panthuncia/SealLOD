#pragma once

#include <memory>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

struct AVBOITEarlyDepthFrameData {
    rhi::ClearValue clear{};
    uint32_t width = 0, height = 0, maximumCount = 0;
};

struct AVBOITEarlyDepthBindings {
    org::modules::ModulePipeline pipeline;
    org::modules::ModuleCommandSignature signature;
    org::DeclaredViewToken config;
    org::ResourceBindingToken arguments, count;
    org::DeclaredViewToken depth;
};

class AVBOITEarlyDepthPass final : public org::TypedRenderGraphPass<AVBOITEarlyDepthPass,
    AVBOITEarlyDepthFrameData, AVBOITEarlyDepthBindings> {
public:
    AVBOITEarlyDepthPass(
        org::modules::IModulePipelineService& pipelines,
        std::shared_ptr<org::Buffer> configBuffer,
        std::shared_ptr<org::Buffer> tileCommandsBuffer,
        std::shared_ptr<org::Buffer> tileCountBuffer,
        std::shared_ptr<org::PixelBuffer> earlyDepthTexture);

    AVBOITEarlyDepthBindings Declare(org::PassBuilder& builder);
    AVBOITEarlyDepthFrameData Prepare(const AVBOITEarlyDepthBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const AVBOITEarlyDepthBindings&,
        const AVBOITEarlyDepthFrameData&, org::PassRecordContext&);

private:
    org::modules::IModulePipelineService& m_pipelines;
    std::shared_ptr<org::Buffer> m_configBuffer;
    std::shared_ptr<org::Buffer> m_tileCommandsBuffer;
    std::shared_ptr<org::Buffer> m_tileCountBuffer;
    std::shared_ptr<org::PixelBuffer> m_earlyDepthTexture;
};
