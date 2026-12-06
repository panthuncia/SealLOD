#pragma once

#include <functional>
#include <memory>
#include <optional>

#include <OIT/OitAvboitExtension.h>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <OIT/OitAvboitTypes.h>
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <array>
#include <vector>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

struct AVBOITSetupFrameData {
    std::vector<rhi::ClearValue> targetClears;
};

struct AVBOITSetupBindings {
    struct Clear {
        std::vector<org::DeclaredViewToken> shaderViews, cpuViews;
    };
    std::vector<Clear> clears;
    std::vector<org::DeclaredViewToken> targets;
    org::DeclaredViewToken depthWarp, scalarExtinction, chromaticExtinction;
    org::DeclaredViewToken integratedTransmittance, shadingTransmittance;
};

class AVBOITSetupPass final : public org::TypedRenderGraphPass<AVBOITSetupPass,
    AVBOITSetupFrameData, AVBOITSetupBindings> {
public:
    AVBOITSetupPass(
        std::function<std::optional<oit::ViewDepthRange>(const org::IHostExecutionData*)> primaryViewDepthRange,
        std::shared_ptr<org::Buffer> configBuffer,
        std::shared_ptr<org::Buffer> fitStateBuffer,
        std::shared_ptr<org::Buffer> depthWarpLUTBuffer,
        std::shared_ptr<org::PixelBuffer> occupancyTexture,
        std::shared_ptr<org::PixelBuffer> coverageTexture,
        std::shared_ptr<org::PixelBuffer> occupancySliceMaskTexture,
        std::shared_ptr<org::PixelBuffer> scalarExtinctionTexture,
        std::shared_ptr<org::PixelBuffer> chromaticExtinctionTexture,
        std::shared_ptr<org::PixelBuffer> integratedTransmittanceTexture,
        std::shared_ptr<org::PixelBuffer> zeroTransmittanceSliceTexture,
        std::shared_ptr<org::PixelBuffer> accumulationTexture,
        std::shared_ptr<org::PixelBuffer> normalizationTexture,
        std::shared_ptr<org::PixelBuffer> shadingExtinctionTexture);

    AVBOITSetupBindings Declare(org::PassBuilder& builder);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    AVBOITSetupFrameData Prepare(const AVBOITSetupBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const AVBOITSetupBindings&, const AVBOITSetupFrameData&, org::PassRecordContext&);

private:
    std::function<std::optional<oit::ViewDepthRange>(const org::IHostExecutionData*)> m_primaryViewDepthRange;
    std::shared_ptr<org::Buffer> m_configBuffer;
    std::shared_ptr<org::Buffer> m_fitStateBuffer;
    std::shared_ptr<org::Buffer> m_depthWarpLUTBuffer;
    std::shared_ptr<org::PixelBuffer> m_occupancyTexture;
    std::shared_ptr<org::PixelBuffer> m_coverageTexture;
    std::shared_ptr<org::PixelBuffer> m_occupancySliceMaskTexture;
    std::shared_ptr<org::PixelBuffer> m_scalarExtinctionTexture;
    std::shared_ptr<org::PixelBuffer> m_chromaticExtinctionTexture;
    std::shared_ptr<org::PixelBuffer> m_integratedTransmittanceTexture;
    std::shared_ptr<org::PixelBuffer> m_zeroTransmittanceSliceTexture;
    std::shared_ptr<org::PixelBuffer> m_accumulationTexture;
    std::shared_ptr<org::PixelBuffer> m_normalizationTexture;
    std::shared_ptr<org::PixelBuffer> m_shadingExtinctionTexture;
    CLodAVBOITConfig m_config{};
    bool m_fitStateInitialized = false;
};
