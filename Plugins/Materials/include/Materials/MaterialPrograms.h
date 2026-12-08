#pragma once

// The program model (BasicRenderer docs/material/Materials_Module_Plan.md §3.1, stage 5): what material evaluation writes for a
// lowered slab graph, and the per-family accounting of how live materials render. The host lowers its own material description
// to a slab::SlabGraph (BasicRenderer: MaterialDescriptionLowering) and asks the module for the rest; the module never sees the
// host's description (MM9).

#include <Materials/MaterialGpuTypes.h>
#include <SlabCore/SlabGraph.h>

#include <array>
#include <atomic>
#include <cstdint>

namespace materials {

// How a program renders. Every material is a slab: one whose program no material-evaluation template writes (a mix: the
// composer is not in evaluation) renders as one slab of its base (Single), and is counted as such.
enum class ProgramCategory : uint32_t {
    Slab = 0,           // rendered as its lowered program
    FallbackSingle = 1, // no evaluation template writes the program; rendered as Single
    Count
};

// What material evaluation writes for a program (canonicalSurface.hlsl writes the program as lowered, not a compiler tier fitted
// to fewer closures: the shader has no merged parameters to write). The tier is the template's own: a cover over a slab is two
// closures, a fuzz over a coat over a slab three (the four-closure tier).
struct ProgramSelection {
    uint32_t programTemplate = 0; // slab::ProgramTemplate: Single, SingleCoverage, Layer or Layer2; never 0
    uint32_t tier = 0;            // 0: one closure, 1: two, 2: four
    uint32_t closureCount = 1;
    uint64_t topologyHash = 0;    // slab::TopologyHash: materials with equal hashes share one program
    ProgramCategory category = ProgramCategory::Slab;
    // The registered closure kind (ids 16-31) of the graph's base slab, 0 for none, and its record (SlabDesc::kindRecord).
    uint32_t extensionKind = 0;
    std::array<uint32_t, 4> extensionRecord{};
};

ProgramSelection LowerProgram(const slab::SlabGraph& graph);

// The slab instance row for a selection (template, tier, closure count, topology hash). programId and the binding span are left 0;
// the host's store binds them when it journals the row.
gpu::SlabMaterialInfo MakeSlabRow(const ProgramSelection& selection);

// Live materials per content family and category. The host names its families by index (BasicRenderer: MaterialSourceFamily);
// an index past kMaxFamilies counts as family 0. Thread-safe.
inline constexpr uint32_t kMaxFamilies = 16;
struct BackendFamilyStats {
    uint32_t slab = 0;
    uint32_t fallbackSingle = 0;
};
class BackendStats {
public:
    void Add(uint32_t family, ProgramCategory category) { Counter(family, category).fetch_add(1u, std::memory_order_relaxed); }
    void Remove(uint32_t family, ProgramCategory category) { Counter(family, category).fetch_sub(1u, std::memory_order_relaxed); }
    BackendFamilyStats Family(uint32_t family) const {
        const uint32_t f = family < kMaxFamilies ? family : 0u;
        return { m_counts[f][0].load(std::memory_order_relaxed), m_counts[f][1].load(std::memory_order_relaxed) };
    }

private:
    std::atomic<uint32_t>& Counter(uint32_t family, ProgramCategory category) {
        return m_counts[family < kMaxFamilies ? family : 0u][static_cast<uint32_t>(category) & 1u];
    }
    std::atomic<uint32_t> m_counts[kMaxFamilies][2]{};
};

} // namespace materials
