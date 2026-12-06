#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <DirectXMath.h>

#include "Interfaces/IResourceProvider.h"
#include "Render/RenderGraph/RenderGraphExtension.h"

namespace org { class Buffer; }
namespace org { class PixelBuffer; }
namespace org { class RenderGraph; }
namespace org { class Resource; }
namespace org { struct IHostExecutionData; }
namespace org::modules { class IModuleHost; }
namespace org::modules { class IModulePipelineService; }

namespace oit {

// A view's depth range in view space: its near and far plane distances.
struct ViewDepthRange {
    float nearDepth = 0.0f;
    float farDepth = 0.0f;
};

// What the host gives the transparency module's AVBOIT extension.
struct OitAvboitOptions {
    // Required. The host's module services: the passes declare their pipelines and command signature through its
    // IModulePipelineService (required).
    org::modules::IModuleHost* host = nullptr;
    // The primary view's depth range for a pass's host data (an update context's hostData), which the adaptive depth slices
    // span. None, or no function, keeps the last range.
    std::function<std::optional<ViewDepthRange>(const org::IHostExecutionData*)> primaryViewDepthRange;
    // The render size the graph is built for. Read once, when the extension is made.
    std::function<DirectX::XMUINT2()> renderSize;
    // Whether this build composites transparency through AVBOIT (gathered each build; false emits no passes).
    std::function<bool()> enabled;
    // Where the transmittance integration and the shading phase run: after the opaque frame is lit and before the screen-space
    // passes that read the lit colour.
    org::ExternalInsertPoint tailInsertPoint;
    // Where the resolve composites the transparent layer into the host's HDR colour target.
    org::ExternalInsertPoint compositeInsertPoint;
    // Called once per resource the extension makes, for the host's diagnostics directory. Optional.
    std::function<void(const std::shared_ptr<org::Resource>&)> publishDiagnostic;
};

// The transparency module's AVBOIT extension ("Oit"): the AVBOIT resources, which it provides
// to the graph by oit::res names (OitResourceNames.h), and the screen-space passes around a geometry provider's transparent
// raster: setup and adaptive fit, then (after the provider's occupancy raster) the occupancy histogram, fit update, depth warp,
// occupancy remap and sparse clear, then (after the provider's capture raster) transmittance integration and the early depth,
// then (after the provider's shading raster) the resolve into the host's colour. The phases a provider places its raster
// passes in are OitAnchors.h's. The host makes a new instance for every graph build.
class OitAvboitExtension final : public org::IRenderGraphExtension, public org::IResourceProvider {
public:
    explicit OitAvboitExtension(OitAvboitOptions options);
    ~OitAvboitExtension() override;

    void PrepareForBuild(org::RenderGraph& rg) override;
    void GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses) override;
    std::shared_ptr<org::Resource> ProvideResource(org::ResourceIdentifier const& key) override;
    std::vector<org::ResourceIdentifier> GetSupportedKeys() override;

private:
    void InitializeResources();
    void TagResourceUsages();

    OitAvboitOptions m_options;
    org::modules::IModulePipelineService* m_pipelines = nullptr;
    DirectX::XMUINT2 m_renderSize{ 1u, 1u };

    std::shared_ptr<org::Buffer> m_configBuffer;
    std::shared_ptr<org::Buffer> m_occupancyHistogramBuffer;
    std::shared_ptr<org::Buffer> m_depthWarpLUTBuffer;
    std::shared_ptr<org::Buffer> m_fitStateBuffer;
    std::shared_ptr<org::Buffer> m_earlyDepthTileCommandsBuffer;
    std::shared_ptr<org::Buffer> m_earlyDepthTileCountBuffer;
    std::shared_ptr<org::PixelBuffer> m_occupancyTexture;
    std::shared_ptr<org::PixelBuffer> m_coverageTexture;
    std::shared_ptr<org::PixelBuffer> m_occupancySliceMaskTexture;
    std::shared_ptr<org::PixelBuffer> m_extinctionTexture;
    std::shared_ptr<org::PixelBuffer> m_chromaticExtinctionTexture;
    std::shared_ptr<org::PixelBuffer> m_integratedTransmittanceTexture;
    std::shared_ptr<org::PixelBuffer> m_zeroTransmittanceSliceTexture;
    std::shared_ptr<org::PixelBuffer> m_accumulationTexture;
    std::shared_ptr<org::PixelBuffer> m_normalizationTexture;
    std::shared_ptr<org::PixelBuffer> m_shadingExtinctionTexture;
    std::shared_ptr<org::PixelBuffer> m_earlyDepthTexture;
};

} // namespace oit
