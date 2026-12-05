#include "VirtualShadows/GraphIntegration/CLodShadowVariant.h"

#include <algorithm>
#include <array>
#include <limits>
#include <unordered_set>

#include <spdlog/spdlog.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodAnchors.h"
#include "Render/RenderGraph/RenderGraph.h"
#include <BasicRenderer/Extensions/ProducerPersistentState.h>
#include "VirtualGeometry/GraphIntegration/CLodExtensionShared.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include <BasicRenderer/Extensions/VirtualShadowCasterProvider.h>
#include "VirtualGeometry/Rasterization/RenderPasses/RasterBucketBlockOffsetsPass.h"
#include "VirtualGeometry/Rasterization/RenderPasses/RasterBucketBlockScanPass.h"
#include "VirtualGeometry/Rasterization/RenderPasses/RasterBucketCompactAndArgsPass.h"
#include "VirtualGeometry/Rasterization/RenderPasses/RasterBucketCreateCommandPass.h"
#include "VirtualGeometry/Rasterization/RenderPasses/RasterBucketHistogramPass.h"
#include "VirtualGeometry/Reyes/RenderPasses/ReyesBuildRasterWorkPass.h"
#include "VirtualGeometry/Reyes/RenderPasses/ReyesClassifyPass.h"
#include "VirtualGeometry/Reyes/RenderPasses/ReyesCreateDispatchArgsPass.h"
#include "VirtualGeometry/Reyes/RenderPasses/ReyesDicePass.h"
#include "VirtualGeometry/Reyes/RenderPasses/ReyesQueueResetPass.h"
#include "VirtualGeometry/Reyes/RenderPasses/ReyesSeedPatchesPass.h"
#include "VirtualGeometry/Reyes/RenderPasses/ReyesSplitPass.h"
#include "VirtualShadows/Rasterization/RenderPasses/ReyesVirtualShadowRasterizationPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapAllocatePagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapDeduplicatePredictedPagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapExpandPredictedPagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapAdmitPagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapBuildMarkTilesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapBuildPageListsPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapClearDirtyBitsPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapClearPagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapComposePagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapBuildActiveBlocksPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapDirtyHierarchyPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapFreeWrappedPagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapGatherStatsPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapInvalidatePagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapMarkPagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapResolveMarkedBlocksPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapSetupPass.h"
#include "VirtualGeometry/Streaming/CLodStreamingSystem.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"

namespace {

bool AreRendererShadowsEnabled()
{
    return br::render::CLodTryGetBoolSetting("enableShadows").value();
}

org::ExternalInsertPoint MakeShadowTailInsertPoint(const std::string& afterPassName)
{
    auto insertPoint = org::ExternalInsertPoint::After(afterPassName);
    // The dynamic atlas contains current-pose skinned depth. Keep the complete
    // shadow producer chain ahead of every lighting consumer instead of
    // allowing deferred shading to sample the previous frame.
    insertPoint.before.push_back("DeferredShadingPass");
    insertPoint.before.push_back("Screen-Space Reflections Pass");
    insertPoint.before.push_back("luminanceHistogramPass");
    return insertPoint;
}

enum class ShadowRasterPhase : uint32_t {
    Phase1 = 1u,
    Phase2 = 2u,
};

} // namespace

CLodShadowVariant::CLodShadowVariant(uint32_t maxVisibleClusters, CLodExtensionOptions options)
    : m_pipeline(CLodExtensionType::Shadow, maxVisibleClusters, options)
    , m_streamingEvents(options.streamingSystem, options.buildContext)
{
    // The same order as before the split: the pipeline's buffers, then the shadow map's, then the usage hints.
    ConfigureSettings();
    InitializeResources();
    m_pipeline.SetVirtualShadowTargets(MakeVirtualShadowTargets());
    m_pipeline.TagResourceUsages();
    TagResourceUsages();
}

CLodShadowVariant::~CLodShadowVariant() = default;

std::shared_ptr<const clod::ICLodInstanceChanges> CLodShadowVariant::MovedShadowCasters() const
{
    // The build's (made once on the host's render thread). Without one in the build's context, the host's default, which builds
    // its query here and so needs the render thread.
    if (const auto& context = m_pipeline.Options().buildContext; context && context->InBuild()) {
        if (const auto& moved = context->GetInputs().movedShadowCasters) {
            return moved;
        }
    }
    return br::render::CLodDefaultMovedShadowCasters();
}

void CLodShadowVariant::PrepareForBuild(org::RenderGraph& rg)
{
    // Before any gather: the streaming readback (the streaming tail's gather) copies the fallback dependency list.
    m_streamingEvents.PublishShadowResources(CLodVirtualShadowStreamingResources{
        .upgradeUploadBuffers = m_shadowUpgradeInvalidationUploadBuffers,
        .fallbackDependencies = m_shadowPredictedInvalidationPagesBufferA,
        .fallbackDependencyCount = m_shadowPredictedInvalidationPageCountBufferA,
    });
    rg.RegisterProvider(this);
}

void CLodShadowVariant::GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses)
{
    m_pipeline.GatherStructuralPasses(rg, *this, outPasses);
}

CLodVirtualShadowTargets CLodShadowVariant::MakeVirtualShadowTargets() const
{
    CLodVirtualShadowTargets targets;
    targets.pageTable = m_shadowPageTableTexture;
    targets.physicalPages = m_shadowPhysicalPagesTexture;
    targets.staticPhysicalPages = m_shadowStaticPhysicalPagesTexture;
    targets.dirtyPageHierarchy = m_shadowDirtyPageHierarchyTexture;
    targets.clipmapInfo = m_shadowClipmapInfoBuffer;
    targets.stats = m_shadowStatsBuffer;
    targets.activeBlockMetadata = m_shadowActiveBlockMetadataBuffer;
    targets.dynamicActiveBlockMetadata = m_shadowDynamicActiveBlockMetadataBuffer;
    targets.blockClusterCoverage = m_shadowBlockClusterCoverageBuffer;
    targets.receiverSubpageMask = m_shadowReceiverSubpageMaskBuffer;
    targets.predictiveInvalidationCandidates = m_shadowPredictiveInvalidationCandidatesBuffer;
    targets.predictiveInvalidationCandidateCount = m_shadowPredictiveInvalidationCandidateCountBuffer;
    targets.invalidationCount = m_shadowInvalidationCountBuffer;
    targets.invalidatedInstancesBitset = m_shadowInvalidatedInstancesBitsetBuffer;
    targets.expandedVisibleClustersSw = m_vsmExpandedVisibleClustersBufferSw;
    targets.expandedVisibleClusterTransformIndicesSw = m_vsmExpandedVisibleClusterTransformIndicesBufferSw;
    targets.expandedRecordCapacity = m_shadowExpandedRecordCapacity;
    return targets;
}

vsm::WriterContext CLodShadowVariant::MakeCasterContext() const
{
    vsm::WriterContext context{};
    context.pageTable = m_shadowPageTableTexture;
    context.staticPhysicalPages = m_shadowStaticPhysicalPagesTexture;
    context.dynamicPhysicalPages = m_shadowPhysicalPagesTexture;
    context.clipmapInfo = m_shadowClipmapInfoBuffer;
    context.compactShadowCameras = m_shadowCompactShadowCameraBuffer;
    context.staticActiveBlockMetadata = m_shadowActiveBlockMetadataBuffer;
    context.dynamicActiveBlockMetadata = m_shadowDynamicActiveBlockMetadataBuffer;
    context.directionalPageViews = m_shadowDirectionalPageViewInfoBuffer;
    context.statistics = m_shadowStatsBuffer;
    if (const auto& writers = m_pipeline.Options().virtualShadowCasters) {
        context.invalidationQueue = writers->GetInvalidationQueue();
        context.state = writers->GetState();
    }
    else {
        context.state = CLodVirtualShadowDefaultState();
    }
    context.anchors = VsmAnchors(GetVariantTraits(CLodExtensionType::Shadow));
    return context;
}

