#pragma once

#include <cstdint>
#include <cstddef>
#include <memory>
#include <vector>

#include "BasicRenderer/Scene/Components.h"
#include <DirectXMath.h>

namespace org { class Resource; }

namespace org::services { struct PublishedBufferVersion; }
namespace br::render {
using PublishedGpuBufferVersion = org::services::PublishedBufferVersion;
// The published light tables, in LightManager::CaptureTableImages order. 2 and 3 were the retired spot and point light
// shadow view tables.
inline constexpr std::uint64_t LightInfoTableVariant = 1;
inline constexpr std::uint64_t LightDirectionalViewTableVariant = 4;
inline constexpr std::uint64_t LightActiveIndexTableVariant = 5;
inline constexpr std::size_t LightTableFamilyCount = 3;

struct PublishedDirectionalShadowLight {
    DirectX::XMFLOAT3 direction{}; // The direction its shadows are rendered from (LightManager::GetShadowDirection).
    std::vector<std::uint64_t> viewIDs;
    // Clip page offsets travel with each view (PreparedViewFrameData), never here:
    // this table publishes asynchronously and would trail the view matrices.
};

// A spot or point light with virtual shadow map faces. viewIDs[i] renders face firstFace + i, whose slices start at
// VsmFirstLocalSlice + (firstFace + i) * VsmLocalSlicesPerFace.
struct PublishedLocalShadowLight {
    std::uint32_t lightIndex = 0;
    std::uint32_t firstFace = 0;
    std::vector<std::uint64_t> viewIDs;
};

// What the per-frame constants say about the light tables: the shaders loop over lightCount active indices and take the sun by
// its row and its place among them. Captured with the tables, whose contents they describe.
struct FrameLights {
    std::uint32_t lightCount = 0;
    std::uint32_t directionalLightCount = 0;
    std::uint32_t sunLightIndex = 0xFFFFFFFFu; // LightManager::GetSunLight; both are 0xFFFFFFFF without a sun
    std::uint32_t sunLightSlot = 0xFFFFFFFFu;
};

struct LightTableBuildInput : FrameLights {
    std::uint64_t revision = 0;
    std::vector<PublishedDirectionalShadowLight> directionalShadows;
    std::vector<PublishedLocalShadowLight> localShadows;
    std::vector<std::shared_ptr<org::Resource>> retainedResources;
    std::vector<std::shared_ptr<const std::vector<std::byte>>> tableImages;
};

struct PublishedLightTableState : FrameLights {
    std::uint64_t revision = 0;
    std::vector<PublishedDirectionalShadowLight> directionalShadows;
    std::vector<PublishedLocalShadowLight> localShadows;
    std::vector<std::shared_ptr<org::Resource>> retainedResources;
    std::vector<std::shared_ptr<const std::vector<std::byte>>> tableImages;
    std::vector<std::shared_ptr<const PublishedGpuBufferVersion>> tableVersions;
};

// The values for a frame that commits `published`: the tables publish later than the scene changes, and a frame reads the
// published ones, so their own values go with them. A publication without its tables' buffers (made before there was a graph
// to upload them) leaves the shaders on the light manager's live buffers, which `live` describes.
[[nodiscard]] inline FrameLights SelectFrameLights(const PublishedLightTableState* published, const FrameLights& live) {
    if (published && published->tableVersions.size() == LightTableFamilyCount) return *published;
    return live;
}

} // namespace br::render
