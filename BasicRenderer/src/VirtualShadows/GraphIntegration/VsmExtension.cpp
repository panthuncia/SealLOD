#include "VirtualShadows/GraphIntegration/VsmExtension.h"

#include <algorithm>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include <BasicRenderer/Extensions/ProducerPersistentState.h>
#include "BasicRenderer/Extensions/VirtualGeometry/CLodAnchors.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"
#include "VirtualGeometry/GraphIntegration/CLodExtensionShared.h"
#include "VirtualGeometry/GraphIntegration/CLodManifest.h"
#include "VirtualGeometry/GraphIntegration/CLodStreamingShadowEvents.h"
#include "VirtualGeometry/Reyes/RenderPasses/ReyesCreateDispatchArgsPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapAdmitPagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapAllocatePagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapBuildActiveBlocksPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapBuildMarkTilesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapBuildPageListsPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapClearDirtyBitsPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapClearPagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapComposePagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapDeduplicatePredictedPagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapDirtyHierarchyPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapExpandPredictedPagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapFreeWrappedPagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapGatherStatsPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapInvalidatePagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapMarkPagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapResolveMarkedBlocksPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapSetupPass.h"

namespace {

// The VSM keeps the shadow variant's names until it leaves BasicRenderer: pass and resource names are what telemetry, captures
// and writers (SARP grass) know it by.
const CLodVariantTraits& Traits()
{
    return GetVariantTraits(CLodExtensionType::Shadow);
}

std::string PassName(std::string_view suffix)
{
    return MakeVariantPassName(Traits(), suffix);
}

std::string ResourceName(std::string_view suffix)
{
    return MakeVariantResourceName(Traits(), suffix);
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

} // namespace

// ---- VirtualShadowMapBuild

VirtualShadowMapBuild::VirtualShadowMapBuild(VirtualShadowMapBuildOptions options)
    : m_options(std::move(options))
{}

const VsmResources& VirtualShadowMapBuild::Resources()
{
    std::call_once(m_resourcesMade, [this] { MakeResources(); });
    return m_resources;
}

vsm::Anchors VirtualShadowMapBuild::Anchors()
{
    // Writers prepare after the wrapped pages are freed, draw once the pages are allocated, cleared and their active blocks
    // built (the prelude's last pass), and are done before the fallback pages are finalized; the compose ends the VSM's frame.
    return vsm::Anchors{
        .prepare = PassName("VirtualShadowFreeWrappedPagesPass"),
        .rasterBegin = PassName("VirtualShadowDirtyHierarchyPass"),
        .rasterEnd = PassName("VirtualShadowFinalizeFallbackPagesPass"),
        .finalize = PassName("VirtualShadowComposePagesPass"),
    };
}

vsm::WriterContext VirtualShadowMapBuild::MakeWriterContext()
{
    const auto& resources = Resources();
    vsm::WriterContext context{};
    context.pageTable = resources.pageTable;
    context.staticPhysicalPages = resources.staticPhysicalPages;
    context.dynamicPhysicalPages = resources.physicalPages;
    context.clipmapInfo = resources.clipmapInfo;
    context.compactShadowCameras = resources.compactShadowCameras;
    context.staticActiveBlockMetadata = resources.activeBlockMetadata;
    context.dynamicActiveBlockMetadata = resources.dynamicActiveBlockMetadata;
    context.directionalPageViews = resources.directionalPageViewInfo;
    context.statistics = resources.stats;
    if (const auto& writers = m_options.writers) {
        context.invalidationQueue = writers->GetInvalidationQueue();
        context.state = writers->GetState();
    }
    else {
        context.state = CLodVirtualShadowDefaultState();
    }
    context.anchors = Anchors();
    return context;
}

bool VirtualShadowMapBuild::TakeResetRequest() noexcept
{
    return std::exchange(m_resetRequested, false);
}

void VirtualShadowMapBuild::MakeResources()
{
    const auto& traits = Traits();
    clod::CLodBuildContext* const diagnostics = m_options.buildContext.get();
    auto& r = m_resources;
    r.providerEnabled = br::render::CLodTryGetBoolSetting("enableShadows").value();
    r.backingResolution = CLodVirtualShadowGetConfiguredMaxBackingResolution();
    r.maxPhysicalPageCount = CLodVirtualShadowGetConfiguredMaxPhysicalPageCapacity();

    const uint32_t maxShadowPhysicalPageCount = r.maxPhysicalPageCount;
    const uint32_t shadowAtlasPagesWide = CLodVirtualShadowPhysicalAtlasPagesWideFromPhysicalPageCount(
        maxShadowPhysicalPageCount,
        r.backingResolution);
    const uint32_t shadowAtlasPagesHigh = CLodVirtualShadowPhysicalAtlasPagesHighFromPhysicalPageCount(
        maxShadowPhysicalPageCount,
        r.backingResolution);
    const uint64_t shadowAtlasWidth = static_cast<uint64_t>(shadowAtlasPagesWide) * CLodVirtualShadowPhysicalPageSize;
    const uint64_t shadowAtlasHeight = static_cast<uint64_t>(shadowAtlasPagesHigh) * CLodVirtualShadowPhysicalPageSize;
    const uint64_t combinedAtlasBytes = shadowAtlasWidth * shadowAtlasHeight * sizeof(uint32_t) * 2u;
    spdlog::info(
        "{}Shadow sizing: backingResolution={} physicalAtlas={}x{} pages={} texture={}x{} atlasLayers=2 combinedAtlasMiB={:.2f}",
        traits.resourcePrefix,
        r.backingResolution,
        shadowAtlasPagesWide,
        shadowAtlasPagesHigh,
        maxShadowPhysicalPageCount,
        shadowAtlasWidth,
        shadowAtlasHeight,
        static_cast<double>(combinedAtlasBytes) / (1024.0 * 1024.0));

    // The atlas is the renderer's (EnsureDirectionalAtlas, made for this build's settings): every graph binds the same one.
    // Without one that matches, this graph makes its own.
    const auto* atlas = m_options.directionalVsm.get();
    const bool atlasMatches = atlas && atlas->backingResolution == r.backingResolution &&
        atlas->physicalPageCount == maxShadowPhysicalPageCount;
    if (!atlasMatches) {
        spdlog::warn("{}Shadow: no persistent atlas for this build's settings; the graph makes its own", traits.resourcePrefix);
    }
    if (atlasMatches) {
        r.pageTable = std::dynamic_pointer_cast<org::PixelBuffer>(atlas->pageTable);
        r.physicalPages = std::dynamic_pointer_cast<org::PixelBuffer>(atlas->physicalPages);
        r.staticPhysicalPages = std::dynamic_pointer_cast<org::PixelBuffer>(atlas->staticPhysicalPages);
    }
    if (!r.pageTable) {
        r.pageTable = org::PixelBuffer::CreateSharedUnmaterialized(CreateVirtualShadowPageTableDescription());
        r.pageTable->SetName(ResourceName("Virtual Shadow Page Table"));
    }
    PublishCLodResource<CLodVirtualShadowPageTableTag>(diagnostics, traits, r.pageTable);

    if (!r.physicalPages) {
        r.physicalPages = org::PixelBuffer::CreateSharedUnmaterialized(
            CreateVirtualShadowPhysicalPagesDescription(r.backingResolution, maxShadowPhysicalPageCount));
        r.physicalPages->SetName(ResourceName("Virtual Shadow Physical Pages"));
    }
    PublishCLodResource<CLodVirtualShadowPhysicalPagesTag>(diagnostics, traits, r.physicalPages);

    if (!r.staticPhysicalPages) {
        r.staticPhysicalPages = org::PixelBuffer::CreateSharedUnmaterialized(
            CreateVirtualShadowPhysicalPagesDescription(r.backingResolution, maxShadowPhysicalPageCount));
        r.staticPhysicalPages->SetName(ResourceName("Virtual Shadow Static Physical Pages"));
    }
    PublishCLodResource(diagnostics, traits, r.staticPhysicalPages);

    // The receiver-side buffers are the atlas's too (EnsureDirectionalAtlas), or this graph's own without one.
    const auto atlasBuffer = [&](const std::shared_ptr<org::Resource>& resource) {
        return atlasMatches ? std::dynamic_pointer_cast<org::Buffer>(resource) : nullptr;
    };
    r.pageMetadata = atlas ? atlasBuffer(atlas->pageMetadata) : nullptr;
    if (!r.pageMetadata) {
        r.pageMetadata = CreateAliasedUnmaterializedStructuredBuffer(
            maxShadowPhysicalPageCount, sizeof(CLodVirtualShadowPhysicalPageMeta), true, false, false, false);
        r.pageMetadata->SetName(ResourceName("Virtual Shadow Page Metadata Buffer"));
    }
    PublishCLodResource<CLodVirtualShadowPageMetadataTag>(diagnostics, traits, r.pageMetadata);

    r.invalidationInputs = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxInvalidationInputs, sizeof(CLodVirtualShadowInvalidationInput), false, false, false);
    r.invalidationInputs->SetName(ResourceName("Virtual Shadow Invalidation Inputs Buffer"));
    PublishCLodResource<CLodVirtualShadowInvalidationInputsTag>(diagnostics, traits, r.invalidationInputs);