vsm::Anchors CLodShadowVariant::VsmAnchors(const CLodVariantTraits& traits)
{
    // Writers prepare after the wrapped pages are freed, draw once the pages are allocated, cleared and their active blocks
    // built (the prelude's last pass), and are done before the fallback pages are finalized; the compose ends the VSM's frame.
    return vsm::Anchors{
        .prepare = MakeVariantPassName(traits, "VirtualShadowFreeWrappedPagesPass"),
        .rasterBegin = MakeVariantPassName(traits, "VirtualShadowDirtyHierarchyPass"),
        .rasterEnd = MakeVariantPassName(traits, "VirtualShadowFinalizeFallbackPagesPass"),
        .finalize = MakeVariantPassName(traits, "VirtualShadowComposePagesPass"),
    };
}

std::string CLodShadowVariant::AppendFineRasterPassForPhase(
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    std::vector<org::ExternalPassDesc>& outPasses,
    uint32_t phaseIndex)
{
    if (traits.type != CLodExtensionType::Shadow) {
        return {};
    }

    const ShadowRasterPhase phase = static_cast<ShadowRasterPhase>(phaseIndex);
    const bool isPhase2 = phase == ShadowRasterPhase::Phase2;
    const auto phaseSuffix = isPhase2 ? "2" : "1";
    const std::string reyesShadowRasterPassName = MakeVariantPassName(
        traits,
        std::string("ReyesVirtualShadowRasterPass") + phaseSuffix);
    outPasses.push_back(
        org::ExternalPassDesc::Compute(
            reyesShadowRasterPassName,
            std::make_shared<ReyesVirtualShadowRasterizationPass>(
                m_pipeline.Resources().m_visibleClustersBuffer,
                m_pipeline.Resources().m_visibleClusterTransformIndicesBuffer,
                m_pipeline.Resources().m_reyesDiceQueueBuffer,
                m_pipeline.Resources().m_reyesDiceQueueCounterBuffer,
                isPhase2 ? m_pipeline.Resources().m_reyesRasterWorkBufferPhase2 : m_pipeline.Resources().m_reyesRasterWorkBuffer,
                isPhase2 ? m_pipeline.Resources().m_reyesRasterWorkCounterBufferPhase2 : m_pipeline.Resources().m_reyesRasterWorkCounterBuffer,
                m_pipeline.Resources().m_reyesTessTableConfigsBuffer,
                m_pipeline.Resources().m_reyesTessTableVerticesBuffer,
                m_pipeline.Resources().m_reyesTessTableTrianglesBuffer,
                isPhase2 ? m_pipeline.Resources().m_reyesRasterWorkIndirectArgsBufferPhase2 : m_pipeline.Resources().m_reyesRasterWorkIndirectArgsBuffer,
                isPhase2 ? m_pipeline.Resources().m_reyesTelemetryBufferPhase2 : m_pipeline.Resources().m_reyesTelemetryBufferPhase1,
                m_shadowPageTableTexture,
                m_shadowStaticPhysicalPagesTexture,
                m_shadowPhysicalPagesTexture,
                m_shadowClipmapInfoBuffer,
                slabGroup,
                MakeVariantResourceName(
                    traits,
                    isPhase2
                        ? "Reyes Virtual Shadow View Raster Info Buffer Phase2"
                        : "Reyes Virtual Shadow View Raster Info Buffer"),
                static_cast<uint32_t>(phase))));

    return reyesShadowRasterPassName;
}
void CLodShadowVariant::ConfigureSettings()
{
    if (m_pipeline.Type() != CLodExtensionType::Shadow) {
        return;
    }

    m_shadowProviderEnabled = AreRendererShadowsEnabled();
    m_shadowBackingResolution = CLodVirtualShadowGetConfiguredMaxBackingResolution();
    m_shadowMaxPhysicalPageCount = CLodVirtualShadowGetConfiguredMaxPhysicalPageCapacity();
    m_shadowComputeClusterCapacity =
        CLodVirtualShadowGetConfiguredComputeClusterCapacity(m_pipeline.MaxVisibleClusters());
    const uint64_t budgetedExpandedRecordCapacity =
        static_cast<uint64_t>(m_shadowComputeClusterCapacity) *
        static_cast<uint64_t>(CLodVirtualShadowExpandedRecordCapacityMultiplier);
    m_shadowExpandedRecordCapacity = static_cast<uint32_t>(
        std::max<uint64_t>(
            1u,
            std::min({
                budgetedExpandedRecordCapacity,
                static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) })));
}

