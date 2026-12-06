#include "VirtualShadows/GraphIntegration/VsmExtension.h"

#include <algorithm>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include <VSM/VsmNames.h>

#include <BasicRenderer/Extensions/ProducerPersistentState.h>
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"
#include "VirtualGeometry/GraphIntegration/CLodExtensionShared.h"
#include "VirtualGeometry/GraphIntegration/CLodManifest.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapAdmitPagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapAllocatePagesPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapBuildActiveBlocksPass.h"
#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapBuildDispatchArgsPass.h"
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
    return std::string(vsm::kPassPrefix) + std::string(suffix);
}

std::string ResourceName(std::string_view suffix)
{
    return "VSM " + std::string(suffix);
}

org::ExternalInsertPoint MakeShadowTailInsertPoint(const std::string& afterPassName, const std::vector<std::string>& receiverPasses)
{
    auto insertPoint = org::ExternalInsertPoint::After(afterPassName);
    // The dynamic atlas contains current-pose skinned depth. Keep the complete shadow producer chain ahead of every receiver
    // instead of allowing one to sample the previous frame.
    insertPoint.before.insert(insertPoint.before.end(), receiverPasses.begin(), receiverPasses.end());
    return insertPoint;
}

} // namespace

// ---- VirtualShadowMapBuild

namespace {

vsm::Services ServicesOf(const VirtualShadowMapBuildOptions& options)
{
    if (!options.host) throw std::invalid_argument("VirtualShadowMapBuildOptions::host is required");
    return vsm::Services::FromHost(*options.host);
}

} // namespace