    r.invalidationCount = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), false, false, false);
    r.invalidationCount->SetName(ResourceName("Virtual Shadow Invalidation Count Buffer"));
    PublishCLodResource<CLodVirtualShadowInvalidationCountTag>(diagnostics, traits, r.invalidationCount);

    r.invalidatedInstancesBitset = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMovedInstanceBitWordCount(), sizeof(uint32_t), false, false, false);
    r.invalidatedInstancesBitset->SetName(ResourceName("Virtual Shadow Invalidated Instances Bitset Buffer"));

    // The upgrade upload slots are the atlas's too: CLod streaming maps them from its worker, and the same slots carry over
    // from one graph to the next. Streaming takes them through the build's binding at the attach
    // (RecordShadowStreamingResources).
    if (atlas && atlas->upgradeUploadSlots.size() == VsmExtension::UpgradeUploadSlotCount()) {
        for (const auto& slot : atlas->upgradeUploadSlots) {
            if (auto buffer = std::dynamic_pointer_cast<org::Buffer>(slot)) r.upgradeUploadBuffers.push_back(std::move(buffer));
        }
    }
    if (r.upgradeUploadBuffers.size() != VsmExtension::UpgradeUploadSlotCount()) {
        r.upgradeUploadBuffers.clear();
        for (uint32_t slotIndex = 0u; slotIndex < VsmExtension::UpgradeUploadSlotCount(); ++slotIndex) {
            auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
                CLodVirtualShadowMaxInvalidationInputs,
                sizeof(CLodVirtualShadowUpgradeInvalidationInput),
                false,
                false,
                false,
                rhi::HeapType::Upload);
            buffer->SetName(ResourceName("Virtual Shadow Upgrade Upload Slot " + std::to_string(slotIndex)));
            r.upgradeUploadBuffers.push_back(std::move(buffer));
        }
    }
    for (const auto& buffer : r.upgradeUploadBuffers) {
        PublishCLodResource(diagnostics, traits, buffer);
    }

    r.predictiveCandidates = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowPredictiveCandidateCapacity, sizeof(CLodVirtualShadowPredictiveInvalidationCandidate), true, false, false);
    r.predictiveCandidates->SetName(ResourceName("Virtual Shadow Predictive Invalidation Candidates Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictiveCandidates);

    r.predictiveCandidateCount = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    r.predictiveCandidateCount->SetName(ResourceName("Virtual Shadow Predictive Invalidation Candidate Count Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictiveCandidateCount);

    r.predictiveRawPages = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowPredictiveRawPageCapacity, sizeof(CLodVirtualShadowPredictedRawPage), true, false, false);
    r.predictiveRawPages->SetName(ResourceName("Virtual Shadow Predictive Raw Pages Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictiveRawPages);

    r.predictiveRawPageCount = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    r.predictiveRawPageCount->SetName(ResourceName("Virtual Shadow Predictive Raw Page Count Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictiveRawPageCount);

    r.predictedScratchBitset = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowFallbackDependencyHashCapacity, sizeof(uint64_t), true, false, false, true);
    r.predictedScratchBitset->SetName(ResourceName("Virtual Shadow Predicted Invalidation Scratch Bitset Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictedScratchBitset);

    r.predictedPages = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowPredictedPageListCapacity(), sizeof(CLodVirtualShadowPredictedPage), true, false, false, false);
    r.predictedPages->SetName(ResourceName("Virtual Shadow Predicted Invalidation Pages Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictedPages);

    r.predictedPageCount = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false, false);
    r.predictedPageCount->SetName(ResourceName("Virtual Shadow Predicted Invalidation Page Count Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictedPageCount);

    r.allocationRequests = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxAllocationRequests, sizeof(CLodVirtualShadowPageAllocationRequest), true, false, false, true);
    r.allocationRequests->SetName(ResourceName("Virtual Shadow Allocation Requests Buffer"));
    PublishCLodResource<CLodVirtualShadowAllocationRequestsTag>(diagnostics, traits, r.allocationRequests);

    r.allocationCount = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    r.allocationCount->SetName(ResourceName("Virtual Shadow Allocation Count Buffer"));
    PublishCLodResource<CLodVirtualShadowAllocationCountTag>(diagnostics, traits, r.allocationCount);

    r.allocationIndirectArgs = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodReyesDispatchIndirectCommand), true, false, false);
    r.allocationIndirectArgs->SetName(ResourceName("Virtual Shadow Allocation Indirect Args Buffer"));

    r.markTileWork = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkTileCount, sizeof(CLodVirtualShadowMarkTileWorkItem), true, false, false, true);
    r.markTileWork->SetName(ResourceName("Virtual Shadow Mark Tile Work Buffer"));

    r.markTileCount = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    r.markTileCount->SetName(ResourceName("Virtual Shadow Mark Tile Count Buffer"));

    r.markTileIndirectArgs = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodReyesDispatchIndirectCommand), true, false, false);
    r.markTileIndirectArgs->SetName(ResourceName("Virtual Shadow Mark Tile Indirect Args Buffer"));

    r.markedBlocksMask = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkedBlockCount, sizeof(uint32_t), true, false, false, false);
    r.markedBlocksMask->SetName(ResourceName("Virtual Shadow Marked Blocks Mask Buffer"));

    r.markedBlocksList = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkedBlockCount, sizeof(uint32_t), true, false, false, false);
    r.markedBlocksList->SetName(ResourceName("Virtual Shadow Marked Blocks List Buffer"));

    r.markedBlocksCount = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    r.markedBlocksCount->SetName(ResourceName("Virtual Shadow Marked Blocks Count Buffer"));

    const uint32_t receiverSubpageMode = static_cast<uint32_t>(br::render::CLodTryGetIntSetting(
        CLodDirectionalVirtualShadowReceiverSubpageModeSettingName).value());
    if (receiverSubpageMode == CLodVirtualShadowReceiverSubpageMode4x4 ||
        receiverSubpageMode == CLodVirtualShadowReceiverSubpageMode8x8) {
        r.receiverSubpageMask = CreateAliasedUnmaterializedStructuredBuffer(
            CLodVirtualShadowMaxReceiverPageCount,
            receiverSubpageMode == CLodVirtualShadowReceiverSubpageMode8x8 ? sizeof(uint32_t) * 2u : sizeof(uint32_t),
            true,
            false,
            false,
            false);
        r.receiverSubpageMask->SetName(ResourceName("Virtual Shadow Receiver Subpage Mask Buffer"));
    }

    r.activeBlockMetadata = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkedBlockCount, sizeof(uint32_t), true, false, false, false);
    r.activeBlockMetadata->SetName(ResourceName("Virtual Shadow Active Block Metadata Buffer"));

    r.dynamicActiveBlockMetadata = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkedBlockCount, sizeof(uint32_t), true, false, false, false);
    r.dynamicActiveBlockMetadata->SetName(ResourceName("Virtual Shadow Dynamic Active Block Metadata Buffer"));

    r.freePhysicalPages = CreateAliasedUnmaterializedStructuredBuffer(
        maxShadowPhysicalPageCount, sizeof(uint32_t), true, false, false, false);
    r.freePhysicalPages->SetName(ResourceName("Virtual Shadow Free Physical Pages Buffer"));
    PublishCLodResource<CLodVirtualShadowFreePhysicalPagesTag>(diagnostics, traits, r.freePhysicalPages);

    r.reusablePhysicalPages = CreateAliasedUnmaterializedStructuredBuffer(
        maxShadowPhysicalPageCount, sizeof(uint32_t), true, false, false, false);
    r.reusablePhysicalPages->SetName(ResourceName("Virtual Shadow Reusable Physical Pages Buffer"));
    PublishCLodResource<CLodVirtualShadowReusablePhysicalPagesTag>(diagnostics, traits, r.reusablePhysicalPages);

    r.pageListHeader = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodVirtualShadowPageListHeader), true, false, false, false);
    r.pageListHeader->SetName(ResourceName("Virtual Shadow Page List Header Buffer"));
    PublishCLodResource<CLodVirtualShadowPageListHeaderTag>(diagnostics, traits, r.pageListHeader);

    r.dirtyPageFlags = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowDirtyWordCount(maxShadowPhysicalPageCount), sizeof(uint32_t), true, false, false, false);
    r.dirtyPageFlags->SetName(ResourceName("Virtual Shadow Dirty Page Flags Buffer"));
    PublishCLodResource<CLodVirtualShadowDirtyPageFlagsTag>(diagnostics, traits, r.dirtyPageFlags);

    r.dirtyPageHierarchy = org::PixelBuffer::CreateSharedUnmaterialized(CreateVirtualShadowDirtyHierarchyDescription());
    r.dirtyPageHierarchy->SetName(ResourceName("Virtual Shadow Dirty Hierarchy"));
    PublishCLodResource<CLodVirtualShadowDirtyHierarchyTag>(diagnostics, traits, r.dirtyPageHierarchy);

    // Slice rows, then view rows (CLodVirtualShadowClipInfoRowCount).
    r.clipmapInfo = atlas ? atlasBuffer(atlas->clipmapInfo) : nullptr;
    if (!r.clipmapInfo) {
        r.clipmapInfo = CreateAliasedUnmaterializedStructuredBuffer(
            CLodVirtualShadowClipInfoRowCount, sizeof(CLodVirtualShadowClipmapInfo), true, false, false, false);
        r.clipmapInfo->SetName(ResourceName("Virtual Shadow Clipmap Info Buffer"));
    }
    PublishCLodResource<CLodVirtualShadowClipmapInfoTag>(diagnostics, traits, r.clipmapInfo);

    r.markClipmapData = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxSupportedClipmapCount, sizeof(CLodVirtualShadowMarkClipmapData), true, false, false, false);
    r.markClipmapData->SetName(ResourceName("Virtual Shadow Mark Clipmap Data Buffer"));
    PublishCLodResource(diagnostics, traits, r.markClipmapData);

    r.compactMainCamera = atlas ? atlasBuffer(atlas->mainCamera) : nullptr;
    if (!r.compactMainCamera) {
        r.compactMainCamera = CreateAliasedUnmaterializedStructuredBuffer(
            1, sizeof(CLodVirtualShadowMainCameraInfo), true, false, false, false);
        r.compactMainCamera->SetName(ResourceName("Virtual Shadow Compact Main Camera Buffer"));
    }

    // One per slice; both slices of a local face hold that face's camera.
    r.compactShadowCameras = atlas ? atlasBuffer(atlas->shadowCameras) : nullptr;
    if (!r.compactShadowCameras) {
        r.compactShadowCameras = CreateAliasedUnmaterializedStructuredBuffer(
            CLodVirtualShadowMaxSliceCount, sizeof(CLodVirtualShadowCompactShadowCameraInfo), true, false, false, false);
        r.compactShadowCameras->SetName(ResourceName("Virtual Shadow Compact Shadow Camera Buffer"));
    }

    r.directionalPageViewInfo = atlas ? atlasBuffer(atlas->pageViewInfo) : nullptr;
    if (!r.directionalPageViewInfo) {
        r.directionalPageViewInfo = CreateAliasedUnmaterializedStructuredBuffer(
            CLodVirtualShadowMaxDirectionalPageViewInfoEntryCount(), sizeof(float) * 4u, true, false, false, false);
        r.directionalPageViewInfo->SetName(ResourceName("Virtual Shadow Directional Page View Info Buffer"));
    }
    PublishCLodResource<CLodVirtualShadowDirectionalPageViewInfoTag>(diagnostics, traits, r.directionalPageViewInfo);

    r.runtimeState = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodVirtualShadowRuntimeState), true, false, false);
    r.runtimeState->SetName(ResourceName("Virtual Shadow Runtime State Buffer"));
    PublishCLodResource<CLodVirtualShadowRuntimeStateTag>(diagnostics, traits, r.runtimeState);

    r.stats = atlas ? atlasBuffer(atlas->stats) : nullptr;
    if (!r.stats) {
        r.stats = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodVirtualShadowStats), true, false, false, true);
        r.stats->SetName(ResourceName("Virtual Shadow Stats Buffer"));
    }
    PublishCLodResource<CLodVirtualShadowStatsTag>(diagnostics, traits, r.stats);

    // Usage hints for the memory introspection.
    const auto tag = [](const auto& resource) {
        if (resource) org::memory::SetResourceUsageHint(*resource, "Cluster LOD virtual shadow maps");
    };
    for (const auto& texture : { r.pageTable, r.physicalPages, r.staticPhysicalPages, r.dirtyPageHierarchy }) {
        tag(texture);
    }
    for (const auto& buffer : {
             r.pageMetadata, r.invalidationInputs,
             r.invalidationCount, r.invalidatedInstancesBitset, r.predictiveCandidates, r.predictiveCandidateCount,
             r.predictiveRawPages, r.predictiveRawPageCount, r.predictedScratchBitset, r.predictedPages, r.predictedPageCount,
             r.allocationRequests, r.allocationCount, r.allocationIndirectArgs, r.markTileWork, r.markTileCount,
             r.markTileIndirectArgs, r.markedBlocksMask, r.markedBlocksList, r.markedBlocksCount, r.receiverSubpageMask,
             r.activeBlockMetadata, r.dynamicActiveBlockMetadata, r.freePhysicalPages, r.reusablePhysicalPages,
             r.pageListHeader, r.dirtyPageFlags, r.clipmapInfo, r.markClipmapData, r.compactMainCamera,
             r.compactShadowCameras, r.directionalPageViewInfo, r.runtimeState, r.stats }) {
        tag(buffer);
    }
    for (const auto& buffer : r.upgradeUploadBuffers) tag(buffer);
}

