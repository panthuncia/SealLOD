#pragma once

#include <cstdint>
#include <array>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <BasicRenderer/Streaming/ArtifactTypes.h>
#include <BasicRenderer/Streaming/MaterialRequests.h>
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include "BasicRenderer/Assets/TechniqueDescriptor.h"
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"
#include "BasicRenderer/Pipeline/MaterialBinKeys.h"
#include "BasicRenderer/Extensions/ShaderBuffers.h"

class MaterialManager;
namespace org { class Resource; }

namespace org::services { struct PublishedBufferVersion; }
namespace br::render {

using PublishedGpuBufferVersion = org::services::PublishedBufferVersion;
struct MaterialRowArtifact {
    std::uint32_t materialID = 0, materialSlot = 0; std::uint64_t sourceRevision = 0;
    MaterialData base{};
    std::vector<::org::materials::MaterialBindingSpanEntry> bindings; // MaterialUsageBatchEntry::bindings
    std::shared_ptr<const MaterialDescription> programSource; std::string name; // MaterialUsageBatchEntry::programSource, name
    std::uint32_t techniqueRasterFlags = 0; bool techniqueBlend = false; // MaterialUsageBatchEntry::techniqueRasterFlags, techniqueBlend
    std::shared_ptr<const MaterialGraphSource> graphSource; // MaterialUsageBatchEntry::graphSource (OP9.5)
};

// The host rows (PerMaterialCB), indexed by the material slot.
inline constexpr std::uint64_t kMaterialBaseTableVariant = 1;
// The coverage rows (docs/material/Materials_Cutover.md stage 10): PerMaterialCoverageCB, indexed by slot like the host rows.
// Variants 2-5 named the evaluation, OpenPBR, slab and binding span tables, deleted in stage 14e.
inline constexpr std::uint64_t kMaterialCoverageTableVariant = 6;

// A material evaluation bin (MaterialBinKeys.h) and its slot.
struct MaterialBinEntryDTO {
    MaterialBinKey key = 0;
    std::uint32_t slot = 0;
    auto operator<=>(const MaterialBinEntryDTO&) const = default;
};


struct MaterialStateBuildInput {
    std::uint64_t sourceFingerprint = 0;
    std::uint64_t materialRowsRevision = 0;
    std::uint64_t materialRowCount = 0;
    std::uint32_t slotsUsed = 0;
    std::vector<MaterialBinEntryDTO> activeBinKeys;
    // Dense shader-visible raster-bucket table. Index is the stable bucket ID;
    // unused/released entries retain MaterialRasterFlagsNone until a successor
    // publication assigns them again.
    std::vector<MaterialRasterFlags> rasterBucketFlags;
    ArtifactKey baseTableKey{ ArtifactKind::BufferVersion, 0, kMaterialBaseTableVariant };
    ArtifactKey coverageTableKey{ ArtifactKind::BufferVersion, 0, kMaterialCoverageTableVariant };
};

struct PublishedMaterialState {
    std::uint64_t sourceFingerprint = 0;
    std::uint32_t binsUsed = 0;
    std::vector<MaterialBinKey> activeBinKeys;
    std::vector<std::uint32_t> activeBins;
    std::vector<MaterialRasterFlags> rasterBucketFlags;
    std::shared_ptr<const PublishedGpuBufferVersion> baseTable;
    std::shared_ptr<const PublishedGpuBufferVersion> coverageTable;
    // The rows revision both per-slot tables were captured at.
    std::uint64_t materialRowsRevision = 0;

    [[nodiscard]] bool TryGetBin(
        MaterialBinKey key, std::uint32_t& slot) const noexcept {
        for (std::size_t index = 0; index < activeBinKeys.size(); ++index) {
            if (activeBinKeys[index] == key) {
                if (index >= activeBins.size()) return false;
                slot = activeBins[index];
                return true;
            }
        }
        return false;
    }
};


class MaterialRowReservation {
public:
    using ResolveFn = std::function<bool(bool commit)>;
    MaterialRowReservation(std::shared_ptr<const MaterialRowArtifact> row, ResolveFn resolve)
        : m_row(std::move(row)), m_resolve(std::move(resolve)) {}
    ~MaterialRowReservation() { (void)Resolve(false); }
    MaterialRowReservation(const MaterialRowReservation&) = delete;
    MaterialRowReservation& operator=(const MaterialRowReservation&) = delete;
    [[nodiscard]] bool Commit() const { return Resolve(true); }
    [[nodiscard]] const std::shared_ptr<const MaterialRowArtifact>& Row() const noexcept {
        return m_row;
    }

private:
    bool Resolve(bool commit) const {
        std::scoped_lock lock(m_resolveMutex);
        if (m_resolved) return m_committed;
        m_resolved = true;
        m_committed = m_resolve ? m_resolve(commit) : !commit;
        return m_committed;
    }
    std::shared_ptr<const MaterialRowArtifact> m_row;
    ResolveFn m_resolve;
    mutable std::mutex m_resolveMutex;
    mutable bool m_resolved = false;
    mutable bool m_committed = false;
};

struct MaterialRowInput {
    std::uint32_t materialID = 0, materialSlot = 0; std::uint64_t sourceRevision = 0;
    MaterialData base{};
    std::vector<::org::materials::MaterialBindingSpanEntry> bindings;
    std::shared_ptr<const MaterialRowReservation> reservation;
};


void RegisterMaterialStateProducer(AsyncStateGraph& graph);
// Reserved for the generation-safe Latest-successor cutover. Not registered by
// the renderer until internal rebuild generations stop consuming source revisions.
void RegisterMaterialRowProducer(AsyncStateGraph& graph);
void RegisterMaterialUsageBatchProducer(AsyncStateGraph& graph);

} // namespace br::render