std::string CLodShadowVariant::AppendPrelude(
    const CLodVariantTraits& traits,
    std::vector<org::ExternalPassDesc>& outPasses)
{
    if (traits.type != CLodExtensionType::Shadow) {
        return {};
    }

    const std::string shadowSetupPassName = MakeVariantPassName(traits, "VirtualShadowSetupPass");
    auto shadowSetupPassDesc = org::ExternalPassDesc::Compute(
        shadowSetupPassName,
        std::make_shared<VirtualShadowMapSetupPass>(
            m_shadowPageTableTexture,
            m_shadowPageMetadataBuffer,
            m_shadowAllocationCountBuffer,
            m_shadowDirtyPageFlagsBuffer,
            m_shadowClipmapInfoBuffer,
            m_shadowMarkClipmapDataBuffer,
            m_shadowCompactMainCameraBuffer,
            m_shadowCompactShadowCameraBuffer,
            m_shadowStatsBuffer,
            m_shadowRuntimeStateBuffer,
            m_shadowPredictiveInvalidationCandidateCountBuffer,
            m_pipeline.Options().virtualShadowCasters,
            m_shadowVirtualResourcesNeedReset));
    shadowSetupPassDesc.At(org::ExternalInsertPoint::After(std::string(clod::CLodAnchorPassName(clod::kAnchorStreamingBegin))));
    outPasses.push_back(std::move(shadowSetupPassDesc));
    m_shadowVirtualResourcesNeedReset = false;

    const std::string shadowFreeWrappedPagesPassName = MakeVariantPassName(traits, "VirtualShadowFreeWrappedPagesPass");
    auto shadowFreeWrappedPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowFreeWrappedPagesPassName,
        std::make_shared<VirtualShadowMapFreeWrappedPagesPass>(
            m_shadowPageTableTexture,
            m_shadowPageMetadataBuffer,
            m_shadowClipmapInfoBuffer,
            m_shadowStatsBuffer));
    shadowFreeWrappedPagesPassDesc.At(org::ExternalInsertPoint::After(shadowSetupPassName));
    outPasses.push_back(std::move(shadowFreeWrappedPagesPassDesc));

    const std::string shadowInvalidatePagesPassName = MakeVariantPassName(traits, "VirtualShadowInvalidatePagesPass");
    std::string invalidateAfterPassName = shadowFreeWrappedPagesPassName;
    if (m_pipeline.Options().virtualShadowCasters && !m_pipeline.Options().virtualShadowCasters->Empty()) {
        vsm::PassBuilder preparationBuilder(
            outPasses,
            shadowFreeWrappedPagesPassName,
            shadowInvalidatePagesPassName);
        m_pipeline.Options().virtualShadowCasters->GatherPreparation(
            MakeCasterContext(),
            preparationBuilder);
        invalidateAfterPassName = preparationBuilder.LastPassName();
    }
    auto shadowInvalidatePagesPassDesc = org::ExternalPassDesc::Compute(
        shadowInvalidatePagesPassName,
        std::make_shared<VirtualShadowMapInvalidatePagesPass>(
            m_shadowInvalidationInputsBuffer,
            m_shadowInvalidationCountBuffer,
            m_shadowInvalidatedInstancesBitsetBuffer,
            m_shadowClipmapInfoBuffer,
            m_shadowPageTableTexture,
            m_shadowDirtyPageFlagsBuffer,
            m_shadowPageMetadataBuffer,
            m_shadowDirectionalPageViewInfoBuffer,
            m_shadowStatsBuffer,
            MovedShadowCasters(),
            m_pipeline.Options().virtualShadowCasters
                ? m_pipeline.Options().virtualShadowCasters->GetInvalidationQueue()
                : nullptr));
    shadowInvalidatePagesPassDesc.At(org::ExternalInsertPoint::After(invalidateAfterPassName));
    outPasses.push_back(std::move(shadowInvalidatePagesPassDesc));

    const std::string shadowMarkPagesPassName = MakeVariantPassName(traits, "VirtualShadowMarkPagesPass");
    const std::string shadowBuildMarkTilesPassName = MakeVariantPassName(traits, "VirtualShadowBuildMarkTilesPass");
    auto shadowBuildMarkTilesPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildMarkTilesPassName,
        std::make_shared<VirtualShadowMapBuildMarkTilesPass>(
            m_shadowMarkTileWorkBuffer,
            m_shadowMarkTileCountBuffer));
    shadowBuildMarkTilesPassDesc.At(org::ExternalInsertPoint::After(shadowInvalidatePagesPassName));
    outPasses.push_back(std::move(shadowBuildMarkTilesPassDesc));

    const std::string shadowBuildMarkTileDispatchArgsPassName = MakeVariantPassName(traits, "VirtualShadowBuildMarkTileDispatchArgsPass");
    auto shadowBuildMarkTileDispatchArgsPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildMarkTileDispatchArgsPassName,
        std::make_shared<ReyesCreateDispatchArgsPass>(
            m_shadowMarkTileCountBuffer,
            m_shadowMarkTileIndirectArgsBuffer,
            nullptr,
            128u,
            CLodVirtualShadowMaxMarkTileCount));
    shadowBuildMarkTileDispatchArgsPassDesc.At(org::ExternalInsertPoint::After(shadowBuildMarkTilesPassName));
    outPasses.push_back(std::move(shadowBuildMarkTileDispatchArgsPassDesc));

    auto shadowMarkPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowMarkPagesPassName,
        std::make_shared<VirtualShadowMapMarkPagesPass>(
            m_shadowMarkTileWorkBuffer,
            m_shadowMarkTileCountBuffer,
            m_shadowMarkTileIndirectArgsBuffer,
            m_shadowMarkClipmapDataBuffer,
            m_shadowMarkedBlocksMaskBuffer,
            m_shadowMarkedBlocksListBuffer,
            m_shadowMarkedBlocksCountBuffer,
            m_shadowReceiverSubpageMaskBuffer));
    shadowMarkPagesPassDesc.At(org::ExternalInsertPoint::After(shadowBuildMarkTileDispatchArgsPassName));
    shadowMarkPagesPassDesc.preferredQueueKind = org::QueueKind::Graphics;
    outPasses.push_back(std::move(shadowMarkPagesPassDesc));

    const std::string shadowResolveMarkedBlocksPassName = MakeVariantPassName(traits, "VirtualShadowResolveMarkedBlocksPass");
    auto shadowResolveMarkedBlocksPassDesc = org::ExternalPassDesc::Compute(
        shadowResolveMarkedBlocksPassName,
        std::make_shared<VirtualShadowMapResolveMarkedBlocksPass>(
            m_shadowMarkedBlocksMaskBuffer,
            m_shadowMarkedBlocksListBuffer,
            m_shadowMarkedBlocksCountBuffer,
            m_shadowAllocationRequestsBuffer,
            m_shadowAllocationCountBuffer,
            m_shadowMarkClipmapDataBuffer,
            m_shadowPageTableTexture,
            m_shadowDirtyPageFlagsBuffer,
            m_shadowDirectionalPageViewInfoBuffer,
            m_shadowStatsBuffer));
    shadowResolveMarkedBlocksPassDesc.At(org::ExternalInsertPoint::After(shadowMarkPagesPassName));
    shadowResolveMarkedBlocksPassDesc.preferredQueueKind = org::QueueKind::Graphics;
    outPasses.push_back(std::move(shadowResolveMarkedBlocksPassDesc));

    const std::string shadowBuildPageListsPassName = MakeVariantPassName(traits, "VirtualShadowBuildPageListsPass");
    auto shadowBuildPageListsPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildPageListsPassName,
        std::make_shared<VirtualShadowMapBuildPageListsPass>(
            m_shadowPageTableTexture,
            m_shadowPageMetadataBuffer,
            m_shadowAllocationCountBuffer,
            m_shadowFreePhysicalPagesBuffer,
            m_shadowReusablePhysicalPagesBuffer,
            m_shadowPageListHeaderBuffer));
    shadowBuildPageListsPassDesc.At(org::ExternalInsertPoint::After(shadowResolveMarkedBlocksPassName));
    outPasses.push_back(std::move(shadowBuildPageListsPassDesc));

    const std::string shadowBuildDispatchArgsPassName = MakeVariantPassName(traits, "VirtualShadowBuildAllocationDispatchArgsPass");
    auto shadowBuildDispatchArgsPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildDispatchArgsPassName,
        std::make_shared<ReyesCreateDispatchArgsPass>(
            m_shadowAllocationCountBuffer,
            m_shadowAllocationIndirectArgsBuffer,
            nullptr,
            64u,
            m_shadowMaxPhysicalPageCount));
    shadowBuildDispatchArgsPassDesc.At(org::ExternalInsertPoint::After(shadowBuildPageListsPassName));
    outPasses.push_back(std::move(shadowBuildDispatchArgsPassDesc));

    const std::string shadowPreAllocateStatsPassName = MakeVariantPassName(traits, "VirtualShadowPreAllocateStatsPass");
    auto shadowPreAllocateStatsPassDesc = org::ExternalPassDesc::Compute(
        shadowPreAllocateStatsPassName,
        std::make_shared<VirtualShadowMapGatherStatsPass>(
            m_shadowPageTableTexture,
            m_shadowAllocationCountBuffer,
            m_shadowAllocationIndirectArgsBuffer,
            m_shadowPageListHeaderBuffer,
            m_shadowPageMetadataBuffer,
            m_shadowClipmapInfoBuffer,
            m_shadowStatsBuffer,
            true));
    shadowPreAllocateStatsPassDesc.At(org::ExternalInsertPoint::After(shadowBuildDispatchArgsPassName));
    outPasses.push_back(std::move(shadowPreAllocateStatsPassDesc));

    const std::string shadowAllocationPassName = MakeVariantPassName(traits, "VirtualShadowAllocatePagesPass");
    auto shadowAllocationPassDesc = org::ExternalPassDesc::Compute(
        shadowAllocationPassName,
        std::make_shared<VirtualShadowMapAllocatePagesPass>(
            m_shadowAllocationRequestsBuffer,
            m_shadowAllocationCountBuffer,
            m_shadowAllocationIndirectArgsBuffer,
            m_shadowClipmapInfoBuffer,
            m_shadowPageTableTexture,
            m_shadowPageMetadataBuffer,
            m_shadowDirtyPageFlagsBuffer,
            m_shadowFreePhysicalPagesBuffer,
            m_shadowReusablePhysicalPagesBuffer,
            m_shadowPageListHeaderBuffer,
            m_shadowStatsBuffer));
    shadowAllocationPassDesc.At(org::ExternalInsertPoint::After(shadowPreAllocateStatsPassName));
    outPasses.push_back(std::move(shadowAllocationPassDesc));

    const std::string shadowGatherStatsPassName = MakeVariantPassName(traits, "VirtualShadowGatherStatsPass");
    auto shadowGatherStatsPassDesc = org::ExternalPassDesc::Compute(
        shadowGatherStatsPassName,
        std::make_shared<VirtualShadowMapGatherStatsPass>(
            m_shadowPageTableTexture,
            m_shadowAllocationCountBuffer,
            m_shadowAllocationIndirectArgsBuffer,
            m_shadowPageListHeaderBuffer,
            m_shadowPageMetadataBuffer,
            m_shadowClipmapInfoBuffer,
            m_shadowStatsBuffer,
            false));
    shadowGatherStatsPassDesc.At(org::ExternalInsertPoint::After(shadowAllocationPassName));
    outPasses.push_back(std::move(shadowGatherStatsPassDesc));

    const std::string shadowAdmitPagesPassName = MakeVariantPassName(traits, "VirtualShadowAdmitPagesPass");
    auto shadowAdmitPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowAdmitPagesPassName,
        std::make_shared<VirtualShadowMapAdmitPagesPass>(
            m_shadowPageTableTexture,
            m_shadowDirtyPageFlagsBuffer,
            m_shadowUpgradeInvalidationUploadBuffers,
            m_shadowPageMetadataBuffer,
            m_shadowClipmapInfoBuffer,
            m_shadowCompactShadowCameraBuffer,
            m_shadowStatsBuffer,
            m_streamingEvents.ResidencyUpgrades()));
    shadowAdmitPagesPassDesc.At(org::ExternalInsertPoint::After(shadowGatherStatsPassName));
    outPasses.push_back(std::move(shadowAdmitPagesPassDesc));

    const std::string shadowClearPagesPassName = MakeVariantPassName(traits, "VirtualShadowClearPagesPass");
    auto shadowClearPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowClearPagesPassName,
        std::make_shared<VirtualShadowMapClearPagesPass>(
            m_shadowStaticPhysicalPagesTexture,
            m_shadowPhysicalPagesTexture,
            m_shadowDirtyPageFlagsBuffer,
            m_shadowPageTableTexture,
            m_shadowPageMetadataBuffer,
            m_shadowClipmapInfoBuffer,
            m_shadowDirectionalPageViewInfoBuffer,
            m_shadowStatsBuffer));
    shadowClearPagesPassDesc.At(org::ExternalInsertPoint::After(shadowAdmitPagesPassName));
    outPasses.push_back(std::move(shadowClearPagesPassDesc));

    const std::string shadowBuildActiveBlocksPassName = MakeVariantPassName(traits, "VirtualShadowBuildActiveBlocksPass");
    auto shadowBuildActiveBlocksPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildActiveBlocksPassName,
        std::make_shared<VirtualShadowMapBuildActiveBlocksPass>(
            m_shadowPageTableTexture,
            m_shadowClipmapInfoBuffer,
            m_shadowActiveBlockMetadataBuffer));
    shadowBuildActiveBlocksPassDesc.At(org::ExternalInsertPoint::After(shadowClearPagesPassName));
    outPasses.push_back(std::move(shadowBuildActiveBlocksPassDesc));

    const std::string shadowBuildDynamicActiveBlocksPassName =
        MakeVariantPassName(
            traits, "VirtualShadowBuildDynamicActiveBlocksPass");
    auto shadowBuildDynamicActiveBlocksPassDesc =
        org::ExternalPassDesc::Compute(
            shadowBuildDynamicActiveBlocksPassName,
            std::make_shared<VirtualShadowMapBuildActiveBlocksPass>(
                m_shadowPageTableTexture,
                m_shadowClipmapInfoBuffer,
                m_shadowDynamicActiveBlockMetadataBuffer,
                true));
    shadowBuildDynamicActiveBlocksPassDesc.At(
        org::ExternalInsertPoint::After(
            shadowBuildActiveBlocksPassName));
    outPasses.push_back(
        std::move(shadowBuildDynamicActiveBlocksPassDesc));

    const std::string shadowDirtyHierarchyPassName = MakeVariantPassName(traits, "VirtualShadowDirtyHierarchyPass");
    auto shadowDirtyHierarchyPassDesc = org::ExternalPassDesc::Compute(
        shadowDirtyHierarchyPassName,
        std::make_shared<VirtualShadowMapDirtyHierarchyPass>(
            m_shadowPageTableTexture,
            m_shadowDirtyPageHierarchyTexture,
            m_shadowClipmapInfoBuffer));
    shadowDirtyHierarchyPassDesc.At(
        org::ExternalInsertPoint::After(
            shadowBuildDynamicActiveBlocksPassName));
    outPasses.push_back(std::move(shadowDirtyHierarchyPassDesc));

    return shadowDirtyHierarchyPassName;
}