// ---- VsmExtension

uint32_t VsmExtension::UpgradeUploadSlotCount()
{
    return std::min<uint32_t>(
        static_cast<uint32_t>(static_cast<uint8_t>(br::render::CLodTryGetIntSetting("numFramesInFlight").value())) + 1u, 8u);
}

void VsmExtension::EnsureDirectionalAtlas(ProducerPersistentState& persistent)
{
    auto& atlas = persistent.directionalVsm;
    const uint32_t backingResolution = CLodVirtualShadowGetConfiguredMaxBackingResolution();
    const uint32_t physicalPageCount = CLodVirtualShadowGetConfiguredMaxPhysicalPageCapacity();

    if (!atlas.pageTable) {
        auto pageTable = org::PixelBuffer::CreateSharedUnmaterialized(CreateVirtualShadowPageTableDescription());
        pageTable->SetName(ResourceName("Virtual Shadow Page Table"));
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
        physicalPages->SetName(ResourceName("Virtual Shadow Physical Pages"));
        org::memory::SetResourceUsageHint(*physicalPages, "Cluster LOD virtual shadow maps");
        auto staticPhysicalPages = org::PixelBuffer::CreateSharedUnmaterialized(
            CreateVirtualShadowPhysicalPagesDescription(backingResolution, physicalPageCount));
        staticPhysicalPages->SetName(ResourceName("Virtual Shadow Static Physical Pages"));
        org::memory::SetResourceUsageHint(*staticPhysicalPages, "Cluster LOD virtual shadow maps");
        atlas.physicalPages = std::move(physicalPages);
        atlas.staticPhysicalPages = std::move(staticPhysicalPages);
        // The page metadata describes the physical pages: made again with them.
        auto pageMetadata = CreateAliasedUnmaterializedStructuredBuffer(
            physicalPageCount, sizeof(CLodVirtualShadowPhysicalPageMeta), true, false, false, false);
        pageMetadata->SetName(ResourceName("Virtual Shadow Page Metadata Buffer"));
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
        buffer->SetName(ResourceName(name));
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
            buffer->SetName(ResourceName("Virtual Shadow Upgrade Upload Slot " + std::to_string(slotIndex)));
            org::memory::SetResourceUsageHint(*buffer, "Cluster LOD virtual shadow maps");
            atlas.upgradeUploadSlots.push_back(std::move(buffer));
        }
    }
}

