#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <VSM/VsmWriter.h>

#include <BasicRenderer/Extensions/VirtualGeometry/CLodModule.h>

#include "Interfaces/IResourceProvider.h"
#include "Render/RenderGraph/RenderGraphExtension.h"

namespace org { class Buffer; }
namespace org { class PixelBuffer; }
namespace clod { class ICLodInstanceChanges; }

// The directional virtual shadow map's resources for one frame build: the page table and physical atlases, page management's
// working buffers, and what receivers read. The VSM extension runs page management over them; writers draw into them.
struct VsmResources {
    std::shared_ptr<org::PixelBuffer> pageTable;
    std::shared_ptr<org::PixelBuffer> physicalPages;       // the dynamic layer
    std::shared_ptr<org::PixelBuffer> staticPhysicalPages;
    std::shared_ptr<org::Buffer> pageMetadata;
    std::shared_ptr<org::Buffer> invalidationInputs;
    std::shared_ptr<org::Buffer> invalidationCount;
    std::shared_ptr<org::Buffer> invalidatedInstancesBitset;
    std::vector<std::shared_ptr<org::Buffer>> upgradeUploadBuffers;
    // Fallback candidates writers append (pages drawn without their final geometry), and their expansion into page lists.
    std::shared_ptr<org::Buffer> predictiveCandidates;
    std::shared_ptr<org::Buffer> predictiveCandidateCount;
    std::shared_ptr<org::Buffer> predictiveRawPages;
    std::shared_ptr<org::Buffer> predictiveRawPageCount;
    std::shared_ptr<org::Buffer> predictedScratchBitset;
    std::shared_ptr<org::Buffer> predictedPages;
    std::shared_ptr<org::Buffer> predictedPageCount;
    std::shared_ptr<org::Buffer> allocationRequests;
    std::shared_ptr<org::Buffer> allocationCount;
    std::shared_ptr<org::Buffer> allocationIndirectArgs;
    std::shared_ptr<org::Buffer> markTileWork;
    std::shared_ptr<org::Buffer> markTileCount;
    std::shared_ptr<org::Buffer> markTileIndirectArgs;
    std::shared_ptr<org::Buffer> markedBlocksMask;
    std::shared_ptr<org::Buffer> markedBlocksList;
    std::shared_ptr<org::Buffer> markedBlocksCount;
    std::shared_ptr<org::Buffer> receiverSubpageMask; // null unless a receiver subpage mode is set
    std::shared_ptr<org::Buffer> activeBlockMetadata;
    std::shared_ptr<org::Buffer> dynamicActiveBlockMetadata;
    std::shared_ptr<org::Buffer> freePhysicalPages;
    std::shared_ptr<org::Buffer> reusablePhysicalPages;
    std::shared_ptr<org::Buffer> pageListHeader;
    std::shared_ptr<org::Buffer> dirtyPageFlags;
    std::shared_ptr<org::PixelBuffer> dirtyPageHierarchy;
    std::shared_ptr<org::Buffer> clipmapInfo;
    std::shared_ptr<org::Buffer> markClipmapData;
    std::shared_ptr<org::Buffer> compactMainCamera;
    std::shared_ptr<org::Buffer> compactShadowCameras;
    std::shared_ptr<org::Buffer> directionalPageViewInfo;
    std::shared_ptr<org::Buffer> runtimeState;
    std::shared_ptr<org::Buffer> stats;

    // The sizes, from the build's settings.
    uint32_t backingResolution = 0u;
    uint32_t maxPhysicalPageCount = 0u;
    // Whether the VSM provides its resources to the graph (the enableShadows setting, read when made).
    bool providerEnabled = false;
};

// What the CLod shadow variant, the VSM's first writer, gives the VSM for one build. It is filled while the variant gathers,
// which it does before the VSM extension (the host registers CLodShadow first).
struct VsmCLodWriterLink {
    bool gathered = false;
    // The variant's last raster pass: the other writers' raster passes and the tail follow it. Empty: the variant drew nothing,
    // and the VSM gathers no raster passes and no tail.
    std::string lastRasterPass;
    // What finalizing the fallback pages reads of CLod: the occlusion replay state and, when the Reyes queues are reset each
    // frame, their overflow counters.
    std::shared_ptr<org::Buffer> occlusionReplayState;
    std::array<std::shared_ptr<org::Buffer>, 3> reyesOverflow{};
};

// One frame build's virtual shadow map: its resources and its writers, shared by the VSM extension and the CLod shadow
// variant. Whichever is made first makes the resources.
class VirtualShadowMapBuild {
public:
    explicit VirtualShadowMapBuild(VirtualShadowMapBuildOptions options);

    const VirtualShadowMapBuildOptions& Options() const noexcept { return m_options; }
    // Made on the first call, from the build's settings and the host's persistent atlas.
    const VsmResources& Resources();
    VsmCLodWriterLink& CLodLink() noexcept { return m_clodLink; }

    // The passes the VSM's anchors stand for.
    static vsm::Anchors Anchors();
    // The writer contract's view of the resources, for the writers' passes.
    vsm::WriterContext MakeWriterContext();
    // The first frame resets the atlas and its state: a new graph does not know what an older one left. True once.
    bool TakeResetRequest() noexcept;

private:
    void MakeResources();

    VirtualShadowMapBuildOptions m_options;
    std::once_flag m_resourcesMade;
    VsmResources m_resources;
    VsmCLodWriterLink m_clodLink;
    bool m_resetRequested = true;
};

// The virtual shadow map's page management as its own extension ("VirtualShadows", after CLodShadow in the visibility epoch):
// setup, invalidation, marking, allocation, admission, clearing and active blocks before the writers draw; the writers'
// preparation and raster passes; fallback pages, dirty bits and composition after. It provides the resources receivers read.
// Still in BasicRenderer (stage A2a of the CLod library plan): its passes read CLod's view inputs, moved instances and streaming
// upgrades, and keep the CLodShadow pass and resource names.
class VsmExtension final : public org::IRenderGraphExtension, public org::IResourceProvider {
public:
    // Render thread, before a build that makes the VSM: the renderer's directional atlas (page table, physical pages, upgrade
    // upload slots) for the build's settings. Made once, and made again only when the backing resolution or the page count
    // changes (ProducerPersistentState::DirectionalVsmResources).
    static void EnsureDirectionalAtlas(ProducerPersistentState& persistent);
    static uint32_t UpgradeUploadSlotCount();

    explicit VsmExtension(std::shared_ptr<VirtualShadowMapBuild> build);
    ~VsmExtension() override;

    // Its passes read CLod's view and scene inputs (CLodIn::*), as the shadow variant's did.
    const org::ModuleManifest* GetManifest() const override;
    void PrepareForBuild(org::RenderGraph& rg) override;
    void GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses) override;
    std::shared_ptr<org::Resource> ProvideResource(org::ResourceIdentifier const& key) override;
    std::vector<org::ResourceIdentifier> GetSupportedKeys() override;

private:
    // Setup through the dirty hierarchy, with the writers' preparation passes after the wrapped pages are freed.
    void AppendPrelude(std::vector<org::ExternalPassDesc>& outPasses);
    // The writers' raster passes after the CLod variant's; returns the last.
    std::string AppendWriterRasterPasses(std::vector<org::ExternalPassDesc>& outPasses, const std::string& afterPassName);
    void AppendTail(std::vector<org::ExternalPassDesc>& outPasses, const std::string& afterPassName);
    std::shared_ptr<const clod::ICLodInstanceChanges> MovedShadowCasters() const;

    std::shared_ptr<VirtualShadowMapBuild> m_build;
};
