#include "Materials/Materials.h"

#include <array>
#include <vector>

#include "SlabCore/SlabDielectric.h"
#include "SlabCore/SlabThinMedium.h"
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
    static const std::array<LookupTable, 5> tables = [] {
        const slab::SlabTables& baked = slab::BakedSlabTables();
        // GgxAlbedo's texels: the split (a, b) and the F82 term c (OP10.2), w unused.
        static const std::vector<std::array<float, 4>> ggx = [&] {
            std::vector<std::array<float, 4>> texels(baked.ggx.size());
            for (size_t i = 0; i < texels.size(); ++i) {
                texels[i] = { baked.ggx[i][0], baked.ggx[i][1], baked.ggxF82[i], 0.0f };
            }
            return texels;
        }();
        // OP10.9's dielectric texels, then (D139) the thin medium's blocks as the GPU reads them (SlabCore ThinMediumGpuTexels): one
        // texture, so no pass and no path tracer library names another resource (W236).
        static const std::vector<std::array<float, 2>> dielectric = [] {
            std::vector<std::array<float, 2>> texels = slab::DielectricTableTexels(slab::BakedDielectricTables());
            const std::vector<std::array<float, 2>>& thin = slab::ThinMediumGpuTexels();
            texels.insert(texels.end(), thin.begin(), thin.end());
            return texels;
        }();
        const slab::DielectricTables& d = slab::BakedDielectricTables();
        return std::array<LookupTable, 5>{
            LookupTable{ res::Slab::GgxAlbedo, "Slab GGX Albedo", baked.muCount, baked.roughnessCount, TableFormat::R32G32B32A32_Float, 4,
                Texels(ggx) },
            LookupTable{ res::Slab::FonAlbedo, "Slab FON Albedo", baked.muCount, baked.sigmaCount, TableFormat::R32_Float, 1,
                Texels(baked.fon) },
            LookupTable{ res::Slab::SpecularMoments, "Slab Specular Moments", baked.roughnessCount, 1, TableFormat::R32G32_Float, 2,
                Texels(baked.average) },
            // [fuzz roughness][mu], then the averages row (fuzzRoughnessCount entries, as wide as a mu row).
            LookupTable{ res::Slab::FuzzTable, "Slab Fuzz Table", baked.fuzzMuCount, baked.fuzzRoughnessCount + 1,
                TableFormat::R32G32B32A32_Float, 4, Texels(baked.fuzz) },
            // OP10.9: (E_R, E_T) per [side][ior][roughness] row, mu across: entering (eta = ior), then leaving (eta = 1 / ior).
            // D139: the thin medium's rows follow (slabClosureThinMedium.hlsli SLAB_THIN_MEDIUM_*_BASE).
            LookupTable{ res::Slab::DielectricAlbedo, "Slab Dielectric Albedo", d.muCount, uint32_t(dielectric.size() / d.muCount),
                TableFormat::R32G32_Float, 2, Texels(dielectric) },
        };
    }();
    return tables;
}

} // namespace materials