VirtualShadowMapBuild::VirtualShadowMapBuild(VirtualShadowMapBuildOptions options)
    : m_options(std::move(options))
    , m_services(ServicesOf(m_options))
    , m_state(m_options.state ? m_options.state : std::make_shared<vsm::State>())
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
        .prepare = std::string(vsm::AnchorPassName(vsm::kAnchorPrepare)),
        .rasterBegin = std::string(vsm::AnchorPassName(vsm::kAnchorRasterBegin)),
        .rasterEnd = std::string(vsm::AnchorPassName(vsm::kAnchorRasterEnd)),
        .finalize = std::string(vsm::AnchorPassName(vsm::kAnchorFinalize)),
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
    }
    context.state = m_state;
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
    r.providerEnabled = m_services.TryGetBool("enableShadows").value();
    const vsm::ResolutionSettings resolutionSettings = vsm::ReadResolutionSettings(m_services);
    r.backingResolution = vsm::ConfiguredBackingResolution(resolutionSettings);
    r.maxPhysicalPageCount = vsm::ConfiguredMaxPhysicalPageCapacity(resolutionSettings);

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
        "VSM sizing: backingResolution={} physicalAtlas={}x{} pages={} texture={}x{} atlasLayers=2 combinedAtlasMiB={:.2f}",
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
        spdlog::warn("VSM: no persistent atlas for this build's settings; the graph makes its own");
    }
    if (atlasMatches) {
        r.pageTable = std::dynamic_pointer_cast<org::PixelBuffer>(atlas->pageTable);
        r.physicalPages = std::dynamic_pointer_cast<org::PixelBuffer>(atlas->physicalPages);
        r.staticPhysicalPages = std::dynamic_pointer_cast<org::PixelBuffer>(atlas->staticPhysicalPages);
    }
    if (!r.pageTable) {
        r.pageTable = org::PixelBuffer::CreateSharedUnmaterialized(CreateVirtualShadowPageTableDescription());
        r.pageTable->SetName(ResourceName("Page Table"));
    }
    PublishCLodResource<CLodVirtualShadowPageTableTag>(diagnostics, traits, r.pageTable);

    if (!r.physicalPages) {
        r.physicalPages = org::PixelBuffer::CreateSharedUnmaterialized(
            CreateVirtualShadowPhysicalPagesDescription(r.backingResolution, maxShadowPhysicalPageCount));
        r.physicalPages->SetName(ResourceName("Physical Pages"));
    }
    PublishCLodResource<CLodVirtualShadowPhysicalPagesTag>(diagnostics, traits, r.physicalPages);

    if (!r.staticPhysicalPages) {
        r.staticPhysicalPages = org::PixelBuffer::CreateSharedUnmaterialized(
            CreateVirtualShadowPhysicalPagesDescription(r.backingResolution, maxShadowPhysicalPageCount));
        r.staticPhysicalPages->SetName(ResourceName("Static Physical Pages"));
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
        r.pageMetadata->SetName(ResourceName("Page Metadata Buffer"));
    }
    PublishCLodResource<CLodVirtualShadowPageMetadataTag>(diagnostics, traits, r.pageMetadata);

    r.writersIncomplete = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    r.writersIncomplete->SetName(ResourceName("Writers Incomplete Buffer"));
    PublishCLodResource(diagnostics, traits, r.writersIncomplete);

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
            buffer->SetName(ResourceName("Upgrade Upload Slot " + std::to_string(slotIndex)));
            r.upgradeUploadBuffers.push_back(std::move(buffer));
        }
    }
    for (const auto& buffer : r.upgradeUploadBuffers) {
        PublishCLodResource(diagnostics, traits, buffer);
    }

    r.predictiveCandidates = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowPredictiveCandidateCapacity, sizeof(CLodVirtualShadowPredictiveInvalidationCandidate), true, false, false);
    r.predictiveCandidates->SetName(ResourceName("Predictive Invalidation Candidates Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictiveCandidates);

    r.predictiveCandidateCount = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    r.predictiveCandidateCount->SetName(ResourceName("Predictive Invalidation Candidate Count Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictiveCandidateCount);

    r.predictiveRawPages = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowPredictiveRawPageCapacity, sizeof(CLodVirtualShadowPredictedRawPage), true, false, false);
    r.predictiveRawPages->SetName(ResourceName("Predictive Raw Pages Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictiveRawPages);

    r.predictiveRawPageCount = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    r.predictiveRawPageCount->SetName(ResourceName("Predictive Raw Page Count Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictiveRawPageCount);

    r.predictedScratchBitset = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowFallbackDependencyHashCapacity, sizeof(uint64_t), true, false, false, true);
    r.predictedScratchBitset->SetName(ResourceName("Predicted Invalidation Scratch Bitset Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictedScratchBitset);

    r.predictedPages = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowPredictedPageListCapacity(), sizeof(CLodVirtualShadowPredictedPage), true, false, false, false);
    r.predictedPages->SetName(ResourceName("Predicted Invalidation Pages Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictedPages);

    r.predictedPageCount = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false, false);
    r.predictedPageCount->SetName(ResourceName("Predicted Invalidation Page Count Buffer"));
    PublishCLodResource(diagnostics, traits, r.predictedPageCount);

    r.allocationRequests = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxAllocationRequests, sizeof(CLodVirtualShadowPageAllocationRequest), true, false, false, true);
    r.allocationRequests->SetName(ResourceName("Allocation Requests Buffer"));
    PublishCLodResource<CLodVirtualShadowAllocationRequestsTag>(diagnostics, traits, r.allocationRequests);

    r.allocationCount = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    r.allocationCount->SetName(ResourceName("Allocation Count Buffer"));
    PublishCLodResource<CLodVirtualShadowAllocationCountTag>(diagnostics, traits, r.allocationCount);

    r.allocationIndirectArgs = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(vsm::DispatchIndirectCommand), true, false, false);
    r.allocationIndirectArgs->SetName(ResourceName("Allocation Indirect Args Buffer"));

    r.markTileWork = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkTileCount, sizeof(CLodVirtualShadowMarkTileWorkItem), true, false, false, true);
    r.markTileWork->SetName(ResourceName("Mark Tile Work Buffer"));

    r.markTileCount = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    r.markTileCount->SetName(ResourceName("Mark Tile Count Buffer"));

    r.markTileIndirectArgs = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(vsm::DispatchIndirectCommand), true, false, false);
    r.markTileIndirectArgs->SetName(ResourceName("Mark Tile Indirect Args Buffer"));

    r.markedBlocksMask = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkedBlockCount, sizeof(uint32_t), true, false, false, false);
    r.markedBlocksMask->SetName(ResourceName("Marked Blocks Mask Buffer"));

    r.markedBlocksList = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkedBlockCount, sizeof(uint32_t), true, false, false, false);
    r.markedBlocksList->SetName(ResourceName("Marked Blocks List Buffer"));

    r.markedBlocksCount = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false);
    r.markedBlocksCount->SetName(ResourceName("Marked Blocks Count Buffer"));

    const uint32_t receiverSubpageMode = static_cast<uint32_t>(m_services.TryGetInt(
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
        r.receiverSubpageMask->SetName(ResourceName("Receiver Subpage Mask Buffer"));
    }

    r.activeBlockMetadata = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkedBlockCount, sizeof(uint32_t), true, false, false, false);
    r.activeBlockMetadata->SetName(ResourceName("Active Block Metadata Buffer"));

    r.dynamicActiveBlockMetadata = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxMarkedBlockCount, sizeof(uint32_t), true, false, false, false);
    r.dynamicActiveBlockMetadata->SetName(ResourceName("Dynamic Active Block Metadata Buffer"));

    r.freePhysicalPages = CreateAliasedUnmaterializedStructuredBuffer(
        maxShadowPhysicalPageCount, sizeof(uint32_t), true, false, false, false);
    r.freePhysicalPages->SetName(ResourceName("Free Physical Pages Buffer"));
    PublishCLodResource<CLodVirtualShadowFreePhysicalPagesTag>(diagnostics, traits, r.freePhysicalPages);

    r.reusablePhysicalPages = CreateAliasedUnmaterializedStructuredBuffer(
        maxShadowPhysicalPageCount, sizeof(uint32_t), true, false, false, false);
    r.reusablePhysicalPages->SetName(ResourceName("Reusable Physical Pages Buffer"));
    PublishCLodResource<CLodVirtualShadowReusablePhysicalPagesTag>(diagnostics, traits, r.reusablePhysicalPages);

    r.pageListHeader = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodVirtualShadowPageListHeader), true, false, false, false);
    r.pageListHeader->SetName(ResourceName("Page List Header Buffer"));
    PublishCLodResource<CLodVirtualShadowPageListHeaderTag>(diagnostics, traits, r.pageListHeader);

    r.dirtyPageFlags = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowDirtyWordCount(maxShadowPhysicalPageCount), sizeof(uint32_t), true, false, false, false);
    r.dirtyPageFlags->SetName(ResourceName("Dirty Page Flags Buffer"));
    PublishCLodResource<CLodVirtualShadowDirtyPageFlagsTag>(diagnostics, traits, r.dirtyPageFlags);

    r.dirtyPageHierarchy = org::PixelBuffer::CreateSharedUnmaterialized(CreateVirtualShadowDirtyHierarchyDescription());
    r.dirtyPageHierarchy->SetName(ResourceName("Dirty Hierarchy"));
    PublishCLodResource<CLodVirtualShadowDirtyHierarchyTag>(diagnostics, traits, r.dirtyPageHierarchy);

    // Slice rows, then view rows (CLodVirtualShadowClipInfoRowCount).
    r.clipmapInfo = atlas ? atlasBuffer(atlas->clipmapInfo) : nullptr;
    if (!r.clipmapInfo) {
        r.clipmapInfo = CreateAliasedUnmaterializedStructuredBuffer(
            CLodVirtualShadowClipInfoRowCount, sizeof(CLodVirtualShadowClipmapInfo), true, false, false, false);
        r.clipmapInfo->SetName(ResourceName("Clipmap Info Buffer"));
    }
    PublishCLodResource<CLodVirtualShadowClipmapInfoTag>(diagnostics, traits, r.clipmapInfo);

    r.markClipmapData = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxSupportedClipmapCount, sizeof(CLodVirtualShadowMarkClipmapData), true, false, false, false);
    r.markClipmapData->SetName(ResourceName("Mark Clipmap Data Buffer"));
    PublishCLodResource(diagnostics, traits, r.markClipmapData);

    r.compactMainCamera = atlas ? atlasBuffer(atlas->mainCamera) : nullptr;
    if (!r.compactMainCamera) {
        r.compactMainCamera = CreateAliasedUnmaterializedStructuredBuffer(
            1, sizeof(CLodVirtualShadowMainCameraInfo), true, false, false, false);
        r.compactMainCamera->SetName(ResourceName("Compact Main Camera Buffer"));
    }

    // One per slice; both slices of a local face hold that face's camera.
    r.compactShadowCameras = atlas ? atlasBuffer(atlas->shadowCameras) : nullptr;
    if (!r.compactShadowCameras) {
        r.compactShadowCameras = CreateAliasedUnmaterializedStructuredBuffer(
            CLodVirtualShadowMaxSliceCount, sizeof(CLodVirtualShadowCompactShadowCameraInfo), true, false, false, false);
        r.compactShadowCameras->SetName(ResourceName("Compact Shadow Camera Buffer"));
    }

    r.directionalPageViewInfo = atlas ? atlasBuffer(atlas->pageViewInfo) : nullptr;
    if (!r.directionalPageViewInfo) {
        r.directionalPageViewInfo = CreateAliasedUnmaterializedStructuredBuffer(
            CLodVirtualShadowMaxDirectionalPageViewInfoEntryCount(), sizeof(float) * 4u, true, false, false, false);
        r.directionalPageViewInfo->SetName(ResourceName("Directional Page View Info Buffer"));
    }
    PublishCLodResource<CLodVirtualShadowDirectionalPageViewInfoTag>(diagnostics, traits, r.directionalPageViewInfo);

    r.runtimeState = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodVirtualShadowRuntimeState), true, false, false);
    r.runtimeState->SetName(ResourceName("Runtime State Buffer"));
    PublishCLodResource<CLodVirtualShadowRuntimeStateTag>(diagnostics, traits, r.runtimeState);

    r.stats = atlas ? atlasBuffer(atlas->stats) : nullptr;
    if (!r.stats) {
        r.stats = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodVirtualShadowStats), true, false, false, true);
        r.stats->SetName(ResourceName("Stats Buffer"));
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
             r.pageMetadata, r.writersIncomplete, r.predictiveCandidates, r.predictiveCandidateCount,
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
        pageTable->SetName(ResourceName("Page Table"));
        org::memory::SetResourceUsageHint(*pageTable, "Cluster LOD virtual shadow maps");
        atlas.pageTable = std::move(pageTable);
    }
    if (!atlas.physicalPages || !atlas.staticPhysicalPages || atlas.backingResolution != backingResolution ||
        atlas.physicalPageCount != physicalPageCount) {
        if (atlas.physicalPages) {
            spdlog::info("VSM: new physical page atlas ({} -> {} backing resolution, {} -> {} pages)", atlas.backingResolution,
                backingResolution, atlas.physicalPageCount, physicalPageCount);
        }
        // New objects, never a resize: a graph still running holds the old ones until it retires.
        auto physicalPages = org::PixelBuffer::CreateSharedUnmaterialized(
            CreateVirtualShadowPhysicalPagesDescription(backingResolution, physicalPageCount));
        physicalPages->SetName(ResourceName("Physical Pages"));
        org::memory::SetResourceUsageHint(*physicalPages, "Cluster LOD virtual shadow maps");
        auto staticPhysicalPages = org::PixelBuffer::CreateSharedUnmaterialized(
            CreateVirtualShadowPhysicalPagesDescription(backingResolution, physicalPageCount));
        staticPhysicalPages->SetName(ResourceName("Static Physical Pages"));
        org::memory::SetResourceUsageHint(*staticPhysicalPages, "Cluster LOD virtual shadow maps");
        atlas.physicalPages = std::move(physicalPages);
        atlas.staticPhysicalPages = std::move(staticPhysicalPages);
        // The page metadata describes the physical pages: made again with them.
        auto pageMetadata = CreateAliasedUnmaterializedStructuredBuffer(
            physicalPageCount, sizeof(CLodVirtualShadowPhysicalPageMeta), true, false, false, false);
        pageMetadata->SetName(ResourceName("Page Metadata Buffer"));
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
    makeBuffer(atlas.clipmapInfo, CLodVirtualShadowClipInfoRowCount, sizeof(CLodVirtualShadowClipmapInfo), "Clipmap Info Buffer");
    makeBuffer(atlas.mainCamera, 1, sizeof(CLodVirtualShadowMainCameraInfo), "Compact Main Camera Buffer");
    // One per slice; both slices of a local face hold that face's camera.
    makeBuffer(atlas.shadowCameras, CLodVirtualShadowMaxSliceCount, sizeof(CLodVirtualShadowCompactShadowCameraInfo),
        "Compact Shadow Camera Buffer");
    makeBuffer(atlas.pageViewInfo, CLodVirtualShadowMaxDirectionalPageViewInfoEntryCount(), sizeof(float) * 4u,
        "Directional Page View Info Buffer");
    makeBuffer(atlas.stats, 1, sizeof(CLodVirtualShadowStats), "Stats Buffer");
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
            buffer->SetName(ResourceName("Upgrade Upload Slot " + std::to_string(slotIndex)));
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

void VsmExtension::PrepareForBuild(org::RenderGraph& rg)
{
    rg.RegisterProvider(this);
}

void VsmExtension::GatherStructuralPasses(org::RenderGraph&, std::vector<org::ExternalPassDesc>& outPasses)
{
    const auto& link = m_build->LeadWriter();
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
    const vsm::Services& services = m_build->HostServices();
    const auto& r = m_build->Resources();
    const auto& writers = m_build->Options().writers;

    const std::string shadowSetupPassName = PassName("SetupPass");
    auto shadowSetupPassDesc = org::ExternalPassDesc::Compute(
        shadowSetupPassName,
        std::make_shared<VirtualShadowMapSetupPass>(
            services,
            m_build->SharedState(),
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
            r.writersIncomplete,
            writers,
            m_build->Options().frameSource,
            m_build->TakeResetRequest()));
    // The host binds the frame-begin anchor (BasicRenderer: after CLod streaming begins its frame).
    shadowSetupPassDesc.At(org::ExternalInsertPoint::After(std::string(vsm::kHostAnchorFrameBegin)));
    outPasses.push_back(std::move(shadowSetupPassDesc));

    const std::string shadowFreeWrappedPagesPassName = PassName("FreeWrappedPagesPass");
    auto shadowFreeWrappedPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowFreeWrappedPagesPassName,
        std::make_shared<VirtualShadowMapFreeWrappedPagesPass>(services, r.pageTable, r.pageMetadata, r.clipmapInfo, r.stats));
    shadowFreeWrappedPagesPassDesc.At(org::ExternalInsertPoint::After(shadowSetupPassName));
    outPasses.push_back(std::move(shadowFreeWrappedPagesPassDesc));

    const std::string shadowInvalidatePagesPassName = PassName("InvalidatePagesPass");
    std::string invalidateAfterPassName = shadowFreeWrappedPagesPassName;
    if (writers && !writers->Empty()) {
        vsm::PassBuilder preparationBuilder(outPasses, shadowFreeWrappedPagesPassName, shadowInvalidatePagesPassName);
        writers->GatherPreparation(m_build->MakeWriterContext(), preparationBuilder);
        invalidateAfterPassName = preparationBuilder.LastPassName();
    }
    auto shadowInvalidatePagesPassDesc = org::ExternalPassDesc::Compute(
        shadowInvalidatePagesPassName,
        std::make_shared<VirtualShadowMapInvalidatePagesPass>(
            services,
            m_build->SharedState(),
            r.clipmapInfo,
            r.pageTable,
            r.dirtyPageFlags,
            r.pageMetadata,
            r.directionalPageViewInfo,
            r.stats,
            writers ? writers->GetInvalidationQueue() : nullptr));
    shadowInvalidatePagesPassDesc.At(org::ExternalInsertPoint::After(invalidateAfterPassName));
    outPasses.push_back(std::move(shadowInvalidatePagesPassDesc));

    const std::string shadowMarkPagesPassName = PassName("MarkPagesPass");
    const std::string shadowBuildMarkTilesPassName = PassName("BuildMarkTilesPass");
    auto shadowBuildMarkTilesPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildMarkTilesPassName,
        std::make_shared<VirtualShadowMapBuildMarkTilesPass>(services, r.markTileWork, r.markTileCount, m_build->Options().frameSource));
    shadowBuildMarkTilesPassDesc.At(org::ExternalInsertPoint::After(shadowInvalidatePagesPassName));
    outPasses.push_back(std::move(shadowBuildMarkTilesPassDesc));

    const std::string shadowBuildMarkTileDispatchArgsPassName = PassName("BuildMarkTileDispatchArgsPass");
    auto shadowBuildMarkTileDispatchArgsPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildMarkTileDispatchArgsPassName,
        std::make_shared<VirtualShadowMapBuildDispatchArgsPass>(
            services,
            r.markTileCount,
            r.markTileIndirectArgs,
            128u,
            CLodVirtualShadowMaxMarkTileCount));
    shadowBuildMarkTileDispatchArgsPassDesc.At(org::ExternalInsertPoint::After(shadowBuildMarkTilesPassName));
    outPasses.push_back(std::move(shadowBuildMarkTileDispatchArgsPassDesc));

    auto shadowMarkPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowMarkPagesPassName,
        std::make_shared<VirtualShadowMapMarkPagesPass>(
            services,
            m_build->SharedState(),
            r.markTileWork,
            r.markTileCount,
            r.markTileIndirectArgs,
            r.markClipmapData,
            r.markedBlocksMask,
            r.markedBlocksList,
            r.markedBlocksCount,
            r.receiverSubpageMask,
            m_build->Options().frameSource));
    shadowMarkPagesPassDesc.At(org::ExternalInsertPoint::After(shadowBuildMarkTileDispatchArgsPassName));
    shadowMarkPagesPassDesc.preferredQueueKind = org::QueueKind::Graphics;
    outPasses.push_back(std::move(shadowMarkPagesPassDesc));

    const std::string shadowResolveMarkedBlocksPassName = PassName("ResolveMarkedBlocksPass");
    auto shadowResolveMarkedBlocksPassDesc = org::ExternalPassDesc::Compute(
        shadowResolveMarkedBlocksPassName,
        std::make_shared<VirtualShadowMapResolveMarkedBlocksPass>(
            services,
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

    const std::string shadowBuildPageListsPassName = PassName("BuildPageListsPass");
    auto shadowBuildPageListsPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildPageListsPassName,
        std::make_shared<VirtualShadowMapBuildPageListsPass>(
            services,
            r.pageTable,
            r.pageMetadata,
            r.allocationCount,
            r.freePhysicalPages,
            r.reusablePhysicalPages,
            r.pageListHeader));
    shadowBuildPageListsPassDesc.At(org::ExternalInsertPoint::After(shadowResolveMarkedBlocksPassName));
    outPasses.push_back(std::move(shadowBuildPageListsPassDesc));

    const std::string shadowBuildDispatchArgsPassName = PassName("BuildAllocationDispatchArgsPass");
    auto shadowBuildDispatchArgsPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildDispatchArgsPassName,
        std::make_shared<VirtualShadowMapBuildDispatchArgsPass>(
            services,
            r.allocationCount,
            r.allocationIndirectArgs,
            64u,
            r.maxPhysicalPageCount));
    shadowBuildDispatchArgsPassDesc.At(org::ExternalInsertPoint::After(shadowBuildPageListsPassName));
    outPasses.push_back(std::move(shadowBuildDispatchArgsPassDesc));

    const std::string shadowPreAllocateStatsPassName = PassName("PreAllocateStatsPass");
    auto shadowPreAllocateStatsPassDesc = org::ExternalPassDesc::Compute(
        shadowPreAllocateStatsPassName,
        std::make_shared<VirtualShadowMapGatherStatsPass>(
            services, m_build->SharedState(),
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

    const std::string shadowAllocationPassName = PassName("AllocatePagesPass");
    auto shadowAllocationPassDesc = org::ExternalPassDesc::Compute(
        shadowAllocationPassName,
        std::make_shared<VirtualShadowMapAllocatePagesPass>(
            services,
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

    const std::string shadowGatherStatsPassName = PassName("GatherStatsPass");
    auto shadowGatherStatsPassDesc = org::ExternalPassDesc::Compute(
        shadowGatherStatsPassName,
        std::make_shared<VirtualShadowMapGatherStatsPass>(
            services, m_build->SharedState(),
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

    const std::string shadowAdmitPagesPassName = PassName("AdmitPagesPass");
    auto shadowAdmitPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowAdmitPagesPassName,
        std::make_shared<VirtualShadowMapAdmitPagesPass>(
            services, m_build->SharedState(),
            r.pageTable,
            r.dirtyPageFlags,
            r.upgradeUploadBuffers,
            r.pageMetadata,
            r.clipmapInfo,
            r.compactShadowCameras,
            r.stats,
            m_build->Options().upgrades));
    shadowAdmitPagesPassDesc.At(org::ExternalInsertPoint::After(shadowGatherStatsPassName));
    outPasses.push_back(std::move(shadowAdmitPagesPassDesc));

    const std::string shadowClearPagesPassName = PassName("ClearPagesPass");
    auto shadowClearPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowClearPagesPassName,
        std::make_shared<VirtualShadowMapClearPagesPass>(
            services,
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

    const std::string shadowBuildActiveBlocksPassName = PassName("BuildActiveBlocksPass");
    auto shadowBuildActiveBlocksPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildActiveBlocksPassName,
        std::make_shared<VirtualShadowMapBuildActiveBlocksPass>(services, r.pageTable, r.clipmapInfo, r.activeBlockMetadata));
    shadowBuildActiveBlocksPassDesc.At(org::ExternalInsertPoint::After(shadowClearPagesPassName));
    outPasses.push_back(std::move(shadowBuildActiveBlocksPassDesc));

    const std::string shadowBuildDynamicActiveBlocksPassName = PassName("BuildDynamicActiveBlocksPass");
    auto shadowBuildDynamicActiveBlocksPassDesc = org::ExternalPassDesc::Compute(
        shadowBuildDynamicActiveBlocksPassName,
        std::make_shared<VirtualShadowMapBuildActiveBlocksPass>(services, r.pageTable, r.clipmapInfo, r.dynamicActiveBlockMetadata, true));
    shadowBuildDynamicActiveBlocksPassDesc.At(org::ExternalInsertPoint::After(shadowBuildActiveBlocksPassName));
    outPasses.push_back(std::move(shadowBuildDynamicActiveBlocksPassDesc));

    const std::string shadowDirtyHierarchyPassName = PassName("DirtyHierarchyPass");
    auto shadowDirtyHierarchyPassDesc = org::ExternalPassDesc::Compute(
        shadowDirtyHierarchyPassName,
        std::make_shared<VirtualShadowMapDirtyHierarchyPass>(services, m_build->SharedState(), r.pageTable, r.dirtyPageHierarchy, r.clipmapInfo));
    shadowDirtyHierarchyPassDesc.At(org::ExternalInsertPoint::After(shadowBuildDynamicActiveBlocksPassName));
    outPasses.push_back(std::move(shadowDirtyHierarchyPassDesc));
}

std::string VsmExtension::AppendWriterRasterPasses(std::vector<org::ExternalPassDesc>& outPasses, const std::string& afterPassName)
{
    const auto& writers = m_build->Options().writers;
    if (!writers || writers->Empty()) {
        return afterPassName;
    }
    vsm::PassBuilder builder(outPasses, afterPassName, PassName("FinalizeFallbackPagesPass"));
    writers->GatherRaster(m_build->MakeWriterContext(), builder);
    return builder.LastPassName();
}

void VsmExtension::AppendTail(std::vector<org::ExternalPassDesc>& outPasses, const std::string& afterPassName)
{
    const vsm::Services& services = m_build->HostServices();
    const auto& r = m_build->Resources();
    const std::string shadowExpandPredictedPagesPassName = PassName("FinalizeFallbackPagesPass");
    auto shadowExpandPredictedPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowExpandPredictedPagesPassName,
        std::make_shared<VirtualShadowMapExpandPredictedPagesPass>(
            services,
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
            r.writersIncomplete));
    shadowExpandPredictedPagesPassDesc.At(org::ExternalInsertPoint::After(afterPassName));
    outPasses.push_back(std::move(shadowExpandPredictedPagesPassDesc));

    const std::string shadowDeduplicatePredictedPagesPassName = PassName("DeduplicateFallbackPagesPass");
    auto shadowDeduplicatePredictedPagesPassDesc = org::ExternalPassDesc::Compute(
        shadowDeduplicatePredictedPagesPassName,
        std::make_shared<VirtualShadowMapDeduplicatePredictedPagesPass>(
            services,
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

    const std::string shadowClearDirtyBitsPassName = PassName("ClearDirtyBitsPass");
    auto shadowClearDirtyBitsPassDesc = org::ExternalPassDesc::Compute(
        shadowClearDirtyBitsPassName,
        std::make_shared<VirtualShadowMapClearDirtyBitsPass>(
            services, m_build->SharedState(),
            r.pageTable,
            r.allocationRequests,
            r.allocationCount,
            r.allocationIndirectArgs,
            r.dirtyPageFlags,
            r.stats));
    shadowClearDirtyBitsPassDesc.At(org::ExternalInsertPoint::After(shadowDeduplicatePredictedPagesPassName));
    outPasses.push_back(std::move(shadowClearDirtyBitsPassDesc));

    const std::string shadowComposePagesPassName = PassName("ComposePagesPass");
    auto shadowComposePagesPassDesc = org::ExternalPassDesc::Compute(
        shadowComposePagesPassName,
        std::make_shared<VirtualShadowMapComposePagesPass>(
            services,
            r.staticPhysicalPages,
            r.physicalPages,
            r.pageTable,
            r.pageMetadata,
            r.stats));
    shadowComposePagesPassDesc.At(MakeShadowTailInsertPoint(shadowClearDirtyBitsPassName, m_build->Options().receiverPasses));
    outPasses.push_back(std::move(shadowComposePagesPassDesc));
}

std::shared_ptr<org::Resource> VsmExtension::ProvideResource(org::ResourceIdentifier const& key)
{
    // The graph may ask at preparation, after the build: the setting as the build was made, not the live one.
    const auto& r = m_build->Resources();
    if (!r.providerEnabled) {
        return nullptr;
    }
    if (key == Vsm::PageTable) return r.pageTable;
    if (key == Vsm::PhysicalPages) return r.physicalPages;
    if (key == Vsm::ClipmapInfo) return r.clipmapInfo;
    if (key == Vsm::CompactMainCamera) return r.compactMainCamera;
    if (key == Vsm::CompactShadowCameras) return r.compactShadowCameras;
    if (key == Vsm::DirectionalPageViewInfo) return r.directionalPageViewInfo;
    if (key == Vsm::PageMetadata) return r.pageMetadata;
    if (key == Vsm::Stats) return r.stats;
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
        Vsm::PageTable,
        Vsm::PhysicalPages,
        Vsm::ClipmapInfo,
        Vsm::CompactMainCamera,
        Vsm::CompactShadowCameras,
        Vsm::DirectionalPageViewInfo,
        Vsm::PageMetadata,
        Vsm::Stats,
        org::ResourceIdentifier{ "sarp.vsm.directional.page-table" },
        org::ResourceIdentifier{ "sarp.vsm.directional.physical-pages" },
        org::ResourceIdentifier{ "sarp.vsm.directional.clipmap-info" },
        org::ResourceIdentifier{ "sarp.vsm.directional.main-camera" },
        org::ResourceIdentifier{ "sarp.vsm.directional.shadow-cameras" },
        org::ResourceIdentifier{ "sarp.vsm.directional.page-view-info" },
        org::ResourceIdentifier{ "sarp.vsm.directional.page-metadata" },
    };
}
