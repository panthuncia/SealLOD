#pragma once

#include <memory>
#include <string_view>
#include <vector>

namespace org { class PixelBuffer; }
class TextureFactory;

// The materials module's closure lookup tables (materials::LookupTables(), Materials/Materials.h; read by
// MaterialsShaders/include/slabTableLoads.hlsli), uploaded once, always resident, and registered under the module's names
// (::materials::res::Slab::GgxAlbedo ...). Float32, read with Load and interpolated in the shader, so lighting and SlabCore's model
// read identical values.
struct SlabLookupResources {
    struct Table {
        std::string_view name; // ::materials::res::Slab::*
        std::shared_ptr<org::PixelBuffer> texture;
    };
    std::vector<Table> tables;
};

SlabLookupResources CreateSlabLookupResources(const TextureFactory& textureFactory);
