#include "VSM/VsmAtlas.h"

#include <algorithm>
#include <string>

#include <spdlog/spdlog.h>

#include "Render/MemoryIntrospectionAPI.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"

#include "VSM/VsmLayout.h"
#include "VSM/VsmServices.h"

namespace vsm {

namespace {

constexpr const char* kUsageHint = "Cluster LOD virtual shadow maps";

std::string ResourceName(std::string_view suffix)
{
    return "VSM " + std::string(suffix);
}

// A structured buffer that is never aliased: receivers in other graphs read what the VSM wrote.
std::shared_ptr<org::Buffer> MakePersistentBuffer(uint32_t elements, uint32_t stride, std::string_view name)
{
    auto buffer = MakeStructuredBuffer(elements, stride, true, false, false, false);
    buffer->SetName(ResourceName(name));
    org::memory::SetResourceUsageHint(*buffer, kUsageHint);
    return buffer;
}

} // namespace

std::shared_ptr<org::Buffer> MakeStructuredBuffer(uint32_t elements, uint32_t stride, bool unorderedAccess,
    bool unorderedAccessCounter, bool nonShaderVisibleUnorderedAccess, bool allowAlias)
{
    auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        elements, stride, unorderedAccess, unorderedAccessCounter, nonShaderVisibleUnorderedAccess, rhi::HeapType::DeviceLocal);
    buffer->SetAllowAlias(allowAlias && unorderedAccess);
    return buffer;
}

uint32_t UpgradeUploadSlotCount(const Services& services)
{
    return std::min<uint32_t>(static_cast<uint32_t>(static_cast<uint8_t>(services.TryGetInt("numFramesInFlight").value())) + 1u, 8u);
}

void EnsureDirectionalAtlas(DirectionalAtlas& atlas, const Services& services)
{
    const ResolutionSettings settings = ReadResolutionSettings(services);
    const uint32_t backingResolution = ConfiguredBackingResolution(settings);
    const uint32_t physicalPageCount = ConfiguredMaxPhysicalPageCapacity(settings);

    if (!atlas.pageTable) {
        auto pageTable = org::PixelBuffer::CreateSharedUnmaterialized(PageTableDescription());
        pageTable->SetName(ResourceName("Page Table"));
        org::memory::SetResourceUsageHint(*pageTable, kUsageHint);
        atlas.pageTable = std::move(pageTable);
    }
    if (!atlas.physicalPages || !atlas.staticPhysicalPages || atlas.backingResolution != backingResolution ||
        atlas.physicalPageCount != physicalPageCount) {
        if (atlas.physicalPages) {
            spdlog::info("VSM: new physical page atlas ({} -> {} backing resolution, {} -> {} pages)", atlas.backingResolution,
                backingResolution, atlas.physicalPageCount, physicalPageCount);
        }
        // New objects, never a resize: a graph still running holds the old ones until it retires.
        auto physicalPages = org::PixelBuffer::CreateSharedUnmaterialized(PhysicalPagesDescription(backingResolution, physicalPageCount));
        physicalPages->SetName(ResourceName("Physical Pages"));
        org::memory::SetResourceUsageHint(*physicalPages, kUsageHint);
        auto staticPhysicalPages = org::PixelBuffer::CreateSharedUnmaterialized(PhysicalPagesDescription(backingResolution, physicalPageCount));
        staticPhysicalPages->SetName(ResourceName("Static Physical Pages"));
        org::memory::SetResourceUsageHint(*staticPhysicalPages, kUsageHint);
        atlas.physicalPages = std::move(physicalPages);
        atlas.staticPhysicalPages = std::move(staticPhysicalPages);
        // The page metadata describes the physical pages: made again with them.
        atlas.pageMetadata = MakePersistentBuffer(physicalPageCount, sizeof(CLodVirtualShadowPhysicalPageMeta), "Page Metadata Buffer");
        atlas.backingResolution = backingResolution;
        atlas.physicalPageCount = physicalPageCount;
        ++atlas.generation;
    }
    // What receivers in other epochs' graphs read: the same objects in every graph, so a graph built without the writers' epoch
    // binds what the running one writes. Fixed sizes, made once.
    const auto makeBuffer = [&](std::shared_ptr<org::Resource>& slot, uint32_t elements, uint32_t stride, const char* name) {
        if (!slot) slot = MakePersistentBuffer(elements, stride, name);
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
    const uint32_t slotCount = UpgradeUploadSlotCount(services);
    if (atlas.upgradeUploadSlots.size() != slotCount) {
        atlas.upgradeUploadSlots.clear();
        for (uint32_t slotIndex = 0u; slotIndex < slotCount; ++slotIndex) {
            auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
                CLodVirtualShadowMaxInvalidationInputs,
                sizeof(CLodVirtualShadowUpgradeInvalidationInput),
                false,
                false,
                false,
                rhi::HeapType::Upload);
            buffer->SetName(ResourceName("Upgrade Upload Slot " + std::to_string(slotIndex)));
            org::memory::SetResourceUsageHint(*buffer, kUsageHint);
            atlas.upgradeUploadSlots.push_back(std::move(buffer));
        }
    }
}

