#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <VSM/VsmWriter.h>

#include "Interfaces/IResourceProvider.h"
#include "Render/RenderGraph/RenderGraphExtension.h"
#include "VirtualGeometry/GraphIntegration/CLodManifest.h"
#include "VirtualGeometry/GraphIntegration/CLodRasterPipeline.h"
#include "VirtualGeometry/GraphIntegration/CLodStreamingShadowEvents.h"
namespace org { class RenderGraph; }

namespace org { class Buffer; }
namespace org { class PixelBuffer; }
namespace org { class ResourceGroup; }
namespace clod { class ICLodInstanceChanges; }
struct CLodVariantTraits;
struct ProducerPersistentState;

// The CLod virtual shadow map extension (the future clod-vsm module, "CLodShadow"): the directional virtual shadow map's page
// management, its own CLod culling and raster pipeline into the shadow pages, the shadow casters' passes, and the resources
// lighting reads (it provides them to the graph unless shadows are disabled). It consumes the CLod core extension's anchors
// (CLodCoreAnchors) and talks to CLod streaming through CLodStreamingShadowEvents. The renderer makes a new instance for every
// graph build.
class CLodShadowVariant final : public org::IRenderGraphExtension, public org::IResourceProvider, private ICLodPipelineVariant {
public:
    // Render thread, before a build that makes the shadow variant: the renderer's directional atlas (page table, physical
    // pages, upgrade upload slots) for the build's settings. Made once, and made again only when the backing resolution or
    // the page count changes (ProducerPersistentState::DirectionalVsmResources).
    static void EnsureDirectionalVsmAtlas(ProducerPersistentState& persistent);
    // The variant's passes the VSM's anchors stand for.
    static vsm::Anchors VsmAnchors(const CLodVariantTraits& traits);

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
    std::shared_ptr<org::Resource> ProvideResource(org::ResourceIdentifier const& key) override;
    std::vector<org::ResourceIdentifier> GetSupportedKeys() override;

    const CLodRasterPipeline& Pipeline() const { return m_pipeline; }

private:
    // ICLodPipelineVariant.
    std::string AppendPrelude(const CLodVariantTraits& traits, std::vector<org::ExternalPassDesc>& outPasses) override;
    std::string AppendReyesRasterPasses(
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        uint32_t phaseIndex,
        std::vector<org::ExternalPassDesc>& outPasses) override;
    std::string AppendCasterRasterPasses(
        const CLodVariantTraits& traits,
        std::vector<org::ExternalPassDesc>& outPasses,
        const std::string& afterPassName) override;
    void AppendStructuralTail(
        const CLodVariantTraits& traits,
        std::vector<org::ExternalPassDesc>& outPasses,
        const std::string& shadowClearDirtyBitsAfterPassName,
        // The variant's Reyes queue reset runs each frame, so its overflow counters are this frame's.
        bool reyesQueuesResetEachFrame) override;

    // The variant's sizes, from the build's settings. Once, when the instance is made.
    void ConfigureSettings();
    void InitializeResources();
    void TagResourceUsages();
    CLodVirtualShadowTargets MakeVirtualShadowTargets() const;
    static uint32_t UpgradeUploadSlotCount();
    vsm::WriterContext MakeCasterContext() const;
    // The instances that moved this frame, for page invalidation (CLodBuildContext::Inputs::movedShadowCasters).
    std::shared_ptr<const clod::ICLodInstanceChanges> MovedShadowCasters() const;
    std::string AppendFineRasterPassForPhase(
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        std::vector<org::ExternalPassDesc>& outPasses,
        uint32_t phaseIndex);

    CLodRasterPipeline m_pipeline;
    CLodStreamingShadowEvents m_streamingEvents;

