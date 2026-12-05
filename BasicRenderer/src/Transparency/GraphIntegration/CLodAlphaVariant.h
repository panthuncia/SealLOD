#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "Render/RenderGraph/RenderGraphExtension.h"
#include "VirtualGeometry/GraphIntegration/CLodManifest.h"
#include "VirtualGeometry/GraphIntegration/CLodRasterPipeline.h"
namespace org { class RenderGraph; }

namespace org { class Buffer; }
namespace org { class PixelBuffer; }
namespace org { class ResourceGroup; }
struct CLodVariantTraits;
struct RenderPhase;

// The CLod transparency extension (the future clod-transparency module, "CLodAlpha"): its own single-pass CLod culling and
// raster pipeline for alpha-blended geometry, resolved either through deep visibility (a per-pixel linked list) or through
// AVBOIT. It places its passes against the CLod core extension's and the renderer's anchors. The renderer makes a new
// instance for every graph build.
class CLodAlphaVariant final : public org::IRenderGraphExtension, private ICLodPipelineVariant {
public:
    CLodAlphaVariant(uint32_t maxVisibleClusters, CLodExtensionOptions options);
    ~CLodAlphaVariant() override;

    // CLod as a module (CLodManifestRole::Alpha): its optional CLodIn imports.
    const org::ModuleManifest* GetManifest() const override
    {
        static const org::ModuleManifest manifest = clod::MakeCLodManifest(clod::CLodManifestRole::Alpha);
        return &manifest;
    }
    void GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses) override;

    const CLodRasterPipeline& Pipeline() const { return m_pipeline; }

private:
    // ICLodPipelineVariant.
    void AppendSinglePassPasses(
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        const RenderPhase& renderPhase,
        bool useAVBOIT,
        bool useReyesForThisVariant,
        bool disableReyesTessellation,
        std::vector<org::ExternalPassDesc>& outPasses) override;

    void InitializeDeepVisibilityResources();
    void InitializeAVBOITResources();
    void TagResourceUsages();
    void AppendSinglePassResolveTail(
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        const RenderPhase& renderPhase,
        bool useAVBOIT,
        bool disableReyesTessellation,
        std::vector<org::ExternalPassDesc>& outPasses);

    CLodRasterPipeline m_pipeline;

    std::shared_ptr<org::Buffer> m_deepVisibilityNodesBuffer;
    std::shared_ptr<org::Buffer> m_deepVisibilityCounterBuffer;
    std::shared_ptr<org::Buffer> m_deepVisibilityOverflowCounterBuffer;
    std::shared_ptr<org::Buffer> m_deepVisibilityStatsBuffer;
    std::shared_ptr<org::Buffer> m_AVBOITConfigBuffer;
    std::shared_ptr<org::Buffer> m_AVBOITOccupancyHistogramBuffer;
    std::shared_ptr<org::Buffer> m_AVBOITDepthWarpLUTBuffer;
    std::shared_ptr<org::Buffer> m_AVBOITFitStateBuffer;
    std::shared_ptr<org::Buffer> m_AVBOITEarlyDepthTileCommandsBuffer;
    std::shared_ptr<org::Buffer> m_AVBOITEarlyDepthTileCountBuffer;
    std::shared_ptr<org::PixelBuffer> m_AVBOITOccupancyTexture;
    std::shared_ptr<org::PixelBuffer> m_AVBOITCoverageTexture;
    std::shared_ptr<org::PixelBuffer> m_AVBOITOccupancySliceMaskTexture;
    std::shared_ptr<org::PixelBuffer> m_AVBOITExtinctionTexture;
    std::shared_ptr<org::PixelBuffer> m_AVBOITChromaticExtinctionTexture;
    std::shared_ptr<org::PixelBuffer> m_AVBOITIntegratedTransmittanceTexture;
    std::shared_ptr<org::PixelBuffer> m_AVBOITZeroTransmittanceSliceTexture;
    std::shared_ptr<org::PixelBuffer> m_AVBOITAccumulationTexture;
    std::shared_ptr<org::PixelBuffer> m_AVBOITNormalizationTexture;
    std::shared_ptr<org::PixelBuffer> m_AVBOITShadingExtinctionTexture;
    std::shared_ptr<org::PixelBuffer> m_AVBOITEarlyDepthTexture;
};
