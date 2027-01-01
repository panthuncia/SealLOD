#include <BasicRenderer/Renderer.h>
#include "OpenRenderGraph/Runtime.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <spdlog/spdlog.h>

#include "Scene/ECS/RendererECSManager.h"
#include "Runtime/Frame/RendererFrameInputs.h"
#include "Integrations/CLod/GeometryBufferStateArtifacts.h"
#include "Runtime/Settings/SettingsManager.h"
#include "OpenRenderGraph/OpenRenderGraph.h"
#include <ORGClusterLOD/Runtime/CLodDiagnostics.h>
#include "Integrations/CLod/MeshManager.h"
#include <ORGClusterLOD/Runtime/CLodTelemetry.h>
#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Pipeline/CLodOptions.h"
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"
#include "Scene/Objects/IndirectStateArtifacts.h"
#include <BasicRenderer/Extensions/ResourceComponent.h>
#include "Scene/Objects/ObjectManager.h"
#include <BasicRenderer/Extensions/VirtualShadowCasterProvider.h>
#include "Runtime/Settings/RendererSettingsHelpers.h"
#include <filesystem>
#include <fstream>
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>
#include "Runtime/IO/ReadbackCaptureService.h"

namespace {
constexpr const char* CLodVisibilityTelemetryDebugSettingName = "clodVisibilityTelemetryDebug";
constexpr const char* CLodVirtualShadowTelemetryDebugSettingName = "clodVirtualShadowTelemetryDebug";

// scripts/clod_culling_compare.py reads this line. Silent unless the kernels were compiled with CLOD_CULLING_LIST_COUNTERS.
void LogCLodCullingLists(const char* view, uint64_t frame, const org::clod::CLodWorkGraphTelemetryCounters& decoded)
{
    constexpr const char* names[] = { "raster", "raster_hash", "voxels", "voxels_hash", "rays", "rays_hash", "nodes", "levels", "kept", "leaves", "runs" };
    constexpr std::size_t perPhase = std::size(names);
    constexpr auto base = static_cast<std::size_t>(org::clod::CLodWorkGraphCounterIndex::CullingLists);
    static_assert(static_cast<std::size_t>(org::clod::CLodWorkGraphCounterIndex::CullingListsLast) + 1u == base + 2u * perPhase);
    std::string text;
    bool any = false;
    for (std::size_t i = 0; i < 2u * perPhase; ++i) {
        const uint32_t value = decoded.counters[base + i];
        any = any || value != 0u;
        text += ' ' + std::string(names[i % perPhase]) + (i < perPhase ? "1=" : "2=") + std::to_string(value);
    }
    if (any) spdlog::info("SARP CLOD culling lists: view={} frame={}{}", view, frame, text);
}

bool ReadTruthyEnvironmentFlag(const char* name)
{
    char* value = nullptr;
    size_t valueSize = 0;
    if (_dupenv_s(&value, &valueSize, name) != 0 || value == nullptr) {
        return false;
    }

    const bool result =
        std::strcmp(value, "1") == 0 ||
        _stricmp(value, "true") == 0 ||
        _stricmp(value, "yes") == 0 ||
        _stricmp(value, "on") == 0;
    std::free(value);
    return result;
}

bool IsCLodVisibilityTelemetryEnabledByEnvironment() {
    char* value = nullptr;
    size_t len = 0;
    if (_dupenv_s(&value, &len, "SARP_CLOD_VISIBILITY_TELEMETRY") != 0 || value == nullptr) {
        return false;
    }
    const bool enabled = value[0] == '1' || value[0] == 't' || value[0] == 'T' || value[0] == 'y' || value[0] == 'Y';
    free(value);
    return enabled;
}

bool IsCLodVisibilityTelemetryDebugEnabled() {
	return IsCLodVisibilityTelemetryEnabledByEnvironment() ||
		SettingsManager::GetInstance().getSettingGetter<bool>(CLodVisibilityTelemetryDebugSettingName)();
}

bool IsCLodVirtualShadowTelemetryDebugEnabled()
{
    return ReadTruthyEnvironmentFlag("SARP_CLOD_VSM_TELEMETRY") ||
        SettingsManager::GetInstance().getSettingGetter<bool>(
            CLodVirtualShadowTelemetryDebugSettingName)();
}

// Clears an in-flight flag once every callback holding this has run or been
// dropped: a capture anchored to a pass that never prepares is discarded without
// calling back.
struct ReadbackInFlightRelease {
    explicit ReadbackInFlightRelease(std::shared_ptr<std::atomic_bool> inFlightFlag) : flag(std::move(inFlightFlag)) {}
    ReadbackInFlightRelease(const ReadbackInFlightRelease&) = delete;
    ReadbackInFlightRelease& operator=(const ReadbackInFlightRelease&) = delete;
    ~ReadbackInFlightRelease() { flag->store(false, std::memory_order_release); }

    std::shared_ptr<std::atomic_bool> flag;
};

// Joins one phase-1 raster path's histogram (exact clusters per bucket) with its
// indirect arguments (dispatch groups) and logs them with the bucket's flags.
struct RasterBucketAudit {
    const char* path = "";
    std::uint64_t frame = 0;
    std::vector<std::uint32_t> flags; // MaterialRasterFlags
    std::shared_ptr<ReadbackInFlightRelease> inFlight;
    std::mutex mutex;
    std::optional<std::vector<std::byte>> histogram;
    std::optional<std::vector<std::byte>> args;

    void SetHistogram(std::vector<std::byte> data) {
        std::lock_guard lock(mutex);
        histogram = std::move(data);
        TryReport();
    }

    void SetArgs(std::vector<std::byte> data) {
        std::lock_guard lock(mutex);
        args = std::move(data);
        TryReport();
    }

private:
    void TryReport() const {
        if (!histogram || !args) return;
        const auto bucketCount = (std::min)(histogram->size() / sizeof(std::uint32_t),
            args->size() / sizeof(org::clod::RasterizeClustersCommand));
        std::uint32_t nonZero = 0;
        std::uint64_t totalClusters = 0, totalGroups = 0;
        std::uint64_t alphaTestClusters = 0, doubleSidedClusters = 0, skinnedClusters = 0;
        for (std::size_t bucket = 0; bucket < bucketCount; ++bucket) {
            std::uint32_t clusters = 0;
            std::memcpy(&clusters, histogram->data() + bucket * sizeof(clusters), sizeof(clusters));
            org::clod::RasterizeClustersCommand command{};
            std::memcpy(&command, args->data() + bucket * sizeof(command), sizeof(command));
            const std::uint64_t groups = static_cast<std::uint64_t>(command.dispatchX) *
                command.dispatchY * command.dispatchZ;
            if (clusters == 0u && groups == 0u) continue;

            const bool flagsKnown = bucket < flags.size();
            const std::uint32_t bucketFlags = flagsKnown ? flags[bucket] : 0u;
            const bool alphaTest = (bucketFlags & MaterialRasterFlagsAlphaTest) != 0u;
            const bool doubleSided = (bucketFlags & MaterialRasterFlagsDoubleSided) != 0u;
            const bool displacement = (bucketFlags & MaterialRasterFlagsGeometricDisplacement) != 0u;
            const bool skinned = (bucketFlags & MaterialRasterFlagsSkinned) != 0u;
            ++nonZero;
            totalClusters += clusters;
            totalGroups += groups;
            if (alphaTest) alphaTestClusters += clusters;
            if (doubleSided) doubleSidedClusters += clusters;
            if (skinned) skinnedClusters += clusters;
            spdlog::info(
                "SARP CLOD phase-1 raster bucket: frame={} path={} bucket={} clusters={} groups={} "
                "flags=0x{:x} flags_known={} alpha_test={} double_sided={} displacement={} skinned={}",
                frame, path, bucket, clusters, groups,
                bucketFlags, flagsKnown ? 1 : 0, alphaTest ? 1 : 0, doubleSided ? 1 : 0, displacement ? 1 : 0, skinned ? 1 : 0);
        }
        spdlog::info(
            "SARP CLOD phase-1 raster buckets: frame={} path={} buckets={} nonzero={} clusters={} groups={} "
            "alpha_test_clusters={} double_sided_clusters={} skinned_clusters={}",
            frame, path, bucketCount, nonZero, totalClusters, totalGroups,
            alphaTestClusters, doubleSidedClusters, skinnedClusters);
    }
};

// The immutable CPU images a visible cluster's mesh and LOD are resolved through.
// Draw records are not used for identity: the static import path leaves their
// expectedMeshIdentity fields zero.
struct VisibleClusterTables {
    const std::vector<std::byte>& drawRecords;
    const std::vector<std::byte>& meshTemplates;
    const std::vector<std::byte>& meshMetadata;
    const org::clod::CLodClusterPlaces& places;
};

// Attributes phase-1 visible clusters to meshes. Hardware records fill the buffer
// from the start; software records fill it from the end (index = capacity - 1 - i).
void LogVisibleClusterAttribution(std::uint64_t frame, const std::vector<std::byte>& records, std::uint32_t hwReported,
    std::uint32_t swReported, std::uint32_t capacity, const VisibleClusterTables& tables) {
    constexpr std::size_t recordBytes = sizeof(std::uint32_t) * 4u;
    constexpr std::size_t kMeshesToLog = 30u;
    constexpr std::uint32_t kVoxelFlag = 0x80000000u;

    const auto available = static_cast<std::uint32_t>((std::min<std::size_t>)(records.size() / recordBytes, UINT32_MAX));
    const std::uint32_t recordCapacity = capacity != 0u ? (std::min)(capacity, available) : available;
    const std::uint32_t hwCount = (std::min)(hwReported, recordCapacity);
    const std::uint32_t swCount = (std::min)(swReported, recordCapacity - hwCount);
    const std::size_t drawRecordCount = tables.drawRecords.size() / sizeof(InstanceDrawRecordCB);
    const std::size_t meshTemplateCount = tables.meshTemplates.size() / sizeof(PerMeshInstanceCB);
    const std::size_t metadataCount = tables.meshMetadata.size() / sizeof(org::clod::CLodMeshMetadata);

    struct MeshRow {
        std::uint32_t metadataIndex = 0;
        org::clod::CLodMeshMetadata metadata{};
        std::uint32_t sw = 0, hw = 0, instances = 0;
        std::uint64_t depthSum = 0, depthSamples = 0, atDepth0 = 0;
        std::uint32_t depthMin = UINT32_MAX, depthMax = 0;
        org::clod::CLodMeshSource source;
        bool hasSource = false;
    };
    std::vector<MeshRow> rows;
    std::unordered_map<std::uint32_t, std::uint32_t> rowByMetadataIndex;
    constexpr std::int32_t kUnresolved = -1, kInvalid = -2;
    std::vector<std::int32_t> rowByDrawRecord(drawRecordCount, kUnresolved);
    std::uint64_t voxelSkipped = 0, invalidRecords = 0, hwAttributed = 0, swAttributed = 0;

    const auto resolveRow = [&](std::uint32_t drawRecordIndex) -> std::int32_t {
        InstanceDrawRecordCB drawRecord{};
        std::memcpy(&drawRecord, tables.drawRecords.data() + drawRecordIndex * sizeof(InstanceDrawRecordCB), sizeof(drawRecord));
        if (drawRecord.meshTemplateIndex >= meshTemplateCount) return kInvalid;
        PerMeshInstanceCB meshTemplate{};
        std::memcpy(&meshTemplate, tables.meshTemplates.data() + drawRecord.meshTemplateIndex * sizeof(PerMeshInstanceCB), sizeof(meshTemplate));
        if (meshTemplate.clodMeshMetadataIndex >= metadataCount) return kInvalid;
        const auto [found, inserted] = rowByMetadataIndex.try_emplace(
            meshTemplate.clodMeshMetadataIndex, static_cast<std::uint32_t>(rows.size()));
        if (inserted) {
            auto& row = rows.emplace_back();
            row.metadataIndex = meshTemplate.clodMeshMetadataIndex;
            std::memcpy(&row.metadata, tables.meshMetadata.data() + meshTemplate.clodMeshMetadataIndex * sizeof(org::clod::CLodMeshMetadata), sizeof(org::clod::CLodMeshMetadata));
            const std::uint64_t identity = (static_cast<std::uint64_t>(row.metadata.meshIdentityHi) << 32u) | row.metadata.meshIdentityLo;
            std::lock_guard lock(org::clod::g_clodMeshSources.mutex);
            if (const auto known = org::clod::g_clodMeshSources.meshes.find(identity); known != org::clod::g_clodMeshSources.meshes.end()) {
                row.source = known->second;
                row.hasSource = true;
            }
        }
        return static_cast<std::int32_t>(found->second);
    };

    const auto visit = [&](std::uint32_t recordIndex, bool software) {
        std::array<std::uint32_t, 4> words{};
        std::memcpy(words.data(), records.data() + recordIndex * recordBytes, recordBytes);
        if ((words[3] & kVoxelFlag) != 0u) {
            ++voxelSkipped;
            return;
        }
        const std::uint32_t drawRecordIndex = words[0] >> org::clod::PackedVisibleClusterViewBits;
        if (drawRecordIndex >= drawRecordCount) {
            ++invalidRecords;
            return;
        }
        auto& rowIndex = rowByDrawRecord[drawRecordIndex];
        const bool firstClusterOfInstance = rowIndex == kUnresolved;
        if (firstClusterOfInstance) rowIndex = resolveRow(drawRecordIndex);
        if (rowIndex == kInvalid) {
            ++invalidRecords;
            return;
        }
        auto& row = rows[static_cast<std::size_t>(rowIndex)];
        if (firstClusterOfInstance) ++row.instances;
        if (software) {
            ++row.sw;
            ++swAttributed;
        } else {
            ++row.hw;
            ++hwAttributed;
        }
        // Of whichever part a portal reached; the depth is 0 at the finest level.
        const auto cluster = org::clod::DecodePackedVisibleCluster(reinterpret_cast<const std::byte*>(words.data()));
        const auto place = tables.places.Find(cluster.pageAddress, cluster.localMeshletIndex);
        if (place.group != org::clod::kCLodDiagnosticInvalid) {
            row.depthSum += place.depth;
            ++row.depthSamples;
            if (place.depth == 0u) ++row.atDepth0;
            row.depthMin = (std::min<std::uint32_t>)(row.depthMin, place.depth);
            row.depthMax = (std::max<std::uint32_t>)(row.depthMax, place.depth);
        }
    };
    for (std::uint32_t i = 0; i < hwCount; ++i) visit(i, false);
    for (std::uint32_t i = 0; i < swCount; ++i) visit(recordCapacity - 1u - i, true);

    const auto bySoftwareClusters = [](const MeshRow& a, const MeshRow& b) {
        return a.sw != b.sw ? a.sw > b.sw : a.hw > b.hw;
    };
    const std::size_t rowsToLog = (std::min)(rows.size(), kMeshesToLog);
    std::partial_sort(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(rowsToLog), rows.end(), bySoftwareClusters);

    spdlog::info(
        "SARP CLOD cluster attribution summary: frame={} hw_reported={} sw_reported={} capacity={} hw_clusters={} sw_clusters={} "
        "voxel_skipped={} invalid_records={} meshes={}",
        frame, hwReported, swReported, recordCapacity, hwAttributed, swAttributed, voxelSkipped, invalidRecords, rows.size());
    for (std::size_t rank = 0; rank < rowsToLog; ++rank) {
        const auto& row = rows[rank];
        const int alpha = row.hasSource ? ((row.source.rasterFlags & MaterialRasterFlagsAlphaTest) != 0u ? 1 : 0) : -1;
        const int doubleSided = row.hasSource ? ((row.source.rasterFlags & MaterialRasterFlagsDoubleSided) != 0u ? 1 : 0) : -1;
        const bool hasDepth = row.depthSamples != 0u;
        spdlog::info(
            "SARP CLOD cluster attribution: frame={} rank={} mesh={} name=\"{}\" sw_clusters={} hw_clusters={} instances={} "
            "alpha={} double_sided={} lod_levels={} max_depth={} selected_depth_min={} selected_depth_avg={:.2f} "
            "selected_depth_max={} selected_at_depth0={}",
            frame, rank, row.metadataIndex, row.source.name.empty() ? "unregistered" : row.source.name.c_str(),
            row.sw, row.hw, row.instances, alpha, doubleSided,
            row.metadata.lodLevelCount, row.metadata.maxDepth,
            hasDepth ? static_cast<std::int64_t>(row.depthMin) : -1,
            hasDepth ? static_cast<double>(row.depthSum) / static_cast<double>(row.depthSamples) : -1.0,
            hasDepth ? static_cast<std::int64_t>(row.depthMax) : -1,
            row.atDepth0);
    }
}

}

