#pragma once

#include <cstddef>
#include <cstdint>

namespace br::render {

// Plugin: an application plugin's own published state (SARP: grass's scene and scratch). The renderer gives it no meaning.
enum class PublishedFragmentKind : std::uint8_t {
    Materials, TextureImages, Terrain, Geometry, GeometryResidency, DrawRecords, ActiveDrawLists, IndirectWorkloads,
    Plugin, Views, Poses, Lights,
    Modules, // the modules' publications (BrModulePublicationService)
    Count
};

inline constexpr std::size_t kPublishedFragmentCount =
    static_cast<std::size_t>(PublishedFragmentKind::Count);

enum class PublishedResourceUsage : std::uint8_t {
    ShaderResource, UnorderedAccess, IndirectArguments, CopySource, CopyDestination, ActiveDrawList
};

} // namespace br::render
