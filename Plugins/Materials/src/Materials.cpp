#include "Materials/Materials.h"

#include <array>
#include <vector>

#include "SlabCore/SlabTables.h"

namespace materials {

namespace {

    template <size_t N>
    std::span<const float> Texels(const std::vector<std::array<float, N>>& values) {
        return { values.empty() ? nullptr : values.front().data(), values.size() * N };
    }

    std::span<const float> Texels(const std::vector<float>& values) {
        return { values.data(), values.size() };
    }

} // namespace

std::span<const LookupTable> LookupTables() {
    static const std::array<LookupTable, 4> tables = [] {
        const slab::SlabTables& baked = slab::BakedSlabTables();
        return std::array<LookupTable, 4>{
            LookupTable{ res::Slab::GgxAlbedo, "Slab GGX Albedo", baked.muCount, baked.roughnessCount, TableFormat::R32G32_Float, 2,
                Texels(baked.ggx) },
            LookupTable{ res::Slab::FonAlbedo, "Slab FON Albedo", baked.muCount, baked.sigmaCount, TableFormat::R32_Float, 1,
                Texels(baked.fon) },
            LookupTable{ res::Slab::SpecularMoments, "Slab Specular Moments", baked.roughnessCount, 1, TableFormat::R32G32B32A32_Float, 4,
                Texels(baked.average) },
            // [fuzz roughness][mu], then the averages row (fuzzRoughnessCount entries, as wide as a mu row).
            LookupTable{ res::Slab::FuzzTable, "Slab Fuzz Table", baked.fuzzMuCount, baked.fuzzRoughnessCount + 1,
                TableFormat::R32G32B32A32_Float, 4, Texels(baked.fuzz) },
        };
    }();
    return tables;
}

} // namespace materials