void Renderer::MaybeRequestCLodVisibilityTelemetry() {
    if (!currentRenderGraph) {
        return;
    }

    if (!IsCLodVisibilityTelemetryDebugEnabled()) {
        if (m_clodVisibilityTelemetryDebugEnabledByRenderer) {
            org::clod::SetCLodTelemetryRequested(org::clod::CLodTelemetryRequester::VisibilityDebug, false);
            m_clodVisibilityTelemetryDebugEnabledByRenderer = false;
            m_loggedCLodVisibilityTelemetryEnabled = false;
        }
        return;
    }

    org::clod::SetCLodTelemetryRequested(org::clod::CLodTelemetryRequester::VisibilityDebug, true);
    m_clodVisibilityTelemetryDebugEnabledByRenderer = true;

    if (!m_loggedCLodVisibilityTelemetryEnabled) {
        spdlog::info(
            "SARP CLOD visibility telemetry debug enabled (setting '{}' or SARP_CLOD_VISIBILITY_TELEMETRY).",
            CLodVisibilityTelemetryDebugSettingName);
        m_loggedCLodVisibilityTelemetryEnabled = true;
    }

    constexpr uint64_t kCaptureIntervalFrames = 30;
    if (m_lastCLodVisibilityTelemetryRequestFrame != UINT64_MAX &&
        m_totalFramesRendered - m_lastCLodVisibilityTelemetryRequestFrame < kCaptureIntervalFrames) {
        return;
    }
    if (m_clodTelemetryReadbackPending ||
        m_clodRasterArgsReadbackPending ||
        m_clodVisibleCounterReadbackPending ||
        m_clodVisibleRecordsReadbackPending ||
        m_clodReplayStateReadbackPending) {
        return;
    }

    auto* readbackService = m_readbackCaptures.get();
    if (!readbackService) {
        return;
    }

    using org::clod::CLodDiagnosticBuffer;
    constexpr auto kVisibility = org::clod::CLodDiagnosticVariant::VisibilityBuffer;
    const std::shared_ptr<org::Resource> telemetryResource = org::clod::FindCLodDiagnosticBuffer(kVisibility, CLodDiagnosticBuffer::WorkGraphTelemetry);
    const std::shared_ptr<org::Resource> visibleCounterResource =
        org::clod::FindCLodDiagnosticBuffer(kVisibility, CLodDiagnosticBuffer::VisibleClustersCounter);
    const std::shared_ptr<org::Resource> visibleRecordsResource = org::clod::FindCLodDiagnosticBuffer(kVisibility, CLodDiagnosticBuffer::VisibleClusters);
    const std::shared_ptr<org::Resource> rasterArgsResource =
        org::clod::FindCLodDiagnosticBuffer(kVisibility, CLodDiagnosticBuffer::Phase1RasterIndirectArgs);
    const std::shared_ptr<org::Resource> replayStateResource = org::clod::FindCLodDiagnosticBuffer(kVisibility, CLodDiagnosticBuffer::OcclusionReplayState);

    if (!telemetryResource || !rasterArgsResource || !visibleCounterResource ||
        !visibleRecordsResource || !replayStateResource) {
        return;
    }

    const auto hwHistogramResource = org::clod::FindCLodDiagnosticBuffer(kVisibility, CLodDiagnosticBuffer::Phase1RasterHistogram);
    const auto swHistogramResource = org::clod::FindCLodDiagnosticBuffer(kVisibility, CLodDiagnosticBuffer::Phase1SwRasterHistogram);
    const auto swArgsResource = org::clod::FindCLodDiagnosticBuffer(kVisibility, CLodDiagnosticBuffer::Phase1SwRasterIndirectArgs);

    const auto swVisibleCounterResource = org::clod::FindCLodDiagnosticBuffer(kVisibility, CLodDiagnosticBuffer::Phase1SwVisibleClustersCounter);
    const std::uint32_t visibleClusterCapacity = org::clod::FindCLodVisibleClusterCapacity(kVisibility);

    const uint64_t requestedFrame = m_totalFramesRendered;
    m_lastCLodVisibilityTelemetryRequestFrame = requestedFrame;
    m_clodTelemetryReadbackPending = true;
    m_clodRasterArgsReadbackPending = true;
    m_clodVisibleCounterReadbackPending = true;
    m_clodVisibleRecordsReadbackPending = true;
    m_clodReplayStateReadbackPending = true;

    uint32_t primaryActiveSetWorkloads = 0u;
    uint32_t primaryActiveSetMembers = 0u;
    struct VisibleRecordAudit {
        std::mutex mutex;
        std::optional<std::uint32_t> count;
        std::optional<std::uint32_t> swCount;
        std::optional<std::vector<std::byte>> indices;
        std::shared_ptr<const std::vector<std::byte>> drawRecords;
        std::shared_ptr<const br::render::PublishedGpuBufferVersion> meshTemplatesVersion;
        std::shared_ptr<const br::render::PublishedGpuBufferVersion> meshMetadataVersion;
        std::shared_ptr<const org::clod::CLodClusterPlaces> clusterPlaces;
        std::uint32_t capacity = 0;
        bool attributed = false;
        std::unordered_set<std::uint32_t> allowed;
        std::uint32_t residentDrawRecordCount = 0;
        std::uint64_t drawRecordsRevision = 0;
        std::uint64_t indirectRevision = 0;
        bool reported = false;

        void TryReport(std::uint64_t frame) {
            std::lock_guard lock(mutex);
            if (!attributed && count && swCount && indices && drawRecords) {
                attributed = true;
                const auto meshTemplates = meshTemplatesVersion ? meshTemplatesVersion->MaterializeCpuImage() : nullptr;
                const auto meshMetadata = meshMetadataVersion ? meshMetadataVersion->MaterializeCpuImage() : nullptr;
                if (meshTemplates && meshMetadata && clusterPlaces) {
                    LogVisibleClusterAttribution(frame, *indices, *count, *swCount, capacity,
                        VisibleClusterTables{*drawRecords, *meshTemplates, *meshMetadata, *clusterPlaces});
                } else {
                    spdlog::warn("SARP CLOD cluster attribution: frame={} geometry CPU images unavailable (templates={} metadata={} pages={}).",
                        frame, meshTemplates != nullptr, meshMetadata != nullptr, clusterPlaces != nullptr);
                }
            }
            if (reported || !count || !indices) return;
            constexpr std::size_t recordBytes = sizeof(std::uint32_t) * 4u;
            const auto available = static_cast<std::uint32_t>(indices->size() / recordBytes);
            const auto used = (std::min)(*count, available);
            std::uint32_t matched = 0, unpublished = 0, outOfRange = 0;
            for (std::uint32_t i = 0; i < used; ++i) {
                std::uint32_t packedIdentity = 0;
                std::memcpy(&packedIdentity, indices->data() + i * recordBytes, sizeof(packedIdentity));
                const auto drawRecordIndex = packedIdentity >> org::clod::PackedVisibleClusterViewBits;
                if (drawRecordIndex >= residentDrawRecordCount) ++outOfRange;
                if (allowed.contains(drawRecordIndex)) ++matched; else ++unpublished;
            }
            reported = true;
            basic_telemetry::SetGauge("BasicRenderer.CLod.Readback.VisibleRecordsMatched", matched);
            basic_telemetry::SetGauge("BasicRenderer.CLod.Readback.VisibleRecordsUnpublished", unpublished);
            basic_telemetry::SetGauge("BasicRenderer.CLod.Readback.VisibleRecordsOutOfRange", outOfRange);
            spdlog::info(
                "SARP CLOD visible-record audit: frame={} draw_revision={} indirect_revision={} "
                "visible={} available={} allowed={} matched={} unpublished={} out_of_range={}",
                frame, drawRecordsRevision, indirectRevision, *count, available, allowed.size(),
                matched, unpublished, outOfRange);
        }
    };
    auto visibleTransformAudit = std::make_shared<VisibleRecordAudit>();
    visibleTransformAudit->capacity = visibleClusterCapacity;
    if (m_pMeshManager) visibleTransformAudit->clusterPlaces = m_pMeshManager->GetCLodGeometryStore().ClusterPlaces();
    if (const auto published = m_context.publishedRendererState) {
        visibleTransformAudit->drawRecordsRevision = published->drawRecords.revision;
        visibleTransformAudit->indirectRevision = published->indirectWorkloads.revision;
        const auto objects = published->drawRecords.payload.Get<br::render::PublishedObjectBufferState>();
        const auto indirect = published->indirectWorkloads.payload.Get<br::render::PublishedIndirectState>();
        const auto drawVersion = objects ? objects->FindVersion(br::render::kObjectDrawRecordVariant) : nullptr;
        const auto generationVersion = objects ? objects->FindVersion(br::render::kObjectVisibilityGenerationVariant) : nullptr;
        visibleTransformAudit->residentDrawRecordCount = drawVersion
            ? static_cast<std::uint32_t>((std::min<std::uint64_t>)(drawVersion->elementCount, UINT32_MAX)) : 0u;
        const auto drawBytes = drawVersion ? drawVersion->MaterializeCpuImage() : nullptr;
        visibleTransformAudit->drawRecords = drawBytes;
        if (const auto geometry = published->geometry.selectedState.Get<br::render::PublishedGeometryBufferState>()) {
            // Catalog variants from MeshManager's geometry buffer definitions.
            constexpr std::uint64_t kMeshTemplatesVariant = 2u, kMeshMetadataVariant = 5u;
            for (std::size_t i = 0; i < geometry->buffers.size() && i < geometry->versions.size(); ++i) {
                const auto variant = geometry->buffers[i].catalogVariant;
                if (variant == kMeshTemplatesVariant) visibleTransformAudit->meshTemplatesVersion = geometry->versions[i];
                else if (variant == kMeshMetadataVariant) visibleTransformAudit->meshMetadataVersion = geometry->versions[i];
            }
        }
        const auto generationBytes = generationVersion ? generationVersion->MaterializeCpuImage() : nullptr;
        if (drawBytes && generationBytes && indirect) {
            for (const auto& active : indirect->activeListVersions) {
                const auto activeBytes = active.version ? active.version->MaterializeCpuImage() : nullptr;
                if (!activeBytes) continue;
                const auto activeByteCount = (std::min<std::size_t>)(activeBytes->size(),
                    static_cast<std::size_t>(active.version->elementCount) * sizeof(br::render::ActiveDrawEntryDTO));
                for (std::size_t offset = 0; offset + sizeof(br::render::ActiveDrawEntryDTO) <= activeByteCount;
                    offset += sizeof(br::render::ActiveDrawEntryDTO)) {
                    br::render::ActiveDrawEntryDTO entry{};
                    std::memcpy(&entry, activeBytes->data() + offset, sizeof(entry));
                    const auto generationOffset = static_cast<std::size_t>(entry.drawRecordIndex) * sizeof(std::uint32_t);
                    const auto drawOffset = static_cast<std::size_t>(entry.drawRecordIndex) * sizeof(InstanceDrawRecordCB);
                    if (generationOffset + sizeof(std::uint32_t) > generationBytes->size() ||
                        drawOffset + sizeof(InstanceDrawRecordCB) > drawBytes->size()) continue;
                    std::uint32_t generation = 0;
                    std::memcpy(&generation, generationBytes->data() + generationOffset, sizeof(generation));
                    if (generation != entry.generation) continue;
                    visibleTransformAudit->allowed.insert(entry.drawRecordIndex);
                }
            }
        }
    }
    if (auto* objectManager = m_pObjectManager.get()) {
        auto activeStats = objectManager->SnapshotActiveDrawSetDebugStats();
        std::uint64_t totalSpan = 0;
        std::uint64_t totalLive = 0;
        std::uint64_t totalTombstoneEstimate = 0;
        std::uint64_t totalCpuMatches = 0;
        std::uint64_t totalCpuStale = 0;
        std::uint64_t totalCpuOutOfRange = 0;
        for (const auto& row : activeStats) {
            totalSpan += row.span;
            totalLive += row.liveSize;
            totalTombstoneEstimate += row.tombstoneEstimate;
            totalCpuMatches += row.cpuGenerationMatches;
            totalCpuStale += row.cpuGenerationStale;
            totalCpuOutOfRange += row.cpuGenerationOutOfRange;
        }
        primaryActiveSetWorkloads = static_cast<uint32_t>(activeStats.size());
        primaryActiveSetMembers = static_cast<uint32_t>((std::min<std::uint64_t>)(totalLive, UINT32_MAX));
        spdlog::info(
            "SARP CLOD active-set CPU telemetry: frame={} workloads={} span={} live={} tombstone_est={} cpu_match={} cpu_stale={} cpu_oob={}",
            requestedFrame,
            activeStats.size(),
            totalSpan,
            totalLive,
            totalTombstoneEstimate,
            totalCpuMatches,
            totalCpuStale,
            totalCpuOutOfRange);

        const std::size_t rowsToLog = (std::min<std::size_t>)(activeStats.size(), 6u);
        for (std::size_t i = 0; i < rowsToLog; ++i) {
            const auto& row = activeStats[i];
            const auto bad = row.cpuGenerationStale + row.cpuGenerationOutOfRange;
            if (i >= 3u && bad == 0u) {
                break;
            }
            spdlog::info(
                "SARP CLOD active-set CPU workload[{}]: frame={} blend={} phase={} clodOnly={} span={} live={} tombstone_est={} cpu_match={} cpu_stale={} cpu_oob={}",
                i,
                requestedFrame,
                row.workloadKey.BlendBits(),
                row.workloadKey.renderPhase.hash,
                row.workloadKey.clodOnly ? 1 : 0,
                row.span,
                row.liveSize,
                row.tombstoneEstimate,
                row.cpuGenerationMatches,
                row.cpuGenerationStale,
                row.cpuGenerationOutOfRange);
        }
    }

    // The rays' own culling view, which a frame with one walk for both does not have.
    if (const auto rays = org::clod::FindCLodDiagnosticBuffer(org::clod::CLodDiagnosticVariant::RayTracing, CLodDiagnosticBuffer::WorkGraphTelemetry)) {
        readbackService->RequestGraphResourceCapture("CLodRayTracing::HierarchicalCullingPass1", org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::RayTracing, org::clod::CLodDiagnosticBuffer::WorkGraphTelemetry), org::RangeSpec{},
            [requestedFrame](br::ReadbackCaptureResult&& result) {
                org::clod::CLodWorkGraphTelemetryCounters decoded{};
                if (result.data.size() < sizeof(decoded.counters)) return;
                std::memcpy(decoded.counters.data(), result.data.data(), sizeof(decoded.counters));
                LogCLodCullingLists("rays", requestedFrame, decoded);
            });
    }

    readbackService->RequestGraphResourceCapture(
        "CLodOpaque::RasterizeClustersPass2",
        org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::WorkGraphTelemetry),
        org::RangeSpec{},
        [this, requestedFrame, primaryActiveSetWorkloads, primaryActiveSetMembers](br::ReadbackCaptureResult&& result) {
            m_clodTelemetryReadbackPending = false;

            constexpr size_t telemetryBytes = sizeof(uint32_t) * static_cast<size_t>(org::clod::CLodWorkGraphCounterCount);
            if (result.data.size() < telemetryBytes) {
                spdlog::warn(
                    "SARP CLOD visibility telemetry: frame={} work-graph payload too small ({} bytes).",
                    requestedFrame,
                    result.data.size());
                return;
            }

            org::clod::CLodWorkGraphTelemetryCounters decoded{};
            std::memcpy(decoded.counters.data(), result.data.data(), telemetryBytes);
            LogCLodCullingLists("opaque", requestedFrame, decoded);
            auto counter = [&](org::clod::CLodWorkGraphCounterIndex idx) -> uint32_t {
                return decoded.counters[static_cast<size_t>(idx)];
            };
            const auto publishCounter = [&](std::string_view name,
                org::clod::CLodWorkGraphCounterIndex index) {
                basic_telemetry::SetGauge(name,
                    static_cast<std::int64_t>(counter(index)));
            };
            auto distributionCounter = [&](uint32_t depthBin, uint32_t footprintBin) -> uint32_t {
                constexpr uint32_t footprintBinCount = 6u;
                const auto index = static_cast<size_t>(org::clod::CLodWorkGraphCounterIndex::VoxelRasterDistributionBinBase) +
                    depthBin * footprintBinCount + footprintBin;
                return decoded.counters[index];
            };

            const uint32_t traversalLeaves = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesLeafNodeRecords);
            const uint32_t nonresidentLeaves = counter(org::clod::CLodWorkGraphCounterIndex::SegmentEvaluateNonResidentRefinedChildThreads);
            org::clod::PublishCLodTelemetrySnapshot(org::clod::g_clodPrimaryVisibility, org::clod::CLodPrimaryVisibilitySnapshot{
                .frame = requestedFrame,
                .traversalLeaves = traversalLeaves,
                .errorRejectedLeaves = counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesRejectedByErrorRecords),
                .residentLeaves = traversalLeaves > nonresidentLeaves ? traversalLeaves - nonresidentLeaves : 0u,
                .nonresidentLeaves = nonresidentLeaves,
                .visibleClusterWrites = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullVisibleClusterWrites),
                .bucketRecordsDispatched = counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullBucketRecordsDispatched),
                .histogramInputs = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortHistogramInputs),
                .histogramTriangleContributors = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortHistogramTriangleContributors),
                .compactionInputs = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionInputs),
                .compactionTriangleEmitted = counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionTriangleEmitted),
                .rasterInitializationFailures = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInitFailed),
                .sourceGroupMismatches = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderSourceGroupMismatch),
                .outputTriangles = counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderOutputTriangles),
                .activeSetWorkloads = primaryActiveSetWorkloads,
                .activeSetMembers = primaryActiveSetMembers,
                .depthTileOccupancyAvailable = false,
            });

            // Keep the GPU readback boundaries in structured telemetry.  These
            // counters are specifically intended to distinguish missing scene
            // admission from traversal, bucket, mesh-shader, and pixel-stage
            // collapses in automated runs; the log-only diagnostic was too easy
            // to lose when the host exits immediately after benchmarking.
            basic_telemetry::SetGauge("BasicRenderer.CLod.Readback.Frame",
                static_cast<std::int64_t>(requestedFrame));
            publishCounter("BasicRenderer.CLod.Readback.ObjectCullInRange",
                org::clod::CLodWorkGraphCounterIndex::ObjectCullInRangeThreads);
            publishCounter("BasicRenderer.CLod.Readback.ObjectCullVisible",
                org::clod::CLodWorkGraphCounterIndex::ObjectCullVisibleThreads);
            publishCounter("BasicRenderer.CLod.Readback.TraversalLeaves",
                org::clod::CLodWorkGraphCounterIndex::TraverseNodesLeafNodeRecords);
            publishCounter("BasicRenderer.CLod.Readback.TraversalEmitted",
                org::clod::CLodWorkGraphCounterIndex::TraverseNodesTraverseRecordsEmitted);
            publishCounter("BasicRenderer.CLod.Readback.ClusterVisibleWrites",
                org::clod::CLodWorkGraphCounterIndex::ClusterCullVisibleClusterWrites);
            publishCounter("BasicRenderer.CLod.Readback.VisibleClustersWanted",
                org::clod::CLodWorkGraphCounterIndex::VisibleClustersWanted);
            publishCounter("BasicRenderer.CLod.Readback.LateClustersWanted",
                org::clod::CLodWorkGraphCounterIndex::LateClustersWanted);
            publishCounter("BasicRenderer.CLod.Readback.LateClustersDropped",
                org::clod::CLodWorkGraphCounterIndex::LateClustersDropped);
            publishCounter("BasicRenderer.CLod.Readback.BucketRecords",
                org::clod::CLodWorkGraphCounterIndex::ClusterCullBucketRecordsDispatched);
            publishCounter("BasicRenderer.CLod.Readback.HistogramInputs",
                org::clod::CLodWorkGraphCounterIndex::RasterSortHistogramInputs);
            publishCounter("BasicRenderer.CLod.Readback.CompactionInputs",
                org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionInputs);
            publishCounter("BasicRenderer.CLod.Readback.CompactionTriangles",
                org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionTriangleEmitted);
            publishCounter("BasicRenderer.CLod.Readback.RasterArgsNonZeroBuckets",
                org::clod::CLodWorkGraphCounterIndex::RasterArgsNonZeroBuckets);
            publishCounter("BasicRenderer.CLod.Readback.RasterArgsDispatchGroups",
                org::clod::CLodWorkGraphCounterIndex::RasterArgsDispatchGroups);
            publishCounter("BasicRenderer.CLod.Readback.RasterGroups",
                org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderGroups);
            publishCounter("BasicRenderer.CLod.Readback.RasterInRange",
                org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInRange);
            publishCounter("BasicRenderer.CLod.Readback.RasterInitFailures",
                org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInitFailed);
            publishCounter("BasicRenderer.CLod.Readback.RasterSourceGroupMismatches",
                org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderSourceGroupMismatch);
            publishCounter("BasicRenderer.CLod.Readback.RasterOutputTriangles",
                org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderOutputTriangles);
            publishCounter("BasicRenderer.CLod.Readback.PixelInvocations",
                org::clod::CLodWorkGraphCounterIndex::RasterPixelShaderInvocations);
            publishCounter("BasicRenderer.CLod.Readback.PixelVisibilityWrites",
                org::clod::CLodWorkGraphCounterIndex::RasterPixelVisibilityWrites);
            publishCounter("BasicRenderer.CLod.Readback.PixelScissorRejected",
                org::clod::CLodWorkGraphCounterIndex::RasterPixelScissorRejected);
            publishCounter("BasicRenderer.CLod.Readback.PixelTargetBoundsRejected",
                org::clod::CLodWorkGraphCounterIndex::RasterPixelTargetBoundsRejected);

            const auto compactedTriangles = counter(
                org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionTriangleEmitted);
            const auto argumentDispatchGroups = counter(
                org::clod::CLodWorkGraphCounterIndex::RasterArgsDispatchGroups);
            const auto rasterGroups = counter(
                org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderGroups);
            const auto outputTriangles = counter(
                org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderOutputTriangles);
            const auto pixelInvocations = counter(
                org::clod::CLodWorkGraphCounterIndex::RasterPixelShaderInvocations);
            const auto visibilityWrites = counter(
                org::clod::CLodWorkGraphCounterIndex::RasterPixelVisibilityWrites);
            const bool collapsed = org::clod::CLodRasterPipelineCollapsed(compactedTriangles,
                argumentDispatchGroups, rasterGroups, outputTriangles,
                pixelInvocations, visibilityWrites);
            basic_telemetry::SetGauge("BasicRenderer.CLod.Readback.RasterPipelineCollapsed",
                collapsed ? 1 : 0);
            if (collapsed) {
                basic_telemetry::AddCounter(
                    "BasicRenderer.CLod.Readback.RasterPipelineCollapseSamples");
            }

			spdlog::info(
				"SARP CLOD visibility telemetry: frame={} object(in_range={} visible={} total={} rejected_stale_generation={} rejected_frustum={} rejected_occlusion={} replay_rejected_occlusion={} invalid_bounds={}) traverse(internal={} leaf={} culled={} rejected_error={} active_children={} emitted={} child_frustum={} child_lod={}) stream(request_attempts={} range_rejects={} resident_hits={} request_appends={}) cluster(in_range={} visible_writes={} visible_wanted={} late_clusters_wanted={} late_clusters_dropped={} total={} rejected_frustum={} rejected_condition2={} rejected_occlusion={} rejected_out_of_range={} zero_survivor_waves={} nonresident_leaf={} emit_bucket={}) voxel_object(candidates={} frustum_reject={} visible={} traverse={} root_internal={} root_leaf={}) voxel(leaves={} rejected_error={} desc_hits={} desc_misses={} raster_work={} raster_dropped={}) voxel_raster(groups={} rigid={} skinned={} cube_candidates={} skin_bone_groups={} invalid_cluster={} desc_miss={} invalid_payload={} bad_width={} proj_reject={} scissor_reject={} depth_reject={} dda_miss={} vis_writes={} vis_wins={} vis_losses={} projected_px={} queued_px={} queue_overflow={} nonpos_depth={}) raster(groups={} in_range={} init_failed={} source_group_mismatch={} zero_tri_outputs={} out_tris={}) sort(compact_inputs={} voxel_skipped={} reyes_skipped={} compact_tris={})",
				requestedFrame,
				counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullInRangeThreads),
				counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullVisibleThreads),
				counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullThreads),
				counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullRejectedStaleGeneration),
				counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullRejectedFrustum),
				counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullRejectedOcclusion),
				counter(org::clod::CLodWorkGraphCounterIndex::ObjectReplayRejectedOcclusion),
				counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullInvalidBounds),
				counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesInternalNodeRecords),
				counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesLeafNodeRecords),
				counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesCulledNodeRecords),
				counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesRejectedByErrorRecords),
				counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesActiveChildThreads),
				counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesTraverseRecordsEmitted),
				counter(org::clod::CLodWorkGraphCounterIndex::ChildPrefilterFrustumCulled),
				counter(org::clod::CLodWorkGraphCounterIndex::ChildPrefilterLodRejected),
				counter(org::clod::CLodWorkGraphCounterIndex::StreamRequestAttempts),
				counter(org::clod::CLodWorkGraphCounterIndex::StreamRequestRangeRejects),
				counter(org::clod::CLodWorkGraphCounterIndex::StreamResidentHits),
				counter(org::clod::CLodWorkGraphCounterIndex::StreamRequestAppends),
				counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullInRangeThreads),
                counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullVisibleClusterWrites),
                counter(org::clod::CLodWorkGraphCounterIndex::VisibleClustersWanted),
                counter(org::clod::CLodWorkGraphCounterIndex::LateClustersWanted),
                counter(org::clod::CLodWorkGraphCounterIndex::LateClustersDropped),
                counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullThreads),
                counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullRejectedFrustum),
                counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullRejectedCondition2),
                counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullRejectedOcclusion),
                counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullRejectedOutOfRange),
                counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullZeroSurvivorWaves),
                counter(org::clod::CLodWorkGraphCounterIndex::SegmentEvaluateNonResidentRefinedChildThreads),
                counter(org::clod::CLodWorkGraphCounterIndex::SegmentEvaluateEmitBucketThreads),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelObjectCandidates),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelObjectFrustumRejected),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelObjectVisible),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelObjectTraverseRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRootInternalRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRootLeafRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelLeafRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelRejectedByErrorRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelSegmentPageHits),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelSegmentPageMisses),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelRasterWorkRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesVoxelRasterWorkDropped),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterWorkGroups),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterRigidWorkGroups),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterSkinnedWorkGroups),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterPreparedCubeCandidates),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterSkinBoneGroups),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterInvalidCluster),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterSegmentPageMisses),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterInvalidPackedCluster),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterInvalidVoxelWidth),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterProjectionRejected),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterScissorRejected),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterDepthRejected),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterDdaMisses),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterVisibilityWrites),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterVisibilityWins),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterVisibilityLosses),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterProjectedPixels),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterQueuedPixels),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterQueueOverflow),
                counter(org::clod::CLodWorkGraphCounterIndex::VoxelRasterNonPositiveDepth),
                counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderGroups),
                counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInRange),
                counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInitFailed),
                counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderSourceGroupMismatch),
                counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderZeroTriangleOutputs),
                counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderOutputTriangles),
                counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionInputs),
                counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionVoxelSkipped),
                counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionReyesSkipped),
                counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionTriangleEmitted));

            for (uint32_t depthBin = 0u; depthBin < 8u; ++depthBin) {
                constexpr std::array<uint32_t, 9> depthEdges = {
                    0u, 4096u, 8192u, 16384u, 32768u, 65536u, 131072u, 262144u, UINT32_MAX
                };
                spdlog::info(
                    "SARP CLOD voxel distribution: frame={} depth_bin={} depth_range=[{},{}) occupied_voxels_by_projected_px(<0.5,0.5-1,1-2,2-4,4-8,>=8)=[{},{},{},{},{},{}]",
                    requestedFrame,
                    depthBin,
                    depthEdges[depthBin],
                    depthEdges[depthBin + 1u],
                    distributionCounter(depthBin, 0u),
                    distributionCounter(depthBin, 1u),
                    distributionCounter(depthBin, 2u),
                    distributionCounter(depthBin, 3u),
                    distributionCounter(depthBin, 4u),
                    distributionCounter(depthBin, 5u));
            }
            spdlog::info(
                "SARP CLOD assembly traversal telemetry: frame={} instance_roots={} part_instance_roots={} assembly_part(traverse={} voxel_leaves={} voxel_raster={} triangle_buckets={})",
                requestedFrame,
                counter(org::clod::CLodWorkGraphCounterIndex::PortalRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::PartPortalRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::AssemblyPartTraversalRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::AssemblyPartVoxelLeafRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::AssemblyPartVoxelRasterWorkRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::AssemblyPartTriangleBucketRecords));
			spdlog::info(
				"SARP CLOD animated node bounds: frame={} explicit_evaluations={} explicit_frustum_rejections={} overflow_fallbacks={} assembly_fallbacks={} invalid_data_fallbacks={}",
				requestedFrame,
				counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsExplicitEvaluations),
				counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsExplicitFrustumRejected),
				counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsOverflowFallbacks),
				counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsAssemblyFallbacks),
				counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsInvalidFallbacks));
            spdlog::info(
                "SARP CLOD traversal divergence: frame={} waves={} active_lanes={} avg_active={:.2f} node_type_waves(internal_only={} leaf_only={} mixed={}) skinning(lanes_rigid={} lanes_skinned={} waves_rigid_only={} waves_skinned_only={} waves_mixed={}) child_loops(nodes={} slots={} emitted={} avg_slots={:.2f} survival={:.3f}) explicit_bounds(total_bones={} avg_bones={:.2f} hist_1={} hist_2={} hist_3_4={} hist_5_8={} hist_9_plus={})",
                requestedFrame,
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseWaves),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseActiveLanes),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseWaves) != 0u
                    ? static_cast<double>(counter(org::clod::CLodWorkGraphCounterIndex::TraverseActiveLanes)) /
                        static_cast<double>(counter(org::clod::CLodWorkGraphCounterIndex::TraverseWaves))
                    : 0.0,
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseInternalOnlyWaves),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseLeafOnlyWaves),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseMixedNodeTypeWaves),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseRigidLanes),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseSkinnedLanes),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseRigidOnlyWaves),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseSkinnedOnlyWaves),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseMixedSkinningWaves),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseChildLoopNodes),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseChildLoopSlots),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseChildRecordsEmitted),
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseChildLoopNodes) != 0u
                    ? static_cast<double>(counter(org::clod::CLodWorkGraphCounterIndex::TraverseChildLoopSlots)) /
                        static_cast<double>(counter(org::clod::CLodWorkGraphCounterIndex::TraverseChildLoopNodes))
                    : 0.0,
                counter(org::clod::CLodWorkGraphCounterIndex::TraverseChildLoopSlots) != 0u
                    ? static_cast<double>(counter(org::clod::CLodWorkGraphCounterIndex::TraverseChildRecordsEmitted)) /
                        static_cast<double>(counter(org::clod::CLodWorkGraphCounterIndex::TraverseChildLoopSlots))
                    : 0.0,
                counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsExplicitBoneCount),
                counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsExplicitEvaluations) != 0u
                    ? static_cast<double>(counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsExplicitBoneCount)) /
                        static_cast<double>(counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsExplicitEvaluations))
                    : 0.0,
                counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsExplicitBoneCount1),
                counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsExplicitBoneCount2),
                counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsExplicitBoneCount3To4),
                counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsExplicitBoneCount5To8),
                counter(org::clod::CLodWorkGraphCounterIndex::NodeBoundsExplicitBoneCount9Plus));
			spdlog::info(
				"SARP CLOD animated meshlet bounds: frame={} live_evaluations={} invalid_slot_fallbacks={} no_valid_bone_fallbacks={} fallback_frustum_rejections={}",
				requestedFrame,
				counter(org::clod::CLodWorkGraphCounterIndex::MeshletBoundsSkinnedLiveEvaluations),
				counter(org::clod::CLodWorkGraphCounterIndex::MeshletBoundsSkinnedInvalidSlotFallbacks),
				counter(org::clod::CLodWorkGraphCounterIndex::MeshletBoundsSkinnedNoValidBoneFallbacks),
				counter(org::clod::CLodWorkGraphCounterIndex::MeshletBoundsSkinnedFallbackFrustumRejected));
            spdlog::info(
                "SARP CLOD HW raster telemetry: frame={} out_tris={} pixel_invocations={} visibility_writes={}",
                requestedFrame,
                counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderOutputTriangles),
                counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelShaderInvocations),
                counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelVisibilityWrites));
            spdlog::info(
                "SARP CLOD SW raster telemetry: frame={} clusters={} input_tris={} backface_culled={} degenerate_or_offscreen={} "
                "no_sample_covered={} covered_px={} alpha_rejected_px={} vis_writes={}",
                requestedFrame,
                counter(org::clod::CLodWorkGraphCounterIndex::SWRasterClusters),
                counter(org::clod::CLodWorkGraphCounterIndex::SWRasterInputTriangles),
                counter(org::clod::CLodWorkGraphCounterIndex::SWRasterBackfaceCulled),
                counter(org::clod::CLodWorkGraphCounterIndex::SWRasterDegenerateOrOffscreen),
                counter(org::clod::CLodWorkGraphCounterIndex::SWRasterNoSampleCovered),
                counter(org::clod::CLodWorkGraphCounterIndex::SWRasterCoveredPixels),
                counter(org::clod::CLodWorkGraphCounterIndex::SWRasterAlphaRejectedPixels),
                counter(org::clod::CLodWorkGraphCounterIndex::SWRasterVisibilityWrites));
            spdlog::info(
                "SARP CLOD occlusion replay telemetry: frame={} node_enqueue_attempts={} cluster_enqueue_attempts={} "
                "phase2_node_launches={} phase2_node_inputs={} phase2_node_emitted={} "
                "phase2_meshlet_launches={} phase2_meshlet_inputs={} phase2_meshlet_emitted={}",
                requestedFrame,
                counter(org::clod::CLodWorkGraphCounterIndex::Phase1OcclusionNodeReplayEnqueueAttempts),
                counter(org::clod::CLodWorkGraphCounterIndex::Phase1OcclusionClusterReplayEnqueueAttempts),
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayNodeLaunches),
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayNodeInputRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayNodeRecordsEmitted),
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayMeshletLaunches),
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayMeshletInputRecords),
                counter(org::clod::CLodWorkGraphCounterIndex::Phase2ReplayMeshletBucketRecordsEmitted));
        });

    std::vector<std::uint32_t> rasterBucketFlags;
    if (m_frameInputs && m_frameInputs->Render()) {
        rasterBucketFlags = m_frameInputs->Render()->preparedRasterBucketFlags;
    }
    auto hwRasterBuckets = std::make_shared<RasterBucketAudit>();
    hwRasterBuckets->path = "hw";
    hwRasterBuckets->frame = requestedFrame;
    hwRasterBuckets->flags = rasterBucketFlags;
    if (hwHistogramResource) {
        readbackService->RequestGraphResourceCapture(
            "CLodOpaque::RasterizeClustersPass1",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::Phase1RasterHistogram),
            org::RangeSpec{},
            [hwRasterBuckets](br::ReadbackCaptureResult&& result) {
                hwRasterBuckets->SetHistogram(std::move(result.data));
            });
    }

    // The software pass exists only in compute software-raster mode. Its captures
    // stay outside the pending flags above: if the graph has no such pass they are
    // dropped without a callback, which must not stall the rest of this telemetry.
    static const auto swRasterBucketsInFlight = std::make_shared<std::atomic_bool>(false);
    if (swHistogramResource && swArgsResource &&
        org::clod::CLodSoftwareRasterUsesCompute(SettingsManager::GetInstance()
            .getSettingGetter<org::clod::CLodSoftwareRasterMode>(org::clod::CLodSoftwareRasterModeSettingName)()) &&
        !swRasterBucketsInFlight->exchange(true, std::memory_order_acq_rel)) {
        auto swRasterBuckets = std::make_shared<RasterBucketAudit>();
        swRasterBuckets->path = "sw";
        swRasterBuckets->frame = requestedFrame;
        swRasterBuckets->flags = std::move(rasterBucketFlags);
        swRasterBuckets->inFlight = std::make_shared<ReadbackInFlightRelease>(swRasterBucketsInFlight);
        readbackService->RequestGraphResourceCapture(
            "CLodOpaque::RasterBucketsCompactAndArgsPassSW1",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::Phase1SwRasterHistogram),
            org::RangeSpec{},
            [swRasterBuckets](br::ReadbackCaptureResult&& result) {
                swRasterBuckets->SetHistogram(std::move(result.data));
            });
        readbackService->RequestGraphResourceCapture(
            "CLodOpaque::RasterBucketsCompactAndArgsPassSW1",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::Phase1SwRasterIndirectArgs),
            org::RangeSpec{},
            [swRasterBuckets](br::ReadbackCaptureResult&& result) {
                swRasterBuckets->SetArgs(std::move(result.data));
            });
    }

    readbackService->RequestGraphResourceCapture(
        "CLodOpaque::RasterizeClustersPass1",
        org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::Phase1RasterIndirectArgs),
        org::RangeSpec{},
        [this, requestedFrame, hwRasterBuckets](br::ReadbackCaptureResult&& result) {
            m_clodRasterArgsReadbackPending = false;

            const size_t commandCount = result.data.size() / sizeof(org::clod::RasterizeClustersCommand);
            uint64_t dispatchGroups = 0u;
            uint32_t nonZeroCommands = 0u;
            org::clod::RasterizeClustersCommand firstNonZero{};
            bool foundFirst = false;
            for (size_t i = 0; i < commandCount; ++i) {
                org::clod::RasterizeClustersCommand command{};
                std::memcpy(&command,
                    result.data.data() + i * sizeof(org::clod::RasterizeClustersCommand),
                    sizeof(command));
                const uint64_t groups = static_cast<uint64_t>(command.dispatchX) *
                    command.dispatchY * command.dispatchZ;
                if (groups == 0u) {
                    continue;
                }
                ++nonZeroCommands;
                dispatchGroups += groups;
                if (!foundFirst) {
                    firstNonZero = command;
                    foundFirst = true;
                }
            }

            basic_telemetry::SetGauge("BasicRenderer.CLod.Readback.Phase1RasterArgsBufferBytes",
                static_cast<std::int64_t>(result.data.size()));
            basic_telemetry::SetGauge("BasicRenderer.CLod.Readback.Phase1RasterArgsBufferCommands",
                static_cast<std::int64_t>(commandCount));
            basic_telemetry::SetGauge("BasicRenderer.CLod.Readback.Phase1RasterArgsBufferNonZeroCommands",
                static_cast<std::int64_t>(nonZeroCommands));
            basic_telemetry::SetGauge("BasicRenderer.CLod.Readback.Phase1RasterArgsBufferDispatchGroups",
                static_cast<std::int64_t>(dispatchGroups));
            basic_telemetry::SetGauge("BasicRenderer.CLod.Readback.Phase1RasterArgsBufferFirstBase",
                static_cast<std::int64_t>(firstNonZero.baseClusterOffset));
            basic_telemetry::SetGauge("BasicRenderer.CLod.Readback.Phase1RasterArgsBufferFirstXDim",
                static_cast<std::int64_t>(firstNonZero.xDim));
            basic_telemetry::SetGauge("BasicRenderer.CLod.Readback.Phase1RasterArgsBufferFirstBucket",
                static_cast<std::int64_t>(firstNonZero.rasterBucketID));

            spdlog::info(
                "SARP CLOD phase-1 raster-args readback: frame={} bytes={} commands={} nonzero={} groups={} "
                "first(base={} xdim={} bucket={} dispatch={},{},{})",
                requestedFrame,
                result.data.size(),
                commandCount,
                nonZeroCommands,
                dispatchGroups,
                firstNonZero.baseClusterOffset,
                firstNonZero.xDim,
                firstNonZero.rasterBucketID,
                firstNonZero.dispatchX,
                firstNonZero.dispatchY,
                firstNonZero.dispatchZ);
            hwRasterBuckets->SetArgs(std::move(result.data));
        });

    if (swVisibleCounterResource) {
        readbackService->RequestGraphResourceCapture(
            "CLodOpaque::HierarchicalCullingPass2",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::Phase1SwVisibleClustersCounter),
            org::RangeSpec{},
            [requestedFrame, visibleTransformAudit](br::ReadbackCaptureResult&& result) {
                std::uint32_t swVisibleClusters = 0;
                if (result.data.size() >= sizeof(swVisibleClusters)) {
                    std::memcpy(&swVisibleClusters, result.data.data(), sizeof(swVisibleClusters));
                }
                {
                    std::lock_guard lock(visibleTransformAudit->mutex);
                    visibleTransformAudit->swCount = swVisibleClusters;
                }
                visibleTransformAudit->TryReport(requestedFrame);
            });
    } else {
        visibleTransformAudit->swCount = 0u;
    }

    readbackService->RequestGraphResourceCapture(
        "CLodOpaque::HierarchicalCullingPass2",
        org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::VisibleClustersCounter),
        org::RangeSpec{},
        [this, requestedFrame, visibleTransformAudit](br::ReadbackCaptureResult&& result) {
            m_clodVisibleCounterReadbackPending = false;

            if (result.data.size() < sizeof(uint32_t)) {
                spdlog::warn(
                    "SARP CLOD visibility telemetry: frame={} visible-counter payload too small ({} bytes).",
                    requestedFrame,
                    result.data.size());
                return;
            }

            uint32_t visibleClusters = 0;
            std::memcpy(&visibleClusters, result.data.data(), sizeof(uint32_t));
            {
                std::lock_guard lock(visibleTransformAudit->mutex);
                visibleTransformAudit->count = visibleClusters;
            }
            visibleTransformAudit->TryReport(requestedFrame);
            spdlog::info(
                "SARP CLOD visibility counter: frame={} visible_clusters={}",
                requestedFrame,
                visibleClusters);
        });

    readbackService->RequestGraphResourceCapture(
        "CLodOpaque::HierarchicalCullingPass2",
        org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::VisibleClusters),
        org::RangeSpec{},
        [this, requestedFrame, visibleTransformAudit](br::ReadbackCaptureResult&& result) {
            m_clodVisibleRecordsReadbackPending = false;
            {
                std::lock_guard lock(visibleTransformAudit->mutex);
                visibleTransformAudit->indices = std::move(result.data);
            }
            visibleTransformAudit->TryReport(requestedFrame);
        });

    readbackService->RequestGraphResourceCapture(
        "CLodOpaque::HierarchicalCullingPass2",
        org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::VisibilityBuffer, org::clod::CLodDiagnosticBuffer::OcclusionReplayState),
        org::RangeSpec{},
        [this, requestedFrame](br::ReadbackCaptureResult&& result) {
            m_clodReplayStateReadbackPending = false;

            if (result.data.size() < sizeof(org::clod::CLodReplayBufferState)) {
                spdlog::warn(
                    "SARP CLOD replay-state telemetry: frame={} payload too small ({} bytes).",
                    requestedFrame,
                    result.data.size());
                return;
            }

            org::clod::CLodReplayBufferState state{};
            std::memcpy(&state, result.data.data(), sizeof(state));
            spdlog::info(
                "SARP CLOD replay-state telemetry: frame={} node_writes={} node_dropped={} "
                "meshlet_writes={} meshlet_dropped={} reyes_split_writes={} reyes_split_dropped={} "
                "reyes_dice_writes={} reyes_dice_dropped={} shadow_work_dropped={}",
                requestedFrame,
                state.nodeWriteCount,
                state.nodeDropped,
                state.meshletWriteCount,
                state.meshletDropped,
                state.reyesSplitWriteCount,
                state.reyesSplitDropped,
                state.reyesDiceWriteCount,
                state.reyesDiceDropped,
                state.shadowWorkDropped);
        });

}

