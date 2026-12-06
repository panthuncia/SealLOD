#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "Render/RenderGraph/RenderGraphExtension.h"
#include "VirtualGeometry/GraphIntegration/CLodManifest.h"
#include "VirtualGeometry/GraphIntegration/CLodRasterPipeline.h"
namespace org { class RenderGraph; }

namespace org { class Buffer; }
namespace org { class ResourceGroup; }
struct CLodVariantTraits;
namespace clod { struct CLodPhase; }

// CLod's transparent geometry ("CLodAlpha"): its own single-pass CLod culling and raster pipeline for alpha-blended geometry,
// resolved either through deep visibility (a per-pixel linked list, CLod's own) or through the transparency module's AVBOIT
// (OitAvboitExtension), whose phases its three AVBOIT raster passes go into (OitAnchors.h). It places its passes against the
// CLod core extension's and the renderer's anchors. The renderer makes a new instance for every graph build.
class CLodAlphaVariant final : public org::IRenderGraphExtension, private ICLodPipelineVariant {
public:
    CLodAlphaVariant(uint32_t maxVisibleClusters, CLodExtensionOptions options);
    ~CLodAlphaVariant() override;

    // CLod as a module (CLodManifestRole::Alpha): its CLodIn imports.
    const org::ModuleManifest* GetManifest() const override
    {
        static const org::ModuleManifest manifest = clod::MakeCLodManifest(clod::CLodManifestRole::Alpha);
        return &manifest;
    }
    void GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses) override;

    const CLodRasterPipeline& Pipeline() const { return m_pipeline; }

    // The renderer's points for transparency: after the opaque frame is lit and before the screen-space passes that read the
    // lit colour (AVBOIT's integration and shading), and where the transparent layer composites into the HDR target.
    static org::ExternalInsertPoint TransparentTailInsertPoint();
    static org::ExternalInsertPoint TransparentCompositeInsertPoint();

private:
    // ICLodPipelineVariant.
    void AppendSinglePassPasses(
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        const clod::CLodPhase& renderPhase,
        bool useAVBOIT,
        bool useReyesForThisVariant,
        bool disableReyesTessellation,
        std::vector<org::ExternalPassDesc>& outPasses) override;

    void InitializeDeepVisibilityResources();
    void TagResourceUsages();

    CLodRasterPipeline m_pipeline;

    std::shared_ptr<org::Buffer> m_deepVisibilityNodesBuffer;
    std::shared_ptr<org::Buffer> m_deepVisibilityCounterBuffer;
    std::shared_ptr<org::Buffer> m_deepVisibilityOverflowCounterBuffer;
    std::shared_ptr<org::Buffer> m_deepVisibilityStatsBuffer;
};