org::TextureDescription PageTableDescription()
{
    org::TextureDescription desc;
    org::ImageDimensions dims;
    dims.width = CLodVirtualShadowMaxPageTableResolution;
    dims.height = CLodVirtualShadowMaxPageTableResolution;
    dims.rowPitch = static_cast<uint64_t>(dims.width) * sizeof(uint32_t);
    dims.slicePitch = dims.rowPitch * static_cast<uint64_t>(dims.height);
    desc.imageDimensions.push_back(dims);
    desc.channels = 1;
    desc.format = rhi::Format::R32_UInt;
    desc.hasSRV = true;
    desc.srvFormat = rhi::Format::R32_UInt;
    desc.hasUAV = true;
    desc.uavFormat = rhi::Format::R32_UInt;
    desc.isArray = true;
    desc.arraySize = CLodVirtualShadowMaxSliceCount;
    return desc;
}

org::TextureDescription PhysicalPagesDescription(uint32_t backingResolution, uint32_t maxPhysicalPages)
{
    org::TextureDescription desc;
    org::ImageDimensions dims;
    const uint32_t sanitizedBackingResolution = CLodVirtualShadowSanitizeBackingResolution(backingResolution);
    const uint32_t atlasPagesWide = (std::max)(
        1u,
        CLodVirtualShadowPhysicalAtlasPagesWideFromPhysicalPageCount(maxPhysicalPages, sanitizedBackingResolution));
    const uint32_t atlasPagesHigh = (std::max)(
        1u,
        CLodVirtualShadowPhysicalAtlasPagesHighFromPhysicalPageCount(maxPhysicalPages, sanitizedBackingResolution));
    dims.width = atlasPagesWide * CLodVirtualShadowPhysicalPageSize;
    dims.height = atlasPagesHigh * CLodVirtualShadowPhysicalPageSize;
    dims.rowPitch = static_cast<uint64_t>(dims.width) * sizeof(uint32_t);
    dims.slicePitch = dims.rowPitch * static_cast<uint64_t>(dims.height);
    desc.imageDimensions.push_back(dims);
    desc.channels = 1;
    desc.format = rhi::Format::R32_UInt;
    desc.hasSRV = true;
    desc.srvFormat = rhi::Format::R32_UInt;
    desc.hasUAV = true;
    desc.uavFormat = rhi::Format::R32_UInt;
    return desc;
}

org::TextureDescription DirtyHierarchyDescription()
{
    org::TextureDescription desc;
    org::ImageDimensions dims;
    dims.width = CLodVirtualShadowMaxPageTableResolution;
    dims.height = CLodVirtualShadowMaxPageTableResolution;
    dims.rowPitch = static_cast<uint64_t>(dims.width) * sizeof(uint32_t);
    dims.slicePitch = dims.rowPitch * static_cast<uint64_t>(dims.height);
    desc.imageDimensions.push_back(dims);
    desc.channels = 1;
    desc.format = rhi::Format::R32_UInt;
    desc.hasSRV = true;
    desc.srvFormat = rhi::Format::R32_UInt;
    desc.hasUAV = true;
    desc.uavFormat = rhi::Format::R32_UInt;
    desc.isArray = true;
    desc.arraySize = CLodVirtualShadowMaxSliceCount;
    desc.generateMipMaps = true;
    return desc;
}

} // namespace vsm