    std::shared_ptr<org::PixelBuffer> m_shadowPageTableTexture;
    std::shared_ptr<org::PixelBuffer> m_shadowPhysicalPagesTexture;
    std::shared_ptr<org::PixelBuffer> m_shadowStaticPhysicalPagesTexture;
    std::shared_ptr<org::Buffer> m_shadowPageMetadataBuffer;
    std::shared_ptr<org::Buffer> m_shadowInvalidationInputsBuffer;
    std::shared_ptr<org::Buffer> m_shadowInvalidationCountBuffer;
    std::shared_ptr<org::Buffer> m_shadowInvalidatedInstancesBitsetBuffer;
    std::vector<std::shared_ptr<org::Buffer>> m_shadowUpgradeInvalidationUploadBuffers;
    std::shared_ptr<org::Buffer> m_shadowPredictiveInvalidationCandidatesBuffer;
    std::shared_ptr<org::Buffer> m_shadowPredictiveInvalidationCandidateCountBuffer;
    std::shared_ptr<org::Buffer> m_shadowPredictiveRawPagesBuffer;
    std::shared_ptr<org::Buffer> m_shadowPredictiveRawPageCountBuffer;
    std::shared_ptr<org::Buffer> m_shadowPredictedInvalidationScratchBitsetBuffer;
    std::shared_ptr<org::Buffer> m_shadowPredictedInvalidationPagesBufferA;
    std::shared_ptr<org::Buffer> m_shadowPredictedInvalidationPageCountBufferA;
    std::shared_ptr<org::Buffer> m_shadowAllocationRequestsBuffer;
    std::shared_ptr<org::Buffer> m_shadowAllocationCountBuffer;
    std::shared_ptr<org::Buffer> m_shadowAllocationIndirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_shadowMarkTileWorkBuffer;
    std::shared_ptr<org::Buffer> m_shadowMarkTileCountBuffer;
    std::shared_ptr<org::Buffer> m_shadowMarkTileIndirectArgsBuffer;
    std::shared_ptr<org::Buffer> m_shadowMarkedBlocksMaskBuffer;
    std::shared_ptr<org::Buffer> m_shadowMarkedBlocksListBuffer;
    std::shared_ptr<org::Buffer> m_shadowMarkedBlocksCountBuffer;
    std::shared_ptr<org::Buffer> m_shadowReceiverSubpageMaskBuffer;
    std::shared_ptr<org::Buffer> m_shadowActiveBlockMetadataBuffer;
    std::shared_ptr<org::Buffer> m_shadowDynamicActiveBlockMetadataBuffer;
    std::shared_ptr<org::Buffer> m_shadowBlockClusterCoverageBuffer;
    std::shared_ptr<org::Buffer> m_shadowFreePhysicalPagesBuffer;
    std::shared_ptr<org::Buffer> m_shadowReusablePhysicalPagesBuffer;
    std::shared_ptr<org::Buffer> m_shadowPageListHeaderBuffer;
    std::shared_ptr<org::Buffer> m_shadowDirtyPageFlagsBuffer;
    std::shared_ptr<org::PixelBuffer> m_shadowDirtyPageHierarchyTexture;
    std::shared_ptr<org::Buffer> m_shadowClipmapInfoBuffer;
    std::shared_ptr<org::Buffer> m_shadowMarkClipmapDataBuffer;
    std::shared_ptr<org::Buffer> m_shadowCompactMainCameraBuffer;
    std::shared_ptr<org::Buffer> m_shadowCompactShadowCameraBuffer;
    std::shared_ptr<org::Buffer> m_shadowDirectionalPageViewInfoBuffer;
    std::shared_ptr<org::Buffer> m_shadowRuntimeStateBuffer;
    std::shared_ptr<org::Buffer> m_shadowStatsBuffer;
    std::shared_ptr<org::Buffer> m_vsmExpandedVisibleClustersBuffer;
    std::shared_ptr<org::Buffer> m_vsmExpandedVisibleClustersBufferSw;
    std::shared_ptr<org::Buffer> m_vsmExpandedVisibleClusterTransformIndicesBufferSw;

    // The first frame resets the atlas and its state: a new graph does not know what an older one left.
    bool m_shadowVirtualResourcesNeedReset = true;
    // Whether the variant provides its resources to the graph (the enableShadows setting, read when made).
    bool m_shadowProviderEnabled = false;
    // The variant's sizes, from the build's settings.
    uint32_t m_shadowBackingResolution = 0u;
    uint32_t m_shadowMaxPhysicalPageCount = 0u;
    uint32_t m_shadowComputeClusterCapacity = 0u;
    uint32_t m_shadowExpandedRecordCapacity = 0u;
};