VsmExtension::VsmExtension(std::shared_ptr<VirtualShadowMapBuild> build)
    : m_build(std::move(build))
{
    if (!m_build) throw std::invalid_argument("VsmExtension needs a VirtualShadowMapBuild");
    m_build->Resources();
}

VsmExtension::~VsmExtension() = default;

const org::ModuleManifest* VsmExtension::GetManifest() const
{
    static const org::ModuleManifest manifest = clod::MakeCLodManifest(clod::CLodManifestRole::Shadow);
    return &manifest;
}

std::shared_ptr<const clod::ICLodInstanceChanges> VsmExtension::MovedShadowCasters() const
{
    // The build's (made once on the host's render thread). Without one in the build's context, the host's default, which builds
    // its query here and so needs the render thread.
    if (const auto& context = m_build->Options().buildContext; context && context->InBuild()) {
        if (const auto& moved = context->GetInputs().movedShadowCasters) {
            return moved;
        }
    }
    return br::render::CLodDefaultMovedShadowCasters();
}

void VsmExtension::PrepareForBuild(org::RenderGraph& rg)
{
    rg.RegisterProvider(this);
}

void VsmExtension::GatherStructuralPasses(org::RenderGraph&, std::vector<org::ExternalPassDesc>& outPasses)
{
    const auto& link = m_build->CLodLink();
    if (!link.gathered) {
        throw std::logic_error("VsmExtension gathered before the CLod shadow variant: register VirtualShadows after CLodShadow");
    }
    AppendPrelude(outPasses);
    if (link.lastRasterPass.empty()) {
        return;
    }
    const std::string lastWriterPass = AppendWriterRasterPasses(outPasses, link.lastRasterPass);
    AppendTail(outPasses, lastWriterPass);
}