std::string CLodShadowVariant::AppendCasterRasterPasses(
    const CLodVariantTraits& traits,
    std::vector<org::ExternalPassDesc>& outPasses,
    const std::string& afterPassName)
{
    if (traits.type != CLodExtensionType::Shadow || afterPassName.empty() ||
        !m_pipeline.Options().virtualShadowCasters || m_pipeline.Options().virtualShadowCasters->Empty()) {
        return afterPassName;
    }

    vsm::PassBuilder builder(
        outPasses,
        afterPassName,
        MakeVariantPassName(traits, "VirtualShadowFinalizeFallbackPagesPass"));
    m_pipeline.Options().virtualShadowCasters->GatherRaster(MakeCasterContext(), builder);
    return builder.LastPassName();
}

void CLodShadowVariant::AppendStructuralTail(
    const CLodVariantTraits& traits,
    std::vector<org::ExternalPassDesc>& outPasses,
    const std::string& shadowClearDirtyBitsAfterPassName,
    bool reyesQueuesResetEachFrame)
{
    if (traits.type != CLodExtensionType::Shadow || shadowClearDirtyBitsAfterPassName.empty()) {
        return;
    }

    const std::string shadowExpandPredictedPagesPassName = MakeVariantPassName(traits, "VirtualShadowFinalizeFallbackPagesPass");
    spdlog::info("CLod shadow structural tail: construct {} begin", shadowExpandPredictedPagesPassName);
    auto shadowExpandPredictedPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowExpandPredictedPagesPassName,
        std::make_shared<VirtualShadowMapExpandPredictedPagesPass>(
            m_shadowPredictiveInvalidationCandidatesBuffer,
            m_shadowPredictiveInvalidationCandidateCountBuffer,
            m_shadowPredictiveRawPagesBuffer,
            m_shadowPredictiveRawPageCountBuffer,
            m_shadowClipmapInfoBuffer,
            m_shadowPredictedInvalidationScratchBitsetBuffer,
            m_shadowStatsBuffer,
            m_shadowPageTableTexture,
            m_shadowPageMetadataBuffer,
            m_shadowDirectionalPageViewInfoBuffer,
            m_shadowMaxPhysicalPageCount,
            m_pipeline.Resources().m_occlusionReplayStateBuffer,
            reyesQueuesResetEachFrame
                ? std::array<std::shared_ptr<org::Buffer>, 3>{m_pipeline.Resources().m_reyesSplitQueueOverflowBufferA,
                      m_pipeline.Resources().m_reyesSplitQueueOverflowBufferB, m_pipeline.Resources().m_reyesDiceQueueOverflowBuffer}
                : std::array<std::shared_ptr<org::Buffer>, 3>{}));
    spdlog::info("CLod shadow structural tail: construct {} complete", shadowExpandPredictedPagesPassName);
    shadowExpandPredictedPagesPassDesc.At(
        org::ExternalInsertPoint::After(shadowClearDirtyBitsAfterPassName));
    outPasses.push_back(std::move(shadowExpandPredictedPagesPassDesc));

    const std::string shadowDeduplicatePredictedPagesPassName = MakeVariantPassName(traits, "VirtualShadowDeduplicateFallbackPagesPass");
    spdlog::info("CLod shadow structural tail: construct {} begin", shadowDeduplicatePredictedPagesPassName);
    auto shadowDeduplicatePredictedPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowDeduplicatePredictedPagesPassName,
        std::make_shared<VirtualShadowMapDeduplicatePredictedPagesPass>(
            m_shadowPredictiveRawPagesBuffer,
            m_shadowPredictiveRawPageCountBuffer,
            m_shadowPredictedInvalidationScratchBitsetBuffer,
            m_shadowPredictedInvalidationPagesBufferA,
            m_shadowPredictedInvalidationPageCountBufferA,
            m_shadowStatsBuffer,
            m_shadowPageTableTexture,
            m_shadowPageMetadataBuffer,
            m_shadowDirtyPageFlagsBuffer,
            m_shadowMaxPhysicalPageCount));
    spdlog::info("CLod shadow structural tail: construct {} complete", shadowDeduplicatePredictedPagesPassName);
    shadowDeduplicatePredictedPagesPassDesc.At(
        org::ExternalInsertPoint::After(shadowExpandPredictedPagesPassName));
    outPasses.push_back(std::move(shadowDeduplicatePredictedPagesPassDesc));

    const std::string shadowClearDirtyBitsPassName = MakeVariantPassName(traits, "VirtualShadowClearDirtyBitsPass");
    auto shadowClearDirtyBitsPassDesc = org::ExternalPassDesc::Compute(
        shadowClearDirtyBitsPassName,
        std::make_shared<VirtualShadowMapClearDirtyBitsPass>(
            m_shadowPageTableTexture,
            m_shadowAllocationRequestsBuffer,
            m_shadowAllocationCountBuffer,
            m_shadowAllocationIndirectArgsBuffer,
            m_shadowDirtyPageFlagsBuffer,
            m_shadowStatsBuffer));
    shadowClearDirtyBitsPassDesc.At(org::ExternalInsertPoint::After(shadowDeduplicatePredictedPagesPassName));
    outPasses.push_back(std::move(shadowClearDirtyBitsPassDesc));

    const std::string shadowComposePagesPassName =
        MakeVariantPassName(traits, "VirtualShadowComposePagesPass");
    auto shadowComposePagesPassDesc =
        org::ExternalPassDesc::Compute(
            shadowComposePagesPassName,
            std::make_shared<VirtualShadowMapComposePagesPass>(
                m_shadowStaticPhysicalPagesTexture,
                m_shadowPhysicalPagesTexture,
                m_shadowPageTableTexture,
                m_shadowPageMetadataBuffer,
                m_shadowStatsBuffer));
    shadowComposePagesPassDesc.At(
        MakeShadowTailInsertPoint(shadowClearDirtyBitsPassName));
    outPasses.push_back(std::move(shadowComposePagesPassDesc));
}