void Renderer::MaybeRequestCLodVirtualShadowTelemetry()
{
    if (!currentRenderGraph || !IsCLodVirtualShadowTelemetryDebugEnabled()) {
        org::clod::SetCLodTelemetryRequested(org::clod::CLodTelemetryRequester::VirtualShadowDebug, false);
        m_loggedCLodVirtualShadowTelemetryEnabled = false;
        return;
    }

    if (!m_loggedCLodVirtualShadowTelemetryEnabled) {
        spdlog::info(
            "CLOD VSM telemetry enabled (setting '{}' or SARP_CLOD_VSM_TELEMETRY).",
            CLodVirtualShadowTelemetryDebugSettingName);
        m_loggedCLodVirtualShadowTelemetryEnabled = true;
    }
    org::clod::SetCLodTelemetryRequested(org::clod::CLodTelemetryRequester::VirtualShadowDebug, true);

    constexpr uint64_t kCaptureIntervalFrames = 30u;
    // Startup and resize can replace the aliased shadow resources after the
    // ECS query has found them but before the readback pass is compiled.
    // Wait for one full capture interval so the graph/resource generation is
    // stable before arming the first capture.
    if (m_totalFramesRendered < kCaptureIntervalFrames) {
        return;
    }
    if (m_lastCLodVirtualShadowTelemetryRequestFrame != UINT64_MAX &&
        m_totalFramesRendered - m_lastCLodVirtualShadowTelemetryRequestFrame < kCaptureIntervalFrames) {
        return;
    }
    if (m_clodVirtualShadowTelemetryReadbackPending ||
        m_clodVirtualShadowWorkTelemetryReadbackPending ||
        m_virtualShadowCasterTelemetryReadbacksPending != 0u) {
        return;
    }

    auto* readbackService = m_readbackCaptures.get();
    if (!readbackService) {
        return;
    }
    auto& world = RendererECSManager::GetInstance().GetWorld();
    const std::shared_ptr<org::Resource> statsResource =
        org::clod::FindCLodDiagnosticBuffer(org::clod::CLodDiagnosticVariant::Shadow, org::clod::CLodDiagnosticBuffer::VirtualShadowStats);
    if (!statsResource) {
        return;
    }
    const std::shared_ptr<org::Resource> workTelemetryResource =
        org::clod::FindCLodDiagnosticBuffer(org::clod::CLodDiagnosticVariant::Shadow, org::clod::CLodDiagnosticBuffer::WorkGraphTelemetry);

    const uint64_t requestedFrame = m_totalFramesRendered;
    m_lastCLodVirtualShadowTelemetryRequestFrame = requestedFrame;
    m_clodVirtualShadowTelemetryReadbackPending = true;
    readbackService->RequestGraphResourceCapture(
        "DeferredShadingPass",
        org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::Shadow, org::clod::CLodDiagnosticBuffer::VirtualShadowStats),
        org::RangeSpec{},
        [this, requestedFrame](br::ReadbackCaptureResult&& result) {
            m_clodVirtualShadowTelemetryReadbackPending = false;
            if (result.data.size() < sizeof(org::vsm::VsmStats)) {
                spdlog::error(
                    "CLOD VSM telemetry frame={}: payload too small ({} < {}).",
                    requestedFrame,
                    result.data.size(),
                    sizeof(org::vsm::VsmStats));
                return;
            }

            org::vsm::VsmStats stats{};
            std::memcpy(&stats, result.data.data(), sizeof(stats));
            const bool normalBudgetValid =
                stats.configuredPageRenderBudget == 0u ||
                stats.normalAdmittedPageCount <= stats.configuredPageRenderBudget;
            const bool upgradeBudgetValid =
                stats.configuredUpgradePageRenderBudget == 0u ||
                stats.upgradeAdmittedPageCount <= stats.configuredUpgradePageRenderBudget;
            const bool renderedWithinAdmission =
                stats.normalRenderedPageCount + stats.upgradeRenderedPageCount <= stats.admittedPageCount;
            const uint32_t admittedNotRendered =
                stats.admittedPageCount > stats.normalRenderedPageCount + stats.upgradeRenderedPageCount
                ? stats.admittedPageCount - stats.normalRenderedPageCount - stats.upgradeRenderedPageCount
                : 0u;
            const bool admittedPagesCleared =
                stats.physicalPageClearCount == stats.admittedPageCount;
            const auto sumClipmapCounters = [](const auto& counters) {
                uint32_t total = 0u;
                for (uint32_t value : counters) {
                    total += value;
                }
                return total;
            };

            spdlog::info(
                "CLOD VSM budget frame={}: totalBudget={} upgradeBudget={} eligible(normal={},upgrade={}) admitted(total={},normal={},upgrade={}) deferred(normal={},upgrade={},upgradeCooldown={}) rendered(normal={},upgrade={}) admittedNotRendered={} valid(total={},upgrade={},rendered={})",
                requestedFrame,
                stats.configuredPageRenderBudget,
                stats.configuredUpgradePageRenderBudget,
                stats.normalEligiblePageCount,
                stats.upgradeEligiblePageCount,
                stats.admittedPageCount,
                stats.normalAdmittedPageCount,
                stats.upgradeAdmittedPageCount,
                stats.normalDeferredPageCount,
                stats.upgradeDeferredPageCount,
                stats.upgradeCooldownDeferredPageCount,
                stats.normalRenderedPageCount,
                stats.upgradeRenderedPageCount,
                admittedNotRendered,
                normalBudgetValid,
                upgradeBudgetValid,
                renderedWithinAdmission);
            spdlog::info(
                "CLOD VSM exact recovery frame={}: fallbackCandidates={} candidateOverflow={} finalizedRaw={} rawOverflow={} finalizedDependencies={} dedupOverflow={} captureRetries={} upgradeInputs(accepted={},rejected={},pageTouches={}) upgradePages(eligible={},admitted={},deferred={},rendered={}) cumulative(inputs={},touches={},admitted={},rendered={})",
                requestedFrame,
                stats.upgradeCandidateInputCount,
                stats.upgradeCandidateAppendOverflowCount,
                stats.upgradeRawPageCount,
                stats.upgradeRawPageOverflowCount,
                stats.readyUpgradePageCount,
                stats.readyUpgradePageOverflowCount,
                stats.invalidUpgradeDependencyCount,
                stats.upgradeInvalidationInputCount,
                stats.upgradeInvalidationRejectedInputCount,
                stats.upgradeInvalidationAllocatedPageTouchCount,
                stats.upgradeEligiblePageCount,
                stats.upgradeAdmittedPageCount,
                stats.upgradeDeferredPageCount,
                stats.upgradeRenderedPageCount,
                stats.cumulativeUpgradeInvalidationInputCount,
                stats.cumulativeUpgradeInvalidationAllocatedPageTouchCount,
                stats.cumulativeUpgradePageAdmittedCount,
                stats.cumulativeUpgradePageRenderedCount);
            spdlog::info(
                "CLOD VSM ownership frame={}: pool(free={},reusable={},allocationRequests={}) pageTableMismatches={} contentValidMismatches={} residentTagMismatches={} renderedWithoutMatchingClear={} syntheticEmptyValid={} emptyAdmittedCompleted={} rasterWorkDropped={} newlyAllocated={} staticClears={} dynamicClears={} composed={} admitted={} clearAdmissionInvariant={}",
                requestedFrame,
                stats.freePhysicalPageCount,
                stats.reusablePhysicalPageCount,
                stats.allocationRequestCount,
                stats.pageTableOwnerMismatchCount,
                stats.contentValidOwnerMismatchCount,
                stats.markResidentTagMismatchCount,
                stats.renderedWithoutMatchingClearCount,
                stats.syntheticEmptyValidPageCount,
                stats.emptyAdmittedCompletedCount,
                stats.rasterWorkDroppedCount,
                stats.newlyAllocatedPageCount,
                stats.physicalPageClearCount,
                stats.dynamicPageClearCount,
                stats.composedPageCount,
                stats.admittedPageCount,
                admittedPagesCleared);
            constexpr uint64_t physicalPageTexelCount =
                static_cast<uint64_t>(org::vsm::VsmPhysicalPageSize) *
                static_cast<uint64_t>(org::vsm::VsmPhysicalPageSize);
            const uint64_t staticQueuedTexels =
                static_cast<uint64_t>(stats.physicalPageClearCount) * physicalPageTexelCount;
            const uint64_t dynamicQueuedTexels =
                static_cast<uint64_t>(stats.dynamicPageClearCount) * physicalPageTexelCount;
            org::clod::CLodVirtualShadowPageAttributionSnapshot pageAttribution{
                .frame = requestedFrame,
                .pageSize = org::vsm::VsmPhysicalPageSize,
                .staticQueuedPages = stats.physicalPageClearCount,
                .dynamicQueuedPages = stats.dynamicPageClearCount,
                .composedPages = stats.composedPageCount,
                .admittedPages = stats.admittedPageCount,
            };
            std::copy_n(stats.selectedPixels, pageAttribution.selectedPixels.size(), pageAttribution.selectedPixels.begin());
            std::copy_n(stats.requestedPages, pageAttribution.requestedPages.size(), pageAttribution.requestedPages.begin());
            std::copy_n(stats.allocatedPageTableEntries, pageAttribution.allocatedPages.size(), pageAttribution.allocatedPages.begin());
            std::copy_n(stats.visitedPageTableEntries, pageAttribution.visitedPages.size(), pageAttribution.visitedPages.begin());
            org::clod::PublishCLodTelemetrySnapshot(org::clod::g_clodVsmPageAttribution, pageAttribution);
            spdlog::info(
                "CLOD VSM page area frame={}: pageSize={} staticQueued(pages={},texels={}) dynamicQueued(pages={},texels={}) totalQueued(pages={},texels={}) composed(pages={},texels={})",
                requestedFrame,
                org::vsm::VsmPhysicalPageSize,
                stats.physicalPageClearCount,
                staticQueuedTexels,
                stats.dynamicPageClearCount,
                dynamicQueuedTexels,
                stats.physicalPageClearCount + stats.dynamicPageClearCount,
                staticQueuedTexels + dynamicQueuedTexels,
                stats.composedPageCount,
                static_cast<uint64_t>(stats.composedPageCount) * physicalPageTexelCount);
            spdlog::info(
                "CLOD VSM raster expansion frame={}: swBlocks(requested={},committed={},dropped={})",
                requestedFrame,
                stats.blockExpandedRequestedRecordCount,
                stats.blockExpandedCommittedRecordCount,
                stats.blockExpandedDroppedRecordCount);
            spdlog::info(
                "CLOD VSM dirty sources frame={}: residentDirtyHits={} dirtyPages={} visitedDirty={} predictiveInvalidated={} currentBoundsInvalidated={} previousBoundsInvalidated={}",
                requestedFrame,
                sumClipmapCounters(stats.markResidentDirtyHits),
                sumClipmapCounters(stats.dirtyPageTableEntries),
                sumClipmapCounters(stats.visitedDirtyPageTableEntries),
                sumClipmapCounters(stats.predictiveInvalidatedPageTableEntries),
                sumClipmapCounters(stats.invalidatedCurrentBoundsPageTableEntries),
                sumClipmapCounters(stats.invalidatedPreviousBoundsPageTableEntries));
            if (!normalBudgetValid || !upgradeBudgetValid || !renderedWithinAdmission ||
                !admittedPagesCleared) {
                spdlog::error(
                    "CLOD VSM budget invariant violation frame={}: totalValid={} upgradeValid={} renderedWithinAdmission={} admittedPagesCleared={}.",
                    requestedFrame,
                    normalBudgetValid,
                    upgradeBudgetValid,
                    renderedWithinAdmission,
                    admittedPagesCleared);
            }
        });

    if (workTelemetryResource) {
        m_clodVirtualShadowWorkTelemetryReadbackPending = true;
        readbackService->RequestGraphResourceCapture(
            "CLodShadow::RasterizeClustersPass1",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::Shadow, org::clod::CLodDiagnosticBuffer::WorkGraphTelemetry),
            org::RangeSpec{},
            [requestedFrame](br::ReadbackCaptureResult&& result) {
                constexpr size_t telemetryBytes =
                    sizeof(uint32_t) * static_cast<size_t>(org::clod::CLodWorkGraphCounterCount);
                if (result.data.size() < telemetryBytes) {
                    return;
                }
                org::clod::CLodWorkGraphTelemetryCounters decoded{};
                std::memcpy(decoded.counters.data(), result.data.data(), telemetryBytes);
                const auto counter = [&](org::clod::CLodWorkGraphCounterIndex index) {
                    return decoded.counters[static_cast<size_t>(index)];
                };
                org::clod::PublishCLodTelemetrySnapshot(org::clod::g_clodVsmHardwareAttribution, org::clod::CLodVirtualShadowHardwareAttributionSnapshot{
                    .frame = requestedFrame,
                    .invocations = counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelShaderInvocations),
                    .pageRejected = counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelVirtualShadowPageRejected),
                    .writes = counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelVirtualShadowWrites),
                });
            });
        readbackService->RequestGraphResourceCapture(
            // Compose consumes the completed static and dynamic shadow layers,
            // so it is the first stable cross-queue attribution point. Reading
            // at either raster pass can observe only graphics or only compute.
            "Vsm::ComposePagesPass",
            org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::Shadow, org::clod::CLodDiagnosticBuffer::WorkGraphTelemetry),
            org::RangeSpec{},
            [this, requestedFrame](br::ReadbackCaptureResult&& result) {
                m_clodVirtualShadowWorkTelemetryReadbackPending = false;
                constexpr size_t telemetryBytes =
                    sizeof(uint32_t) *
                    static_cast<size_t>(org::clod::CLodWorkGraphCounterCount);
                if (result.data.size() < telemetryBytes) {
                    spdlog::warn(
                        "CLOD VSM work telemetry frame={}: payload too small.",
                        requestedFrame);
                    return;
                }
                org::clod::CLodWorkGraphTelemetryCounters decoded{};
                std::memcpy(
                    decoded.counters.data(),
                    result.data.data(),
                    telemetryBytes);
                org::clod::PublishCLodTelemetrySnapshot(org::clod::g_clodVsmWorkAttribution, org::clod::CLodVirtualShadowWorkAttributionSnapshot{
                    .frame = requestedFrame,
                    .counters = decoded,
                });
                const auto counter = [&](org::clod::CLodWorkGraphCounterIndex index) {
                    return decoded.counters[static_cast<size_t>(index)];
                };
                spdlog::info(
                "CLOD VSM work frame={}: object(total={},inRange={},visible={},staleRejected={},frustumRejected={},occlusionRejected={},emitted={}) traverse(internal={},leaf={},culled={},emitted={}) cluster(visibleWrites={},skinnedBounds={},dirtyQueries={},dirtyHits={},cleanRejected={}) sort(inputs={},emitted={}) raster(groups={},inRange={},zeroTriangleGroups={},triangles={},pixels={},pageRejected={},writes={})",
                    requestedFrame,
                    counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullThreads),
                    counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullInRangeThreads),
                    counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullVisibleThreads),
                    counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullRejectedStaleGeneration),
                    counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullRejectedFrustum),
                    counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullRejectedOcclusion),
                    counter(org::clod::CLodWorkGraphCounterIndex::ObjectCullTraverseRecordsEmitted),
                    counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesInternalNodeRecords),
                    counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesLeafNodeRecords),
                    counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesCulledNodeRecords),
                    counter(org::clod::CLodWorkGraphCounterIndex::TraverseNodesTraverseRecordsEmitted),
                    counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullVisibleClusterWrites),
                    counter(org::clod::CLodWorkGraphCounterIndex::MeshletBoundsSkinnedLiveEvaluations),
                    counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullShadowDirtyQueries),
                    counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullShadowDirtyRegionHits),
                    counter(org::clod::CLodWorkGraphCounterIndex::ClusterCullRejectedCleanPages),
                    counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionInputs),
                    counter(org::clod::CLodWorkGraphCounterIndex::RasterSortCompactionTriangleEmitted),
                    counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderGroups),
                    counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderInRange),
                    counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderZeroTriangleOutputs),
                    counter(org::clod::CLodWorkGraphCounterIndex::RasterMeshShaderOutputTriangles),
                    counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelShaderInvocations),
                    counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelVirtualShadowPageRejected),
                    counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelVirtualShadowWrites));
                spdlog::info(
                    "CLOD VSM routing frame={}: contributing={} hardware={} software={}",
                    requestedFrame,
                    counter(org::clod::CLodWorkGraphCounterIndex::ClassifyContributing),
                    counter(org::clod::CLodWorkGraphCounterIndex::ClassifyRoutedHW),
                    counter(org::clod::CLodWorkGraphCounterIndex::ClassifyRoutedSW));
                // The sw counters are zero unless the software raster PSOs are compiled with
                // CLOD_SW_RASTER_TELEMETRY=1 (a pso.recompile define override): they cost atomics per pixel.
                spdlog::info(
                    "CLOD VSM pixel attribution frame={}: hw(invocations={},pageRejected={},writes={}) "
                    "sw(clusters={},tris={},backface={},offscreen={},noSample={},coveredPx={},alphaRejectedPx={},writes={})",
                    requestedFrame,
                    counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelShaderInvocations),
                    counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelVirtualShadowPageRejected),
                    counter(org::clod::CLodWorkGraphCounterIndex::RasterPixelVirtualShadowWrites),
                    counter(org::clod::CLodWorkGraphCounterIndex::SWRasterClusters),
                    counter(org::clod::CLodWorkGraphCounterIndex::SWRasterInputTriangles),
                    counter(org::clod::CLodWorkGraphCounterIndex::SWRasterBackfaceCulled),
                    counter(org::clod::CLodWorkGraphCounterIndex::SWRasterDegenerateOrOffscreen),
                    counter(org::clod::CLodWorkGraphCounterIndex::SWRasterNoSampleCovered),
                    counter(org::clod::CLodWorkGraphCounterIndex::SWRasterCoveredPixels),
                    counter(org::clod::CLodWorkGraphCounterIndex::SWRasterAlphaRejectedPixels),
                    counter(org::clod::CLodWorkGraphCounterIndex::SWRasterVisibilityWrites));
				spdlog::info(
					"CLOD VSM DynamicWind cache frame={}: bounds(hit={},miss={},insert={},race={},probeFail={},ineligible={}) clusters(eligible={},unique={},duplicate={}) vertices(requested={},skinned={},fallback={},cachedRaster={},inlineRaster={})",
					requestedFrame,
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindBoundsCacheHits),
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindBoundsCacheMisses),
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindBoundsCacheInsertions),
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindBoundsCacheRaces),
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindBoundsCacheProbeFailures),
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindBoundsCacheIneligible),
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindSkinCacheEligibleClusters),
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindSkinCacheUniqueClusters),
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindSkinCacheDuplicateClusters),
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindSkinCacheRequestedVertices),
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindSkinCacheSkinnedVertices),
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindSkinCacheFallbackVertices),
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindSkinCacheCachedRasterVertices),
					counter(org::clod::CLodWorkGraphCounterIndex::DynamicWindSkinCacheInlineRasterVertices));
            });
    }

    struct CasterTelemetryResource {
        std::shared_ptr<org::Resource> resource;
        std::string providerId;
        std::string completionPassName;
    };
    std::vector<CasterTelemetryResource> casterTelemetryResources;
    world.query_builder<const Components::Resource, const VirtualShadowCasterTelemetryTag>()
        .build()
        .each([&](const Components::Resource& component, const VirtualShadowCasterTelemetryTag& tag) {
            if (auto resource = component.resource.lock()) {
                casterTelemetryResources.push_back({
                    std::move(resource), tag.providerId, tag.completionPassName });
            }
        });
    m_virtualShadowCasterTelemetryReadbacksPending =
        static_cast<uint32_t>(casterTelemetryResources.size());
    for (auto& telemetry : casterTelemetryResources) {
        readbackService->RequestReadbackCapture(
            telemetry.completionPassName,
            telemetry.resource.get(),
            org::RangeSpec{},
            [this, requestedFrame, providerId = telemetry.providerId](br::ReadbackCaptureResult&& result) {
                if (m_virtualShadowCasterTelemetryReadbacksPending != 0u) {
                    --m_virtualShadowCasterTelemetryReadbacksPending;
                }
                constexpr size_t counterCount = 8u;
                if (result.data.size() < sizeof(uint32_t) * counterCount) {
                    spdlog::warn(
                        "VSM caster telemetry provider={} frame={}: payload too small ({} bytes).",
                        providerId, requestedFrame, result.data.size());
                    return;
                }
                std::array<uint32_t, counterCount> counters{};
                std::memcpy(counters.data(), result.data.data(), sizeof(counters));
                spdlog::info(
                    "VSM caster telemetry provider={} frame={}: records={} candidates={} activeBlockOverlaps={} staticRecords={} dynamicRecords={} depthWrites={} capacityOverflows={}",
                    providerId, requestedFrame, counters[0], counters[1], counters[2],
                    counters[3], counters[4], counters[5], counters[6]);
            });
    }
}