void VsmExtension::AppendPrelude(std::vector<org::ExternalPassDesc>& outPasses)
{
    const auto& r = m_build->Resources();
    const auto& writers = m_build->Options().writers;

    const std::string shadowSetupPassName = PassName("VirtualShadowSetupPass");
    auto shadowSetupPassDesc = org::ExternalPassDesc::Compute(
        shadowSetupPassName,
        std::make_shared<VirtualShadowMapSetupPass>(
            r.pageTable,
            r.pageMetadata,
            r.allocationCount,
            r.dirtyPageFlags,
            r.clipmapInfo,
            r.markClipmapData,
            r.compactMainCamera,
            r.compactShadowCameras,
            r.stats,
            r.runtimeState,
            r.predictiveCandidateCount,
            writers,
            m_build->TakeResetRequest()));
    shadowSetupPassDesc.At(org::ExternalInsertPoint::After(std::string(clod::CLodAnchorPassName(clod::kAnchorStreamingBegin))));
    outPasses.push_back(std::move(shadowSetupPassDesc));

    const std::string shadowFreeWrappedPagesPassName = PassName("VirtualShadowFreeWrappedPagesPass");
    auto shadowFreeWrappedPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowFreeWrappedPagesPassName,
        std::make_shared<VirtualShadowMapFreeWrappedPagesPass>(r.pageTable, r.pageMetadata, r.clipmapInfo, r.stats));
    shadowFreeWrappedPagesPassDesc.At(org::ExternalInsertPoint::After(shadowSetupPassName));
    outPasses.push_back(std::move(shadowFreeWrappedPagesPassDesc));

    const std::string shadowInvalidatePagesPassName = PassName("VirtualShadowInvalidatePagesPass");
    std::string invalidateAfterPassName = shadowFreeWrappedPagesPassName;
    if (writers && !writers->Empty()) {
        vsm::PassBuilder preparationBuilder(outPasses, shadowFreeWrappedPagesPassName, shadowInvalidatePagesPassName);
        writers->GatherPreparation(m_build->MakeWriterContext(), preparationBuilder);
        invalidateAfterPassName = preparationBuilder.LastPassName();
    }
    auto shadowInvalidatePagesPassDesc = org::ExternalPassDesc::Compute(
        shadowInvalidatePagesPassName,
        std::make_shared<VirtualShadowMapInvalidatePagesPass>(
            r.invalidationInputs,
            r.invalidationCount,
            r.invalidatedInstancesBitset,
            r.clipmapInfo,
            r.pageTable,
            r.dirtyPageFlags,
            r.pageMetadata,
            r.directionalPageViewInfo,
            r.stats,
            MovedShadowCasters(),
            writers ? writers->GetInvalidationQueue() : nullptr));
    shadowInvalidatePagesPassDesc.At(org::ExternalInsertPoint::After(invalidateAfterPassName));
    outPasses.push_back(std::move(shadowInvalidatePagesPassDesc));

    const std::string shadowMarkPagesPassName = PassName("VirtualShadowMarkPagesPass");
    const std::string shadowBuildMarkTilesPassName = PassName("VirtualShadowBuildMarkTilesPass");
    auto shadowBuildMarkTilesPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildMarkTilesPassName,
        std::make_shared<VirtualShadowMapBuildMarkTilesPass>(r.markTileWork, r.markTileCount));
    shadowBuildMarkTilesPassDesc.At(org::ExternalInsertPoint::After(shadowInvalidatePagesPassName));
    outPasses.push_back(std::move(shadowBuildMarkTilesPassDesc));

    const std::string shadowBuildMarkTileDispatchArgsPassName = PassName("VirtualShadowBuildMarkTileDispatchArgsPass");
    auto shadowBuildMarkTileDispatchArgsPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildMarkTileDispatchArgsPassName,
        std::make_shared<ReyesCreateDispatchArgsPass>(
            r.markTileCount,
            r.markTileIndirectArgs,
            nullptr,
            128u,
            CLodVirtualShadowMaxMarkTileCount));
    shadowBuildMarkTileDispatchArgsPassDesc.At(org::ExternalInsertPoint::After(shadowBuildMarkTilesPassName));
    outPasses.push_back(std::move(shadowBuildMarkTileDispatchArgsPassDesc));

    auto shadowMarkPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowMarkPagesPassName,
        std::make_shared<VirtualShadowMapMarkPagesPass>(
            r.markTileWork,
            r.markTileCount,
            r.markTileIndirectArgs,
            r.markClipmapData,
            r.markedBlocksMask,
            r.markedBlocksList,
            r.markedBlocksCount,
            r.receiverSubpageMask));
    shadowMarkPagesPassDesc.At(org::ExternalInsertPoint::After(shadowBuildMarkTileDispatchArgsPassName));
    shadowMarkPagesPassDesc.preferredQueueKind = org::QueueKind::Graphics;
    outPasses.push_back(std::move(shadowMarkPagesPassDesc));

    const std::string shadowResolveMarkedBlocksPassName = PassName("VirtualShadowResolveMarkedBlocksPass");
    auto shadowResolveMarkedBlocksPassDesc = org::ExternalPassDesc::Compute(
        shadowResolveMarkedBlocksPassName,
        std::make_shared<VirtualShadowMapResolveMarkedBlocksPass>(
            r.markedBlocksMask,
            r.markedBlocksList,
            r.markedBlocksCount,
            r.allocationRequests,
            r.allocationCount,
            r.markClipmapData,
            r.pageTable,
            r.dirtyPageFlags,
            r.directionalPageViewInfo,
            r.stats));
    shadowResolveMarkedBlocksPassDesc.At(org::ExternalInsertPoint::After(shadowMarkPagesPassName));
    shadowResolveMarkedBlocksPassDesc.preferredQueueKind = org::QueueKind::Graphics;
    outPasses.push_back(std::move(shadowResolveMarkedBlocksPassDesc));

    const std::string shadowBuildPageListsPassName = PassName("VirtualShadowBuildPageListsPass");
    auto shadowBuildPageListsPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildPageListsPassName,
        std::make_shared<VirtualShadowMapBuildPageListsPass>(
            r.pageTable,
            r.pageMetadata,
            r.allocationCount,
            r.freePhysicalPages,
            r.reusablePhysicalPages,
            r.pageListHeader));
    shadowBuildPageListsPassDesc.At(org::ExternalInsertPoint::After(shadowResolveMarkedBlocksPassName));
    outPasses.push_back(std::move(shadowBuildPageListsPassDesc));

    const std::string shadowBuildDispatchArgsPassName = PassName("VirtualShadowBuildAllocationDispatchArgsPass");
    auto shadowBuildDispatchArgsPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildDispatchArgsPassName,
        std::make_shared<ReyesCreateDispatchArgsPass>(
            r.allocationCount,
            r.allocationIndirectArgs,
            nullptr,
            64u,
            r.maxPhysicalPageCount));
    shadowBuildDispatchArgsPassDesc.At(org::ExternalInsertPoint::After(shadowBuildPageListsPassName));
    outPasses.push_back(std::move(shadowBuildDispatchArgsPassDesc));

    const std::string shadowPreAllocateStatsPassName = PassName("VirtualShadowPreAllocateStatsPass");
    auto shadowPreAllocateStatsPassDesc = org::ExternalPassDesc::Compute(
        shadowPreAllocateStatsPassName,
        std::make_shared<VirtualShadowMapGatherStatsPass>(
            r.pageTable,
            r.allocationCount,
            r.allocationIndirectArgs,
            r.pageListHeader,
            r.pageMetadata,
            r.clipmapInfo,
            r.stats,
            true));
    shadowPreAllocateStatsPassDesc.At(org::ExternalInsertPoint::After(shadowBuildDispatchArgsPassName));
    outPasses.push_back(std::move(shadowPreAllocateStatsPassDesc));

    const std::string shadowAllocationPassName = PassName("VirtualShadowAllocatePagesPass");
    auto shadowAllocationPassDesc = org::ExternalPassDesc::Compute(
        shadowAllocationPassName,
        std::make_shared<VirtualShadowMapAllocatePagesPass>(
            r.allocationRequests,
            r.allocationCount,
            r.allocationIndirectArgs,
            r.clipmapInfo,
            r.pageTable,
            r.pageMetadata,
            r.dirtyPageFlags,
            r.freePhysicalPages,
            r.reusablePhysicalPages,
            r.pageListHeader,
            r.stats));
    shadowAllocationPassDesc.At(org::ExternalInsertPoint::After(shadowPreAllocateStatsPassName));
    outPasses.push_back(std::move(shadowAllocationPassDesc));

    const std::string shadowGatherStatsPassName = PassName("VirtualShadowGatherStatsPass");
    auto shadowGatherStatsPassDesc = org::ExternalPassDesc::Compute(
        shadowGatherStatsPassName,
        std::make_shared<VirtualShadowMapGatherStatsPass>(
            r.pageTable,
            r.allocationCount,
            r.allocationIndirectArgs,
            r.pageListHeader,
            r.pageMetadata,
            r.clipmapInfo,
            r.stats,
            false));
    shadowGatherStatsPassDesc.At(org::ExternalInsertPoint::After(shadowAllocationPassName));
    outPasses.push_back(std::move(shadowGatherStatsPassDesc));

    const std::string shadowAdmitPagesPassName = PassName("VirtualShadowAdmitPagesPass");
    const CLodStreamingShadowEvents streamingEvents(m_build->Options().streamingSystem, m_build->Options().buildContext);
    auto shadowAdmitPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowAdmitPagesPassName,
        std::make_shared<VirtualShadowMapAdmitPagesPass>(
            r.pageTable,
            r.dirtyPageFlags,
            r.upgradeUploadBuffers,
            r.pageMetadata,
            r.clipmapInfo,
            r.compactShadowCameras,
            r.stats,
            streamingEvents.ResidencyUpgrades()));
    shadowAdmitPagesPassDesc.At(org::ExternalInsertPoint::After(shadowGatherStatsPassName));
    outPasses.push_back(std::move(shadowAdmitPagesPassDesc));

    const std::string shadowClearPagesPassName = PassName("VirtualShadowClearPagesPass");
    auto shadowClearPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowClearPagesPassName,
        std::make_shared<VirtualShadowMapClearPagesPass>(
            r.staticPhysicalPages,
            r.physicalPages,
            r.dirtyPageFlags,
            r.pageTable,
            r.pageMetadata,
            r.clipmapInfo,
            r.directionalPageViewInfo,
            r.stats));
    shadowClearPagesPassDesc.At(org::ExternalInsertPoint::After(shadowAdmitPagesPassName));
    outPasses.push_back(std::move(shadowClearPagesPassDesc));

    const std::string shadowBuildActiveBlocksPassName = PassName("VirtualShadowBuildActiveBlocksPass");
    auto shadowBuildActiveBlocksPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildActiveBlocksPassName,
        std::make_shared<VirtualShadowMapBuildActiveBlocksPass>(r.pageTable, r.clipmapInfo, r.activeBlockMetadata));
    shadowBuildActiveBlocksPassDesc.At(org::ExternalInsertPoint::After(shadowClearPagesPassName));
    outPasses.push_back(std::move(shadowBuildActiveBlocksPassDesc));

    const std::string shadowBuildDynamicActiveBlocksPassName = PassName("VirtualShadowBuildDynamicActiveBlocksPass");
    auto shadowBuildDynamicActiveBlocksPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildDynamicActiveBlocksPassName,
        std::make_shared<VirtualShadowMapBuildActiveBlocksPass>(r.pageTable, r.clipmapInfo, r.dynamicActiveBlockMetadata, true));
    shadowBuildDynamicActiveBlocksPassDesc.At(org::ExternalInsertPoint::After(shadowBuildActiveBlocksPassName));
    outPasses.push_back(std::move(shadowBuildDynamicActiveBlocksPassDesc));

    const std::string shadowDirtyHierarchyPassName = PassName("VirtualShadowDirtyHierarchyPass");
    auto shadowDirtyHierarchyPassDesc = org::ExternalPassDesc::Compute(
        shadowDirtyHierarchyPassName,
        std::make_shared<VirtualShadowMapDirtyHierarchyPass>(r.pageTable, r.dirtyPageHierarchy, r.clipmapInfo));
    shadowDirtyHierarchyPassDesc.At(org::ExternalInsertPoint::After(shadowBuildDynamicActiveBlocksPassName));
    outPasses.push_back(std::move(shadowDirtyHierarchyPassDesc));
}

