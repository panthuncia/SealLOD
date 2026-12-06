#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Resources/TextureDescription.h"

namespace org { class Buffer; class Resource; }

// The directional virtual shadow map's persistent atlas: what outlives a frame graph, so every graph binds the same objects
// and a rebuilt graph neither dematerializes them nor makes a second atlas. A host keeps one (BasicRenderer:
// ProducerPersistentState::directionalVsm) and hands it to each build (VirtualShadowMapBuildOptions::directionalVsm).
namespace vsm {

struct Services;

struct DirectionalAtlas {
    std::shared_ptr<org::Resource> contract;
    // What the VSM writes each frame and receivers in other epochs' graphs read (a host's deferred shading, a transparent
    // pass): the clipmap and camera tables, the page view info, the page metadata (made again with the physical pages) and
    // the statistics. Not aliased.
    std::shared_ptr<org::Resource> clipmapInfo;
    std::shared_ptr<org::Resource> mainCamera;
    std::shared_ptr<org::Resource> shadowCameras;
    std::shared_ptr<org::Resource> pageViewInfo;
    std::shared_ptr<org::Resource> pageMetadata;
    std::shared_ptr<org::Resource> stats;
    // The page table and the dynamic and static physical pages. Not aliased. Made again (new objects) only when the backing
    // resolution or the page count changes; the old ones go with the graphs that hold them. A new graph resets their contents
    // on its first frame.
    std::shared_ptr<org::Resource> pageTable;
    std::shared_ptr<org::Resource> physicalPages;
    std::shared_ptr<org::Resource> staticPhysicalPages;
    uint32_t backingResolution = 0;
    uint32_t physicalPageCount = 0;
    // Upload-heap slots a writer maps from its own thread for page upgrade invalidations (CLod streaming). Persistent, so the
    // slots it holds stay the same across graphs.
    std::vector<std::shared_ptr<org::Resource>> upgradeUploadSlots;
    uint64_t generation = 0;

    void InvalidateGpuState() {
        contract.reset(); clipmapInfo.reset(); mainCamera.reset(); shadowCameras.reset();
        pageViewInfo.reset(); pageMetadata.reset(); stats.reset(); pageTable.reset(); physicalPages.reset();
        staticPhysicalPages.reset(); upgradeUploadSlots.clear();
        backingResolution = 0; physicalPageCount = 0;
        ++generation;
    }
};

// Render thread, before a build that makes the VSM: the atlas for the resolution settings the host's settings service holds.
// Makes what is missing, and the physical pages and their metadata again when the backing resolution or the page count changed.
void EnsureDirectionalAtlas(DirectionalAtlas& atlas, const Services& services);

// How many upgrade upload slots there are: one per frame in flight (the host's numFramesInFlight setting) plus one, at most 8.
uint32_t UpgradeUploadSlotCount(const Services& services);

// An unmaterialized device-local structured buffer for the VSM's own use. Aliasing is allowed only for a buffer with unordered
// access (allowAlias and unorderedAccess): a read-only one is filled by an upload before its first reader, which the alias
// planner cannot see.
std::shared_ptr<org::Buffer> MakeStructuredBuffer(uint32_t elements, uint32_t stride, bool unorderedAccess = true,
    bool unorderedAccessCounter = false, bool nonShaderVisibleUnorderedAccess = false, bool allowAlias = true);

// The atlas textures: the page table and the dirty page hierarchy (one slice per page table slice) and the physical pages for a
// backing resolution and page count.
org::TextureDescription PageTableDescription();
org::TextureDescription PhysicalPagesDescription(uint32_t backingResolution, uint32_t maxPhysicalPages);
org::TextureDescription DirtyHierarchyDescription();

} // namespace vsm
