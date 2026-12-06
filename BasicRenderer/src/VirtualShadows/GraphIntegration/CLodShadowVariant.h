#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Render/RenderGraph/RenderGraphExtension.h"
#include "VirtualGeometry/GraphIntegration/CLodManifest.h"
#include "VirtualGeometry/GraphIntegration/CLodRasterPipeline.h"
#include "VirtualGeometry/GraphIntegration/CLodStreamingShadowEvents.h"
#include <VSM/VsmExtension.h>

namespace clod { class ICLodInstanceChanges; }
namespace org { class RenderGraph; }

namespace org { class Buffer; }
namespace org { class PixelBuffer; }
namespace org { class ResourceGroup; }
struct CLodVariantTraits;

// The CLod shadow variant ("CLodShadow"): CLod's culling and raster pipeline into the directional virtual shadow map's pages, the
// VSM's first writer. The VSM itself (its resources, page management and every writer's passes, this variant's included) is the
// VSM extension over the same build (vsm::Extension, CLodExtensionOptions::virtualShadowMap): the variant gathers no passes of
// its own, and its passes translate through the VSM extension's bindings, which carry CLod's. The variant consumes the CLod
// core extension's anchors (CLodCoreAnchors) and talks to CLod streaming through CLodStreamingShadowEvents. The renderer makes a
// new instance for every graph build.
class CLodShadowVariant final : public org::IRenderGraphExtension, private ICLodPipelineVariant {
public:
    CLodShadowVariant(uint32_t maxVisibleClusters, CLodExtensionOptions options);
    ~CLodShadowVariant() override;

    // CLod as a module (CLodManifestRole::Shadow): its CLodIn imports.
    const org::ModuleManifest* GetManifest() const override
    {
        static const org::ModuleManifest manifest = clod::MakeCLodManifest(clod::CLodManifestRole::Shadow);
        return &manifest;
    }
    void PrepareForBuild(org::RenderGraph& rg) override;
    void GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses) override;

    const CLodRasterPipeline& Pipeline() const { return m_pipeline; }

private:
    // ICLodPipelineVariant.
    std::string AppendPrelude(const CLodVariantTraits& traits, std::vector<org::ExternalPassDesc>& outPasses) override;
    std::string AppendReyesRasterPasses(
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        uint32_t phaseIndex,
        std::vector<org::ExternalPassDesc>& outPasses) override;
    void AppendStructuralTail(
        const CLodVariantTraits& traits,
        std::vector<org::ExternalPassDesc>& outPasses,
        const std::string& shadowClearDirtyBitsAfterPassName,
        // The variant's Reyes queue reset runs each frame, so its overflow counters are this frame's.
        bool reyesQueuesResetEachFrame) override;

    // The variant as a writer of the VSM (registered with the build's writers when made): its preparation pass invalidates the
    // pages under moved casters; its raster is CLod's culling and raster chain, which the VSM extension gathers.
    class VsmWriter;
    void AppendMovedInstanceInvalidation(vsm::PassBuilder& builder);
    void GatherRaster(vsm::PassBuilder& builder);
    std::shared_ptr<const clod::ICLodInstanceChanges> MovedShadowCasters() const;

    // The variant's sizes, from the build's settings. Once, when the instance is made.
    void ConfigureSettings();
    void InitializeResources();
    void TagResourceUsages();
    CLodVirtualShadowTargets MakeVirtualShadowTargets() const;
    std::string AppendFineRasterPassForPhase(
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        std::vector<org::ExternalPassDesc>& outPasses,
        uint32_t phaseIndex);

    CLodRasterPipeline m_pipeline;
    CLodStreamingShadowEvents m_streamingEvents;
    std::shared_ptr<vsm::Build> m_vsm;
    std::unique_ptr<VsmWriter> m_vsmWriter;
    // The graph being built (PrepareForBuild), which the pipeline gathers into; and the raster chain's ends while it gathers.
    org::RenderGraph* m_graph = nullptr;
    std::string m_rasterStartPass;
    std::string m_lastRasterPass;

    // The variant's own buffers, sized from CLod's capacity: which shadow blocks each visible cluster covers, and the cluster
    // records expanded per block.
    std::shared_ptr<org::Buffer> m_shadowBlockClusterCoverageBuffer;
    // The casters that moved this frame (uploaded by the moved-instance pass), and their bitset, which shadow culling reads to
    // draw them again.
    std::shared_ptr<org::Buffer> m_invalidationInputsBuffer;
    std::shared_ptr<org::Buffer> m_invalidationCountBuffer;
    std::shared_ptr<org::Buffer> m_invalidatedInstancesBitsetBuffer;
    std::shared_ptr<org::Buffer> m_vsmExpandedVisibleClustersBuffer;
    std::shared_ptr<org::Buffer> m_vsmExpandedVisibleClustersBufferSw;
    std::shared_ptr<org::Buffer> m_vsmExpandedVisibleClusterTransformIndicesBufferSw;

    uint32_t m_shadowComputeClusterCapacity = 0u;
    uint32_t m_shadowExpandedRecordCapacity = 0u;
};