std::string VsmExtension::AppendWriterRasterPasses(std::vector<org::ExternalPassDesc>& outPasses, const std::string& afterPassName)
{
    const auto& writers = m_build->Options().writers;
    if (!writers || writers->Empty()) {
        return afterPassName;
    }
    vsm::PassBuilder builder(outPasses, afterPassName, PassName("VirtualShadowFinalizeFallbackPagesPass"));
    writers->GatherRaster(m_build->MakeWriterContext(), builder);
    return builder.LastPassName();
}

void VsmExtension::AppendTail(std::vector<org::ExternalPassDesc>& outPasses, const std::string& afterPassName)
{
    const auto& r = m_build->Resources();
    const auto& link = m_build->CLodLink();

    const std::string shadowExpandPredictedPagesPassName = PassName("VirtualShadowFinalizeFallbackPagesPass");
    auto shadowExpandPredictedPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowExpandPredictedPagesPassName,
        std::make_shared<VirtualShadowMapExpandPredictedPagesPass>(
            r.predictiveCandidates,
            r.predictiveCandidateCount,
            r.predictiveRawPages,
            r.predictiveRawPageCount,
            r.clipmapInfo,
            r.predictedScratchBitset,
            r.stats,
            r.pageTable,
            r.pageMetadata,
            r.directionalPageViewInfo,
            r.maxPhysicalPageCount,
            link.occlusionReplayState,
            link.reyesOverflow));
    shadowExpandPredictedPagesPassDesc.At(org::ExternalInsertPoint::After(afterPassName));
    outPasses.push_back(std::move(shadowExpandPredictedPagesPassDesc));

    const std::string shadowDeduplicatePredictedPagesPassName = PassName("VirtualShadowDeduplicateFallbackPagesPass");
    auto shadowDeduplicatePredictedPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowDeduplicatePredictedPagesPassName,
        std::make_shared<VirtualShadowMapDeduplicatePredictedPagesPass>(
            r.predictiveRawPages,
            r.predictiveRawPageCount,
            r.predictedScratchBitset,
            r.predictedPages,
            r.predictedPageCount,
            r.stats,
            r.pageTable,
            r.pageMetadata,
            r.dirtyPageFlags,
            r.maxPhysicalPageCount));
    shadowDeduplicatePredictedPagesPassDesc.At(org::ExternalInsertPoint::After(shadowExpandPredictedPagesPassName));
    outPasses.push_back(std::move(shadowDeduplicatePredictedPagesPassDesc));

    const std::string shadowClearDirtyBitsPassName = PassName("VirtualShadowClearDirtyBitsPass");
    auto shadowClearDirtyBitsPassDesc = org::ExternalPassDesc::Compute(
        shadowClearDirtyBitsPassName,
        std::make_shared<VirtualShadowMapClearDirtyBitsPass>(
            r.pageTable,
            r.allocationRequests,
            r.allocationCount,
            r.allocationIndirectArgs,
            r.dirtyPageFlags,
            r.stats));
    shadowClearDirtyBitsPassDesc.At(org::ExternalInsertPoint::After(shadowDeduplicatePredictedPagesPassName));
    outPasses.push_back(std::move(shadowClearDirtyBitsPassDesc));

    const std::string shadowComposePagesPassName = PassName("VirtualShadowComposePagesPass");
    auto shadowComposePagesPassDesc = org::ExternalPassDesc::Compute(
        shadowComposePagesPassName,
        std::make_shared<VirtualShadowMapComposePagesPass>(
            r.staticPhysicalPages,
            r.physicalPages,
            r.pageTable,
            r.pageMetadata,
            r.stats));
    shadowComposePagesPassDesc.At(MakeShadowTailInsertPoint(shadowClearDirtyBitsPassName));
    outPasses.push_back(std::move(shadowComposePagesPassDesc));
}