std::string CLodShadowVariant::AppendReyesRasterPasses(
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    uint32_t phaseIndex,
    std::vector<org::ExternalPassDesc>& outPasses)
{
    return AppendFineRasterPassForPhase(traits, slabGroup, outPasses, phaseIndex);
}

std::shared_ptr<org::Resource> CLodShadowVariant::ProvideResource(org::ResourceIdentifier const& key)
{
    // The graph may ask at preparation, after the build: the setting as the instance was made, not the live one.
    if (m_pipeline.Type() != CLodExtensionType::Shadow || !m_shadowProviderEnabled) {
        return nullptr;
    }

    if (key == CLodVsm::PageTable) {
        return m_shadowPageTableTexture;
    }

    if (key.ToString() == "sarp.vsm.directional.page-table") return m_shadowPageTableTexture;

    if (key == CLodVsm::PhysicalPages) {
        return m_shadowPhysicalPagesTexture;
    }

    if (key.ToString() == "sarp.vsm.directional.physical-pages") return m_shadowPhysicalPagesTexture;

    if (key == CLodVsm::ClipmapInfo) {
        return m_shadowClipmapInfoBuffer;
    }

    if (key.ToString() == "sarp.vsm.directional.clipmap-info") return m_shadowClipmapInfoBuffer;

    if (key == CLodVsm::CompactMainCamera) {
        return m_shadowCompactMainCameraBuffer;
    }

    if (key.ToString() == "sarp.vsm.directional.main-camera") return m_shadowCompactMainCameraBuffer;

    if (key == CLodVsm::CompactShadowCameras) {
        return m_shadowCompactShadowCameraBuffer;
    }

    if (key.ToString() == "sarp.vsm.directional.shadow-cameras") return m_shadowCompactShadowCameraBuffer;

    if (key == CLodVsm::DirectionalPageViewInfo) {
        return m_shadowDirectionalPageViewInfoBuffer;
    }

    if (key.ToString() == "sarp.vsm.directional.page-view-info") return m_shadowDirectionalPageViewInfoBuffer;

    if (key == CLodVsm::PageMetadata) {
        return m_shadowPageMetadataBuffer;
    }

    if (key.ToString() == "sarp.vsm.directional.page-metadata") return m_shadowPageMetadataBuffer;

    if (key == CLodVsm::Stats) {
        return m_shadowStatsBuffer;
    }

    return nullptr;
}

std::vector<org::ResourceIdentifier> CLodShadowVariant::GetSupportedKeys()
{
    if (m_pipeline.Type() != CLodExtensionType::Shadow || !m_shadowProviderEnabled) {
        return {};
    }

    return {
        CLodVsm::PageTable,
        CLodVsm::PhysicalPages,
        CLodVsm::ClipmapInfo,
        CLodVsm::CompactMainCamera,
        CLodVsm::CompactShadowCameras,
        CLodVsm::DirectionalPageViewInfo,
        CLodVsm::PageMetadata,
        CLodVsm::Stats,
        org::ResourceIdentifier{ "sarp.vsm.directional.page-table" },
        org::ResourceIdentifier{ "sarp.vsm.directional.physical-pages" },
        org::ResourceIdentifier{ "sarp.vsm.directional.clipmap-info" },
        org::ResourceIdentifier{ "sarp.vsm.directional.main-camera" },
        org::ResourceIdentifier{ "sarp.vsm.directional.shadow-cameras" },
        org::ResourceIdentifier{ "sarp.vsm.directional.page-view-info" },
        org::ResourceIdentifier{ "sarp.vsm.directional.page-metadata" },
    };
}

uint32_t CLodShadowVariant::UpgradeUploadSlotCount()
{
    return std::min<uint32_t>(
        static_cast<uint32_t>(static_cast<uint8_t>(br::render::CLodTryGetIntSetting("numFramesInFlight").value())) + 1u, 8u);
}

void CLodShadowVariant::EnsureDirectionalVsmAtlas(ProducerPersistentState& persistent)
{
    const auto& traits = GetVariantTraits(CLodExtensionType::Shadow);
    auto& atlas = persistent.directionalVsm;
    const uint32_t backingResolution = CLodVirtualShadowGetConfiguredMaxBackingResolution();
    const uint32_t physicalPageCount = CLodVirtualShadowGetConfiguredMaxPhysicalPageCapacity();

    if (!atlas.pageTable) {
        auto pageTable = org::PixelBuffer::CreateSharedUnmaterialized(CreateVirtualShadowPageTableDescription());
        pageTable->SetName(MakeVariantResourceName(traits, "Virtual Shadow Page Table"));
        org::memory::SetResourceUsageHint(*pageTable, "Cluster LOD virtual shadow maps");
        atlas.pageTable = std::move(pageTable);
    }
    if (!atlas.physicalPages || !atlas.staticPhysicalPages || atlas.backingResolution != backingResolution ||
        atlas.physicalPageCount != physicalPageCount) {
        if (atlas.physicalPages) {
            spdlog::info("CLodShadow: new physical page atlas ({} -> {} backing resolution, {} -> {} pages)", atlas.backingResolution,
                backingResolution, atlas.physicalPageCount, physicalPageCount);
        }
        // New objects, never a resize: a graph still running holds the old ones until it retires.
        auto physicalPages = org::PixelBuffer::CreateSharedUnmaterialized(
            CreateVirtualShadowPhysicalPagesDescription(backingResolution, physicalPageCount));
        physicalPages->SetName(MakeVariantResourceName(traits, "Virtual Shadow Physical Pages"));
        org::memory::SetResourceUsageHint(*physicalPages, "Cluster LOD virtual shadow maps");
        auto staticPhysicalPages = org::PixelBuffer::CreateSharedUnmaterialized(
            CreateVirtualShadowPhysicalPagesDescription(backingResolution, physicalPageCount));
        staticPhysicalPages->SetName(MakeVariantResourceName(traits, "Virtual Shadow Static Physical Pages"));
        org::memory::SetResourceUsageHint(*staticPhysicalPages, "Cluster LOD virtual shadow maps");
        atlas.physicalPages = std::move(physicalPages);
        atlas.staticPhysicalPages = std::move(staticPhysicalPages);
        // The page metadata describes the physical pages: made again with them.
        auto pageMetadata = CreateAliasedUnmaterializedStructuredBuffer(
            physicalPageCount, sizeof(CLodVirtualShadowPhysicalPageMeta), true, false, false, false);
        pageMetadata->SetName(MakeVariantResourceName(traits, "Virtual Shadow Page Metadata Buffer"));
        org::memory::SetResourceUsageHint(*pageMetadata, "Cluster LOD virtual shadow maps");
        atlas.pageMetadata = std::move(pageMetadata);
        atlas.backingResolution = backingResolution;
        atlas.physicalPageCount = physicalPageCount;
        ++atlas.generation;
    }
    // What receivers in other epochs' graphs read (Shading's deferred shading, the alpha variant): the same objects in every
    // graph, so a graph built without Visibility's binds what the running Visibility graph writes. Fixed sizes, made once.
    const auto makeBuffer = [&](std::shared_ptr<org::Resource>& slot, uint32_t elements, uint32_t stride, const char* name) {
        if (slot) return;
        auto buffer = CreateAliasedUnmaterializedStructuredBuffer(elements, stride, true, false, false, false);
        buffer->SetName(MakeVariantResourceName(traits, name));
        org::memory::SetResourceUsageHint(*buffer, "Cluster LOD virtual shadow maps");
        slot = std::move(buffer);
    };
    // Slice rows, then view rows (CLodVirtualShadowClipInfoRowCount).
    makeBuffer(atlas.clipmapInfo, CLodVirtualShadowClipInfoRowCount, sizeof(CLodVirtualShadowClipmapInfo), "Virtual Shadow Clipmap Info Buffer");
    makeBuffer(atlas.mainCamera, 1, sizeof(CLodVirtualShadowMainCameraInfo), "Virtual Shadow Compact Main Camera Buffer");
    // One per slice; both slices of a local face hold that face's camera.
    makeBuffer(atlas.shadowCameras, CLodVirtualShadowMaxSliceCount, sizeof(CLodVirtualShadowCompactShadowCameraInfo),
        "Virtual Shadow Compact Shadow Camera Buffer");
    makeBuffer(atlas.pageViewInfo, CLodVirtualShadowMaxDirectionalPageViewInfoEntryCount(), sizeof(float) * 4u,
        "Virtual Shadow Directional Page View Info Buffer");
    makeBuffer(atlas.stats, 1, sizeof(CLodVirtualShadowStats), "Virtual Shadow Stats Buffer");
    if (atlas.upgradeUploadSlots.size() != UpgradeUploadSlotCount()) {
        atlas.upgradeUploadSlots.clear();
        for (uint32_t slotIndex = 0u; slotIndex < UpgradeUploadSlotCount(); ++slotIndex) {
            auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
                CLodVirtualShadowMaxInvalidationInputs,
                sizeof(CLodVirtualShadowUpgradeInvalidationInput),
                false,
                false,
                false,
                rhi::HeapType::Upload);
            buffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Upgrade Upload Slot " + std::to_string(slotIndex)));
            org::memory::SetResourceUsageHint(*buffer, "Cluster LOD virtual shadow maps");
            atlas.upgradeUploadSlots.push_back(std::move(buffer));
        }
    }
}