// SARP_CLOD_VSM_FRAME_TELEMETRY=<csv>: every frame's VSM page counters and the
// primary deferred pass's receiver lookup outcomes, one row per frame. Flicker is
// a frame-to-frame effect, so this samples every frame; the capture rides the
// deferred pass's own command list (it binds CLodStats), adding no graph pass.
class CLodVirtualShadowFrameTelemetryState {
public:
    std::mutex mutex;
    std::ofstream output;
    std::weak_ptr<org::Resource> statsResource;
    std::atomic<uint32_t> inFlight{0u};
};

void Renderer::MaybeRequestCLodVirtualShadowFrameTelemetry()
{
    const std::string& path = br::runtime::renderer_settings::CLodVirtualShadowFrameTelemetryPath();
    if (path.empty() || !currentRenderGraph || !m_orgRuntime) {
        return;
    }
    auto* readbackService = m_readbackCaptures.get();
    if (!readbackService) {
        return;
    }
    if (!m_clodVirtualShadowFrameTelemetry) {
        auto state = std::make_shared<CLodVirtualShadowFrameTelemetryState>();
        std::error_code error;
        const std::filesystem::path outputPath(path);
        if (outputPath.has_parent_path()) {
            std::filesystem::create_directories(outputPath.parent_path(), error);
        }
        state->output.open(outputPath, std::ios::out | std::ios::trunc);
        if (!state->output) {
            spdlog::error("CLOD VSM frame telemetry: cannot open '{}'.", path);
            return;
        }
        state->output <<
            "frame,cam_x,cam_y,cam_z,"
            "reset,reset_forced,reset_no_previous,reset_structure,reset_light_direction,"
            "allocation_requests,free_pages,reusable_pages,newly_allocated,mark_overflow,"
            "allocation_pct,pressure_bias,"
            "normal_eligible,normal_admitted,normal_deferred,upgrade_eligible,upgrade_admitted,upgrade_deferred,"
            "requested_pages,visited_pages,dirty_pages,stale_dirty_cleared,wrapped_cleared,"
            "recv_lookup,recv_preferred,recv_fallback1,recv_fallback2,recv_none,"
            "recv_pref_unallocated,recv_pref_not_visited,recv_pref_no_content,recv_pref_tag_mismatch,"
            "recv_pref_depth_missing,recv_texel_cleared,recv_shadowed,"
            "hist_valid,flip,hard_flip,flip_clip_changed,flip_same_page,flip_page_changed,hard_flip_same_page,soft_only_flip,flip_to_lit,"
            "probe_packed,probe_page,probe_prev_packed,probe_prev_page,flip_page_changed_by_clip\n";
        m_clodVirtualShadowFrameTelemetry = std::move(state);
        spdlog::info("CLOD VSM frame telemetry writing '{}'.", path);
    }
    auto state = m_clodVirtualShadowFrameTelemetry;
    // Startup and resize replace the aliased shadow resources before the
    // readback pass exists; wait for the graph to settle as the 30-frame log does.
    if (m_totalFramesRendered < 30u) {
        return;
    }
    // Readbacks complete a few frames late; bound the backlog if the GPU stalls.
    if (state->inFlight.load(std::memory_order_acquire) >= 16u) {
        return;
    }
    auto statsResource = state->statsResource.lock();
    if (!statsResource) {
        statsResource = org::clod::FindCLodDiagnosticBuffer(org::clod::CLodDiagnosticVariant::Shadow, org::clod::CLodDiagnosticBuffer::VirtualShadowStats);
        if (!statsResource) {
            return;
        }
        state->statsResource = statsResource;
    }

    DirectX::XMFLOAT4 camera{};
    if (m_frameInputs) {
        for (const auto& view : m_frameInputs->Update()->Views()) {
            if (view.primary) {
                camera = view.cameraInfo.positionWorldSpace;
                break;
            }
        }
    }
    // The graph frame number, which the setup log and the deferred pass's
    // history ping-pong also use.
    const uint64_t requestedFrame = m_frameInputs ? m_frameInputs->FrameNumber() : m_totalFramesRendered;
    state->inFlight.fetch_add(1u, std::memory_order_acq_rel);
    // A dropped capture never calls back; the guard returns its in-flight slot.
    auto release = std::shared_ptr<void>(nullptr, [state](void*) {
        state->inFlight.fetch_sub(1u, std::memory_order_acq_rel);
    });
    readbackService->RequestGraphResourceCapture(
        "DeferredShadingPass",
        org::clod::CLodDiagnosticBufferIdentifier(org::clod::CLodDiagnosticVariant::Shadow, org::clod::CLodDiagnosticBuffer::VirtualShadowStats),
        org::RangeSpec{},
        [state, release, requestedFrame, camera](br::ReadbackCaptureResult&& result) {
            if (result.data.size() < sizeof(org::vsm::VsmStats)) {
                return;
            }
            org::vsm::VsmStats stats{};
            std::memcpy(&stats, result.data.data(), sizeof(stats));
            const auto sum = [](const auto& counters) {
                uint64_t total = 0u;
                for (uint32_t value : counters) {
                    total += value;
                }
                return total;
            };
            std::scoped_lock lock(state->mutex);
            auto& o = state->output;
            o << requestedFrame << ',' << camera.x << ',' << camera.y << ',' << camera.z << ','
              << stats.setupResetApplied << ',' << stats.setupResetForced << ','
              << stats.setupResetNoPreviousState << ',' << stats.setupResetStructureMismatch << ','
              << stats.setupResetLightDirectionChanged << ','
              << stats.allocationRequestCount << ',' << stats.freePhysicalPageCount << ','
              << stats.reusablePhysicalPageCount << ',' << stats.newlyAllocatedPageCount << ','
              << stats.markRequestOverflowCount << ','
              << stats.currentAllocationPercentage << ',' << stats.smoothedPressureLodBias << ','
              << stats.normalEligiblePageCount << ',' << stats.normalAdmittedPageCount << ','
              << stats.normalDeferredPageCount << ',' << stats.upgradeEligiblePageCount << ','
              << stats.upgradeAdmittedPageCount << ',' << stats.upgradeDeferredPageCount << ','
              << sum(stats.requestedPages) << ',' << sum(stats.visitedPageTableEntries) << ','
              << sum(stats.dirtyPageTableEntries) << ',' << sum(stats.setupStaleDirtyClearedPageTableEntries) << ','
              << sum(stats.setupWrappedClearedPageTableEntries) << ','
              << stats.receiverLookupPixels << ',' << stats.receiverPreferredSampledPixels << ','
              << stats.receiverFallbackOnePixels << ',' << stats.receiverFallbackTwoPixels << ','
              << stats.receiverNoSamplePixels << ',' << stats.receiverPreferredUnallocatedPixels << ','
              << stats.receiverPreferredNotVisitedPixels << ',' << stats.receiverPreferredNoContentPixels << ','
              << stats.receiverPreferredTagMismatchPixels << ',' << stats.receiverPreferredDepthMissingPixels << ','
              << stats.receiverTexelClearedPixels << ',' << stats.receiverShadowedPixels << ','
              << stats.receiverHistoryValidPixels << ',' << stats.receiverFlipPixels << ',' << stats.receiverHardFlipPixels << ','
              << stats.receiverFlipClipChangedPixels << ',' << stats.receiverFlipSamePagePixels << ','
              << stats.receiverFlipPageChangedPixels << ',' << stats.receiverHardFlipSamePagePixels << ','
              << stats.receiverSoftOnlyFlipPixels << ',' << stats.receiverFlipToLitPixels << ','
              << stats.receiverProbe[0] << ',' << stats.receiverProbe[1] << ','
              << stats.receiverProbe[2] << ',' << stats.receiverProbe[3] << ',';
            for (uint32_t clip = 0u; clip < org::vsm::VsmMaxSupportedClipmapCount; ++clip) {
                o << (clip ? ";" : "") << stats.receiverFlipPageChangedByClip[clip];
            }
            o << '\n';
            o.flush();
        });
}