std::shared_ptr<org::Resource> VsmExtension::ProvideResource(org::ResourceIdentifier const& key)
{
    // The graph may ask at preparation, after the build: the setting as the build was made, not the live one.
    const auto& r = m_build->Resources();
    if (!r.providerEnabled) {
        return nullptr;
    }
    if (key == CLodVsm::PageTable) return r.pageTable;
    if (key == CLodVsm::PhysicalPages) return r.physicalPages;
    if (key == CLodVsm::ClipmapInfo) return r.clipmapInfo;
    if (key == CLodVsm::CompactMainCamera) return r.compactMainCamera;
    if (key == CLodVsm::CompactShadowCameras) return r.compactShadowCameras;
    if (key == CLodVsm::DirectionalPageViewInfo) return r.directionalPageViewInfo;
    if (key == CLodVsm::PageMetadata) return r.pageMetadata;
    if (key == CLodVsm::Stats) return r.stats;
    // SARP's names for the same resources.
    const std::string name = key.ToString();
    if (name == "sarp.vsm.directional.page-table") return r.pageTable;
    if (name == "sarp.vsm.directional.physical-pages") return r.physicalPages;
    if (name == "sarp.vsm.directional.clipmap-info") return r.clipmapInfo;
    if (name == "sarp.vsm.directional.main-camera") return r.compactMainCamera;
    if (name == "sarp.vsm.directional.shadow-cameras") return r.compactShadowCameras;
    if (name == "sarp.vsm.directional.page-view-info") return r.directionalPageViewInfo;
    if (name == "sarp.vsm.directional.page-metadata") return r.pageMetadata;
    return nullptr;
}

std::vector<org::ResourceIdentifier> VsmExtension::GetSupportedKeys()
{
    if (!m_build->Resources().providerEnabled) {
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