void CLodShadowVariant::InitializeResources()
{
    const auto& traits = GetVariantTraits(m_pipeline.Type());
    if (traits.type != CLodExtensionType::Shadow) {
        return;
    }

    const uint32_t maxShadowPhysicalPageCount = m_shadowMaxPhysicalPageCount;
    const uint32_t vsmExpandedRecordCapacity = m_shadowExpandedRecordCapacity;
    const uint32_t shadowAtlasPagesWide = CLodVirtualShadowPhysicalAtlasPagesWideFromPhysicalPageCount(
        maxShadowPhysicalPageCount,
        m_shadowBackingResolution);
    const uint32_t shadowAtlasPagesHigh = CLodVirtualShadowPhysicalAtlasPagesHighFromPhysicalPageCount(
        maxShadowPhysicalPageCount,
        m_shadowBackingResolution);
    const uint64_t shadowAtlasWidth =
        static_cast<uint64_t>(shadowAtlasPagesWide) *
        CLodVirtualShadowPhysicalPageSize;
    const uint64_t shadowAtlasHeight =
        static_cast<uint64_t>(shadowAtlasPagesHigh) *
        CLodVirtualShadowPhysicalPageSize;
    const uint64_t combinedAtlasBytes =
        shadowAtlasWidth * shadowAtlasHeight * sizeof(uint32_t) * 2u;

    spdlog::info(
        "{}Shadow sizing: backingResolution={} physicalAtlas={}x{} pages={} texture={}x{} atlasLayers=2 combinedAtlasMiB={:.2f} computeClusters={} expandedRecords={}",
        traits.resourcePrefix,
        m_shadowBackingResolution,
        shadowAtlasPagesWide,
        shadowAtlasPagesHigh,
        maxShadowPhysicalPageCount,
        shadowAtlasWidth,
        shadowAtlasHeight,
        static_cast<double>(combinedAtlasBytes) / (1024.0 * 1024.0),
        m_shadowComputeClusterCapacity,
        vsmExpandedRecordCapacity);

    // The atlas is the renderer's (EnsureDirectionalVsmAtlas, made for this build's settings): every graph binds the same
    // one. Without one that matches, this graph makes its own.
    const auto* atlas = m_pipeline.Options().directionalVsm.get();
    const bool atlasMatches = atlas && atlas->backingResolution == m_shadowBackingResolution &&
        atlas->physicalPageCount == maxShadowPhysicalPageCount;
    if (!atlasMatches) {
        spdlog::warn("{}Shadow: no persistent atlas for this build's settings; the graph makes its own", traits.resourcePrefix);
    }
    if (atlasMatches) {
        m_shadowPageTableTexture = std::dynamic_pointer_cast<org::PixelBuffer>(atlas->pageTable);
        m_shadowPhysicalPagesTexture = std::dynamic_pointer_cast<org::PixelBuffer>(atlas->physicalPages);
        m_shadowStaticPhysicalPagesTexture = std::dynamic_pointer_cast<org::PixelBuffer>(atlas->staticPhysicalPages);
    }
    if (!m_shadowPageTableTexture) {
        m_shadowPageTableTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateVirtualShadowPageTableDescription());
        m_shadowPageTableTexture->SetName(MakeVariantResourceName(traits, "Virtual Shadow Page Table"));
    }
    PublishCLodResource<CLodVirtualShadowPageTableTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowPageTableTexture);

    if (!m_shadowPhysicalPagesTexture) {
        m_shadowPhysicalPagesTexture = org::PixelBuffer::CreateSharedUnmaterialized(
            CreateVirtualShadowPhysicalPagesDescription(
                m_shadowBackingResolution,
                maxShadowPhysicalPageCount));
        m_shadowPhysicalPagesTexture->SetName(MakeVariantResourceName(traits, "Virtual Shadow Physical Pages"));
    }
    PublishCLodResource<CLodVirtualShadowPhysicalPagesTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowPhysicalPagesTexture);

    if (!m_shadowStaticPhysicalPagesTexture) {
        m_shadowStaticPhysicalPagesTexture =
            org::PixelBuffer::CreateSharedUnmaterialized(
                CreateVirtualShadowPhysicalPagesDescription(
                    m_shadowBackingResolution,
                    maxShadowPhysicalPageCount));
        m_shadowStaticPhysicalPagesTexture->SetName(
            MakeVariantResourceName(
                traits, "Virtual Shadow Static Physical Pages"));
    }
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_shadowStaticPhysicalPagesTexture);

    // The receiver-side buffers are the atlas's too (EnsureDirectionalVsmAtlas), or this graph's own without one.
    const auto atlasBuffer = [&](const std::shared_ptr<org::Resource>& resource) {
        return atlasMatches ? std::dynamic_pointer_cast<org::Buffer>(resource) : nullptr;
    };
    m_shadowPageMetadataBuffer = atlas ? atlasBuffer(atlas->pageMetadata) : nullptr;
    if (!m_shadowPageMetadataBuffer) {
        m_shadowPageMetadataBuffer = CreateAliasedUnmaterializedStructuredBuffer(
            maxShadowPhysicalPageCount,
            sizeof(CLodVirtualShadowPhysicalPageMeta),
            true,
            false,
            false,
            false);
        m_shadowPageMetadataBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Page Metadata Buffer"));
    }
    PublishCLodResource<CLodVirtualShadowPageMetadataTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowPageMetadataBuffer);

    m_shadowInvalidationInputsBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxInvalidationInputs,
        sizeof(CLodVirtualShadowInvalidationInput),
        false,
        false,
        false);
    m_shadowInvalidationInputsBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Invalidation Inputs Buffer"));
    PublishCLodResource<CLodVirtualShadowInvalidationInputsTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowInvalidationInputsBuffer);

    m_shadowInvalidationCountBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), false, false, false);
    m_shadowInvalidationCountBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Invalidation Count Buffer"));
    PublishCLodResource<CLodVirtualShadowInvalidationCountTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowInvalidationCountBuffer);

    m_shadowInvalidatedInstancesBitsetBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMovedInstanceBitWordCount(),
        sizeof(uint32_t),
        false,
        false,
        false);
    m_shadowInvalidatedInstancesBitsetBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Invalidated Instances Bitset Buffer"));

    // The upgrade upload slots are the atlas's too: CLod streaming maps them from its worker, and the same slots carry over
    // from one graph to the next. Streaming takes them through the build's binding at the attach
    // (RecordShadowStreamingResources).
    m_shadowUpgradeInvalidationUploadBuffers.clear();
    if (atlas && atlas->upgradeUploadSlots.size() == UpgradeUploadSlotCount()) {
        for (const auto& slot : atlas->upgradeUploadSlots) {
            if (auto buffer = std::dynamic_pointer_cast<org::Buffer>(slot)) m_shadowUpgradeInvalidationUploadBuffers.push_back(std::move(buffer));
        }
    }
    if (m_shadowUpgradeInvalidationUploadBuffers.size() != UpgradeUploadSlotCount()) {
        m_shadowUpgradeInvalidationUploadBuffers.clear();
        for (uint32_t slotIndex = 0u; slotIndex < UpgradeUploadSlotCount(); ++slotIndex) {
            auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
                CLodVirtualShadowMaxInvalidationInputs,
                sizeof(CLodVirtualShadowUpgradeInvalidationInput),
                false,
                false,
                false,
                rhi::HeapType::Upload);
            buffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Upgrade Upload Slot " + std::to_string(slotIndex)));
            m_shadowUpgradeInvalidationUploadBuffers.push_back(std::move(buffer));
        }
    }
    for (const auto& buffer : m_shadowUpgradeInvalidationUploadBuffers) {
        PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, buffer);
    }

    m_shadowPredictiveInvalidationCandidatesBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowPredictiveCandidateCapacity,
        sizeof(CLodVirtualShadowPredictiveInvalidationCandidate),
        true,
        false,
        false);
    m_shadowPredictiveInvalidationCandidatesBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Predictive Invalidation Candidates Buffer"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_shadowPredictiveInvalidationCandidatesBuffer);

    m_shadowPredictiveInvalidationCandidateCountBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    m_shadowPredictiveInvalidationCandidateCountBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Predictive Invalidation Candidate Count Buffer"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_shadowPredictiveInvalidationCandidateCountBuffer);

    m_shadowPredictiveRawPagesBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowPredictiveRawPageCapacity,
        sizeof(CLodVirtualShadowPredictedRawPage),
        true,
        false,
        false);
    m_shadowPredictiveRawPagesBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Predictive Raw Pages Buffer"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_shadowPredictiveRawPagesBuffer);

    m_shadowPredictiveRawPageCountBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    m_shadowPredictiveRawPageCountBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Predictive Raw Page Count Buffer"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_shadowPredictiveRawPageCountBuffer);

    m_shadowPredictedInvalidationScratchBitsetBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowFallbackDependencyHashCapacity,
        sizeof(uint64_t),
        true,
        false,
        false,
        true);
    m_shadowPredictedInvalidationScratchBitsetBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Predicted Invalidation Scratch Bitset Buffer"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_shadowPredictedInvalidationScratchBitsetBuffer);

    m_shadowPredictedInvalidationPagesBufferA = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowPredictedPageListCapacity(),
        sizeof(CLodVirtualShadowPredictedPage),
        true,
        false,
        false,
        false);
    m_shadowPredictedInvalidationPagesBufferA->SetName(MakeVariantResourceName(traits, "Virtual Shadow Predicted Invalidation Pages Buffer"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_shadowPredictedInvalidationPagesBufferA);

    m_shadowPredictedInvalidationPageCountBufferA = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false, false);
    m_shadowPredictedInvalidationPageCountBufferA->SetName(MakeVariantResourceName(traits, "Virtual Shadow Predicted Invalidation Page Count Buffer"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_shadowPredictedInvalidationPageCountBufferA);

    m_shadowAllocationRequestsBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxAllocationRequests,
        sizeof(CLodVirtualShadowPageAllocationRequest),
        true,
        false,
        false,
        true);
    m_shadowAllocationRequestsBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Allocation Requests Buffer"));
    PublishCLodResource<CLodVirtualShadowAllocationRequestsTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowAllocationRequestsBuffer);

    m_shadowAllocationCountBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    m_shadowAllocationCountBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Allocation Count Buffer"));
    PublishCLodResource<CLodVirtualShadowAllocationCountTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowAllocationCountBuffer);

    m_shadowAllocationIndirectArgsBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodReyesDispatchIndirectCommand), true, false, false);
    m_shadowAllocationIndirectArgsBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Allocation Indirect Args Buffer"));

    m_shadowMarkTileWorkBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkTileCount,
        sizeof(CLodVirtualShadowMarkTileWorkItem),
        true,
        false,
        false,
        true);
    m_shadowMarkTileWorkBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Mark Tile Work Buffer"));

    m_shadowMarkTileCountBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    m_shadowMarkTileCountBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Mark Tile Count Buffer"));

    m_shadowMarkTileIndirectArgsBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodReyesDispatchIndirectCommand), true, false, false);
    m_shadowMarkTileIndirectArgsBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Mark Tile Indirect Args Buffer"));

    m_shadowMarkedBlocksMaskBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkedBlockCount,
        sizeof(uint32_t),
        true,
        false,
        false,
        false);
    m_shadowMarkedBlocksMaskBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Marked Blocks Mask Buffer"));

    m_shadowMarkedBlocksListBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkedBlockCount,
        sizeof(uint32_t),
        true,
        false,
        false,
        false);
    m_shadowMarkedBlocksListBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Marked Blocks List Buffer"));

    m_shadowMarkedBlocksCountBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    m_shadowMarkedBlocksCountBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Marked Blocks Count Buffer"));

    const uint32_t receiverSubpageMode = static_cast<uint32_t>(br::render::CLodTryGetIntSetting(
        CLodDirectionalVirtualShadowReceiverSubpageModeSettingName).value());
    if (receiverSubpageMode == CLodVirtualShadowReceiverSubpageMode4x4 ||
        receiverSubpageMode == CLodVirtualShadowReceiverSubpageMode8x8) {
        m_shadowReceiverSubpageMaskBuffer =
            CreateAliasedUnmaterializedStructuredBuffer(
                CLodVirtualShadowMaxReceiverPageCount,
                receiverSubpageMode == CLodVirtualShadowReceiverSubpageMode8x8
                    ? sizeof(uint32_t) * 2u
                    : sizeof(uint32_t),
                true,
                false,
                false,
                false);
        m_shadowReceiverSubpageMaskBuffer->SetName(
            MakeVariantResourceName(
                traits,
                "Virtual Shadow Receiver Subpage Mask Buffer"));
    }

    m_shadowActiveBlockMetadataBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkedBlockCount,
        sizeof(uint32_t),
        true,
        false,
        false,
        false);
    m_shadowActiveBlockMetadataBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Active Block Metadata Buffer"));

    m_shadowDynamicActiveBlockMetadataBuffer =
        CreateAliasedUnmaterializedStructuredBuffer(
            CLodVirtualShadowMaxMarkedBlockCount,
            sizeof(uint32_t),
            true,
            false,
            false,
            false);
    m_shadowDynamicActiveBlockMetadataBuffer->SetName(
        MakeVariantResourceName(
            traits,
            "Virtual Shadow Dynamic Active Block Metadata Buffer"));

    m_shadowBlockClusterCoverageBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        m_shadowComputeClusterCapacity,
        sizeof(uint32_t),
        true,
        false,
        false,
        false);
    m_shadowBlockClusterCoverageBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Block Cluster Coverage Buffer"));

    m_shadowFreePhysicalPagesBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        maxShadowPhysicalPageCount,
        sizeof(uint32_t),
        true,
        false,
        false,
        false);
    m_shadowFreePhysicalPagesBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Free Physical Pages Buffer"));
    PublishCLodResource<CLodVirtualShadowFreePhysicalPagesTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowFreePhysicalPagesBuffer);

    m_shadowReusablePhysicalPagesBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        maxShadowPhysicalPageCount,
        sizeof(uint32_t),
        true,
        false,
        false,
        false);
    m_shadowReusablePhysicalPagesBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Reusable Physical Pages Buffer"));
    PublishCLodResource<CLodVirtualShadowReusablePhysicalPagesTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowReusablePhysicalPagesBuffer);

    m_shadowPageListHeaderBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodVirtualShadowPageListHeader), true, false, false, false);
    m_shadowPageListHeaderBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Page List Header Buffer"));
    PublishCLodResource<CLodVirtualShadowPageListHeaderTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowPageListHeaderBuffer);

    m_shadowDirtyPageFlagsBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowDirtyWordCount(maxShadowPhysicalPageCount),
        sizeof(uint32_t),
        true,
        false,
        false,
        false);
    m_shadowDirtyPageFlagsBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Dirty Page Flags Buffer"));
    PublishCLodResource<CLodVirtualShadowDirtyPageFlagsTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowDirtyPageFlagsBuffer);

    m_shadowDirtyPageHierarchyTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateVirtualShadowDirtyHierarchyDescription());
    m_shadowDirtyPageHierarchyTexture->SetName(MakeVariantResourceName(traits, "Virtual Shadow Dirty Hierarchy"));
    PublishCLodResource<CLodVirtualShadowDirtyHierarchyTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowDirtyPageHierarchyTexture);

    // Slice rows, then view rows (CLodVirtualShadowClipInfoRowCount).
    m_shadowClipmapInfoBuffer = atlas ? atlasBuffer(atlas->clipmapInfo) : nullptr;
    if (!m_shadowClipmapInfoBuffer) {
        m_shadowClipmapInfoBuffer = CreateAliasedUnmaterializedStructuredBuffer(
            CLodVirtualShadowClipInfoRowCount,
            sizeof(CLodVirtualShadowClipmapInfo),
            true,
            false,
            false,
            false);
        m_shadowClipmapInfoBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Clipmap Info Buffer"));
    }
    PublishCLodResource<CLodVirtualShadowClipmapInfoTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowClipmapInfoBuffer);

    m_shadowMarkClipmapDataBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxSupportedClipmapCount,
        sizeof(CLodVirtualShadowMarkClipmapData),
        true,
        false,
        false,
        false);
    m_shadowMarkClipmapDataBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Mark Clipmap Data Buffer"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_shadowMarkClipmapDataBuffer);

    m_shadowCompactMainCameraBuffer = atlas ? atlasBuffer(atlas->mainCamera) : nullptr;
    if (!m_shadowCompactMainCameraBuffer) {
        m_shadowCompactMainCameraBuffer = CreateAliasedUnmaterializedStructuredBuffer(
            1,
            sizeof(CLodVirtualShadowMainCameraInfo),
            true,
            false,
            false,
            false);
        m_shadowCompactMainCameraBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Compact Main Camera Buffer"));
    }

    // One per slice; both slices of a local face hold that face's camera.
    m_shadowCompactShadowCameraBuffer = atlas ? atlasBuffer(atlas->shadowCameras) : nullptr;
    if (!m_shadowCompactShadowCameraBuffer) {
        m_shadowCompactShadowCameraBuffer = CreateAliasedUnmaterializedStructuredBuffer(
            CLodVirtualShadowMaxSliceCount,
            sizeof(CLodVirtualShadowCompactShadowCameraInfo),
            true,
            false,
            false,
            false);
        m_shadowCompactShadowCameraBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Compact Shadow Camera Buffer"));
    }

    m_shadowDirectionalPageViewInfoBuffer = atlas ? atlasBuffer(atlas->pageViewInfo) : nullptr;
    if (!m_shadowDirectionalPageViewInfoBuffer) {
        m_shadowDirectionalPageViewInfoBuffer = CreateAliasedUnmaterializedStructuredBuffer(
            CLodVirtualShadowMaxDirectionalPageViewInfoEntryCount(),
            sizeof(float) * 4u,
            true,
            false,
            false,
            false);
        m_shadowDirectionalPageViewInfoBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Directional Page View Info Buffer"));
    }
    PublishCLodResource<CLodVirtualShadowDirectionalPageViewInfoTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowDirectionalPageViewInfoBuffer);

    m_shadowRuntimeStateBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodVirtualShadowRuntimeState), true, false, false);
    m_shadowRuntimeStateBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Runtime State Buffer"));
    PublishCLodResource<CLodVirtualShadowRuntimeStateTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowRuntimeStateBuffer);

    m_shadowStatsBuffer = atlas ? atlasBuffer(atlas->stats) : nullptr;
    if (!m_shadowStatsBuffer) {
        m_shadowStatsBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodVirtualShadowStats), true, false, false, true);
        m_shadowStatsBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Stats Buffer"));
    }
    PublishCLodResource<CLodVirtualShadowStatsTag>(m_pipeline.Options().buildContext.get(), traits, m_shadowStatsBuffer);

    m_vsmExpandedVisibleClustersBuffer = CreateAliasedUnmaterializedRawBuffer(
        static_cast<uint64_t>(vsmExpandedRecordCapacity) * PackedVisibleClusterStrideBytes,
        true,
        false);
    m_vsmExpandedVisibleClustersBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Expanded Visible Clusters Buffer"));

    m_vsmExpandedVisibleClustersBufferSw = m_vsmExpandedVisibleClustersBuffer;

    m_vsmExpandedVisibleClusterTransformIndicesBufferSw = CreateAliasedUnmaterializedStructuredBuffer(
        vsmExpandedRecordCapacity,
        CLodVisibleClusterSideBandStride,
        true,
        false,
        false,
        true);
    m_vsmExpandedVisibleClusterTransformIndicesBufferSw->SetName(MakeVariantResourceName(traits, "Virtual Shadow Expanded Visible Cluster Transform Indices Buffer SW"));

    m_shadowVirtualResourcesNeedReset = true;
}

void CLodShadowVariant::TagResourceUsages()
{
    auto tagBufferUsage = [](const std::shared_ptr<org::Buffer>& buffer, std::string_view usage) {
        if (buffer) {
            org::memory::SetResourceUsageHint(*buffer, std::string(usage));
        }
    };
    auto tagTextureUsage = [](const std::shared_ptr<org::PixelBuffer>& texture, std::string_view usage) {
        if (texture) {
            org::memory::SetResourceUsageHint(*texture, std::string(usage));
        }
    };

    tagTextureUsage(m_shadowPageTableTexture, "Cluster LOD virtual shadow maps");
    tagTextureUsage(m_shadowPhysicalPagesTexture, "Cluster LOD virtual shadow maps");
    tagTextureUsage(m_shadowStaticPhysicalPagesTexture, "Cluster LOD virtual shadow maps");
    tagTextureUsage(m_shadowDirtyPageHierarchyTexture, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowPageMetadataBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowInvalidationInputsBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowInvalidationCountBuffer, "Cluster LOD virtual shadow maps");
    for (const auto& buffer :
         m_shadowUpgradeInvalidationUploadBuffers) {
        tagBufferUsage(buffer, "Cluster LOD virtual shadow maps");
    }
    tagBufferUsage(m_shadowInvalidatedInstancesBitsetBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowPredictiveInvalidationCandidatesBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowPredictiveInvalidationCandidateCountBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowPredictiveRawPagesBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowPredictiveRawPageCountBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowPredictedInvalidationScratchBitsetBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowPredictedInvalidationPagesBufferA, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowPredictedInvalidationPageCountBufferA, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowAllocationRequestsBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowAllocationCountBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowAllocationIndirectArgsBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowMarkTileWorkBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowMarkTileCountBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowMarkTileIndirectArgsBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowMarkedBlocksMaskBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowMarkedBlocksListBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowMarkedBlocksCountBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowReceiverSubpageMaskBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowActiveBlockMetadataBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowDynamicActiveBlockMetadataBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowBlockClusterCoverageBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowFreePhysicalPagesBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowReusablePhysicalPagesBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowPageListHeaderBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowDirtyPageFlagsBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowClipmapInfoBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowMarkClipmapDataBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowCompactMainCameraBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowCompactShadowCameraBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowDirectionalPageViewInfoBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowRuntimeStateBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_shadowStatsBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_vsmExpandedVisibleClustersBuffer, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_vsmExpandedVisibleClustersBufferSw, "Cluster LOD virtual shadow maps");
    tagBufferUsage(m_vsmExpandedVisibleClusterTransformIndicesBufferSw, "Cluster LOD virtual shadow maps");
}
