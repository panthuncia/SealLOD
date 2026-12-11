#include <BasicRenderer/Renderer.h>
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include "Runtime/Publication/PersistentRendererPublication.h"
#include "Integrations/Materials/Store/MaterialManager.h"
#include "Runtime/Resources/ResourceManager.h"
#include "Integrations/CLod/MeshManager.h"
#include "Scene/Objects/ObjectManager.h"
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include "Runtime/Device/DeletionManager.h"
#include "Runtime/Device/DescriptorHeapManager.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "OpenRenderGraph/Runtime.h"
#include "Pipeline/PipelineState/PipelineLibrary.h"

#include <BasicTelemetry/Tracy.h>
#include <d3d12.h>
#include <spdlog/spdlog.h>
#include "Diagnostics/Telemetry/FrameTaskGraphTelemetry.h"
#include <sstream>
#include <utility>
#include <fstream>
#include <map>
#include <set>
#include <tuple>
#include <thread>

#include "Integrations/Materials/MaterialDescriptionLowering.h"
#include "SlabCore/SlabCompiler.h"

void Renderer::BindMaterialProgram(br::render::MaterialProgramBinding binding, std::function<void(std::string)> done) {
    if (!m_pMaterialManager) throw std::runtime_error("material manager unavailable");
    m_pMaterialManager->BindMaterialProgram(std::move(binding), std::move(done));
}

void Renderer::UnbindMaterialPrograms(std::string name, std::function<void(std::size_t)> done) {
    if (!m_pMaterialManager) throw std::runtime_error("material manager unavailable");
    m_pMaterialManager->UnbindContentPrograms(std::move(name), std::move(done));
}

void Renderer::HoldMaterialTime(std::optional<double> seconds) {
    ResourceManager::GetInstance().HoldMaterialTime(seconds);
}

void Renderer::SetDynamicMaterialValue(std::string name, std::string slot, std::optional<std::array<float, 4>> value, std::function<void(std::size_t)> done) {
    if (!m_pMaterialManager) throw std::runtime_error("material manager unavailable");
    m_pMaterialManager->SetDynamicMaterialValue(std::move(name), std::move(slot), value, std::move(done));
}

void Renderer::SetInstanceMaterialValue(std::vector<uint64_t> objectIds, std::string slot, std::optional<std::array<float, 4>> value,
    std::function<void(std::size_t)> done) {
    if (!m_pMaterialManager) throw std::runtime_error("material manager unavailable");
    m_pMaterialManager->SetInstanceMaterialValue(std::move(objectIds), std::move(slot), value, std::move(done));
}

void Renderer::EditMaterialBaseColor(std::string name, DirectX::XMFLOAT3 color, std::function<void(std::size_t)> done) {
    if (!m_pMaterialManager) throw std::runtime_error("material manager unavailable");
    m_pMaterialManager->EditMaterialBaseColor(std::move(name), color, std::move(done));
}

void Renderer::WriteSlabReport(std::string path, uint32_t maxClosures, std::function<void(std::string summary)> done) {
    if (!m_pMaterialManager) throw std::runtime_error("material manager unavailable");
    // The shared slab programs material slots name (plan P3.2), as of the request.
    const ::materials::SlabProgramRegistryStats programs = m_pMaterialManager->SlabPrograms().Stats();
    const ::materials::MaterialBindingSpanAllocatorStats spans = m_pMaterialManager->BindingSpanStats();
    m_pMaterialManager->CollectActiveMaterialDescriptions(
        [path = std::move(path), maxClosures, programs, spans, done = std::move(done)](std::vector<MaterialDescription> descriptions) mutable {
            // Off the acceptance domain: compiling measures every tier against the f64 reference.
            std::thread([path = std::move(path), maxClosures, programs, spans, done = std::move(done), descriptions = std::move(descriptions)] {
                std::string summary;
                try {
                    std::ostringstream body;
                    // Distinct by what was compiled: names and source identities are not unique (USD materials are often all
                    // "Material" with no identity).
                    std::set<std::tuple<std::string, uint64_t, uint64_t>> seen;
                    std::map<std::string, uint32_t> templates;
                    uint32_t reported = 0, fallbacks = 0, invalid = 0;
                    slab::CompileOptions options;
                    options.maxClosures = maxClosures;
                    for (const MaterialDescription& description : descriptions) {
                        const br::materials::MaterialLoweringResult lowered = br::materials::LowerMaterialDescription(description);
                        if (!seen.insert({ description.name, slab::TopologyHash(lowered.graph), slab::InstanceHash(lowered.graph) }).second) continue;
                        const slab::CompileResult compiled = slab::CompileSurface(lowered.graph, options);
                        ++reported;
                        if (!compiled.valid) {
                            ++invalid;
                        } else if (compiled.selectedTier < 0) {
                            ++fallbacks;
                        } else {
                            ++templates[slab::ProgramTemplateName(compiled.tiers[compiled.selectedTier].program.programTemplate)];
                        }
                        body << slab::FormatCompileReport(lowered.graph, compiled);
                        body << "  lowering: " << br::materials::DescribeLoweringReasons(lowered.reasons) << "\n\n";
                    }
                    std::ostringstream head;
                    head << "slab.report: " << reported << " distinct materials (" << descriptions.size() << " in use); selected templates:";
                    for (const auto& [name, count] : templates) head << " " << name << " " << count;
                    head << "; " << fallbacks << " fallbacks, " << invalid << " invalid";
                    head << "; programs: " << programs.live << " live, " << programs.retiring << " retiring, " << programs.freeIds
                         << " free ids, high water " << programs.highWater << ", " << programs.acquisitions << " slot bindings"
                         << "; binding spans: " << spans.liveEntries << " live entries, " << spans.retiringEntries << " retiring, "
                         << spans.freeEntries << " free in " << spans.freeRanges << " ranges, high water " << spans.highWater;
                    summary = head.str();
                    std::ofstream out(path, std::ios::binary);
                    if (!out) throw std::runtime_error("cannot write " + path);
                    out << summary << "\n\n" << body.str();
                    summary += "; written to " + path;
                } catch (const std::exception& e) {
                    summary = std::string("slab.report failed: ") + e.what();
                }
                if (done) done(summary);
            }).detach();
        });
}

uint32_t Renderer::GetPendingShaderCompileCount() const {
    uint32_t pending = PSOManager::GetInstance().PendingAsyncPipelineCount();
    if (auto* library = PSOManager::GetInstance().GetPipelineLibrary()) pending += library->BuildsPending();
    return pending;
}

br::render::ObjectStorageStats Renderer::GetObjectManagerStats() const {
    return m_pObjectManager ? m_pObjectManager->GetStats() : br::render::ObjectStorageStats{};
}

Renderer::SamplingReadinessSnapshot Renderer::GetSamplingReadinessSnapshot(bool includeExpensiveDiagnostics) const {
    SamplingReadinessSnapshot snapshot;
    const auto sceneStatus = GetSceneOverlapStatus();
    snapshot.sceneTaskInFlight = sceneStatus.taskInFlight;
    snapshot.hasCommittedSceneSnapshot = sceneStatus.hasCommittedSnapshot;
    snapshot.committedSceneSnapshotSequence = sceneStatus.committedSnapshotSequence;
    snapshot.pendingSceneSnapshotSequence = sceneStatus.pendingSnapshotSequence;

    if (m_pMaterialManager && !includeExpensiveDiagnostics) {
        // Pending texture work: reloads, and demand not yet resident (D12: a streamed texture shows its bootstrap mip until
        // the first footprint reaches streaming and its window loads).
        const auto textureStats = m_pMaterialManager->GetMaterialTextureStreamingReadinessStats();
        snapshot.pendingTextureReloads = textureStats.pendingReloadTextureCount + textureStats.pendingDemandTextureCount;
        snapshot.fullResolutionTextures = textureStats.fullResolutionResidentTextureCount;
    }
    else if (m_pMaterialManager) {
        const auto textureStats = m_pMaterialManager->GetMaterialTextureStreamingStats();
        snapshot.pendingTextureReloads = textureStats.pendingReloadTextureCount +
            m_pMaterialManager->GetMaterialTextureStreamingReadinessStats().pendingDemandTextureCount;
        snapshot.fullResolutionTextures = textureStats.fullResolutionResidentTextureCount;
        snapshot.materialTextures = textureStats.uniqueMaterialTextureCount;
        snapshot.streamableMaterialTextures = textureStats.uniqueStreamableTextureCount;
        snapshot.streamingEnabledMaterialTextures = textureStats.uniqueStreamingEnabledTextureCount;
        snapshot.streamableFullResolutionTextures = textureStats.streamableFullResolutionResidentTextureCount;
        snapshot.materialTextureResidentBytes = textureStats.totalResidentBytes;
        snapshot.streamableMaterialTextureResidentBytes = textureStats.streamableResidentBytes;
        snapshot.materialTextureResidentTopMipHistogram = textureStats.residentTopMipHistogram;
        snapshot.materialTextureRequestedTopMipHistogram = textureStats.requestedTopMipHistogram;
        snapshot.materialTextureFeedbackTopMipHistogram = textureStats.feedbackTopMipHistogram;
        snapshot.materialTexturesWithoutFeedback = textureStats.texturesWithoutFeedback;
        snapshot.materialTextureResidentBytesByTopMip = textureStats.residentBytesByTopMip;
        snapshot.materialTextureResidentShapeMismatchCount = textureStats.residentShapeMismatchTextureCount;
        snapshot.materialTextureResidentShapeMismatchBytes = textureStats.residentShapeMismatchBytes;
        snapshot.materialTextureDistinctPreparedCount = textureStats.distinctPreparedTextureCount;
        snapshot.materialTextureDistinctPreparedBytes = textureStats.distinctPreparedTextureBytes;
        snapshot.activeMaterialTextureResourceCount = textureStats.activeMaterialResourceCount;
        snapshot.activeMaterialTextureResourceBytes = textureStats.activeMaterialResourceBytes;
        snapshot.externallyManagedActiveTextureResourceCount = textureStats.externallyManagedActiveResourceCount;
        snapshot.externallyManagedActiveTextureResourceBytes = textureStats.externallyManagedActiveResourceBytes;
		snapshot.graphManagedParticipatingActiveTextureResourceCount = textureStats.graphManagedParticipatingActiveResourceCount;
		snapshot.graphManagedParticipatingActiveTextureResourceBytes = textureStats.graphManagedParticipatingActiveResourceBytes;
        snapshot.alphaTestedMaterialTextureCount = textureStats.alphaTestedTextureCount;
        snapshot.alphaTestedMaterialTextureMipCapViolationCount = textureStats.alphaTestedMipCapViolationCount;
        snapshot.materialTexturePublishedResourceIDs = textureStats.publishedResourceIDs;
        snapshot.largestMaterialTextureRecords.reserve(textureStats.largestResidentTextures.size());
        for (const auto& record : textureStats.largestResidentTextures) {
            std::ostringstream stream;
            stream
                << "streaming_id=" << record.streamingTextureID
                << " descriptor=" << record.imageDescriptorIndex
                << " resource=" << record.imageResourceID
                << " bytes=" << record.residentBytes
                << " resident_dimensions=" << record.residentWidth << "x" << record.residentHeight
                << " expected_resident_dimensions=" << record.expectedResidentWidth << "x" << record.expectedResidentHeight
                << " total_mips=" << record.totalMipCount
                << " resident_top_mip=" << record.residentTopMip
                << " resident_mip_count=" << record.residentMipCount
                << " requested_top_mip=" << record.requestedTopMip
                << " feedback_top_mip=";
            if (record.feedbackTopMip == UINT32_MAX) {
                stream << "none";
            }
            else {
                stream << record.feedbackTopMip;
            }
            stream
                << " eligible=" << (record.eligible ? 1 : 0)
                << " enabled=" << (record.enabled ? 1 : 0)
                << " alpha_tested=" << (record.alphaTested ? 1 : 0)
                << " identifier=\"" << record.identifier << "\"";
            snapshot.largestMaterialTextureRecords.push_back(stream.str());
        }
    }
    if (m_pMeshManager) {
        const auto clodStats = m_pMeshManager->GetCLodStreamingDebugStats();
        snapshot.residentClodGroups = clodStats.residentGroups;
        snapshot.residentClodAllocations = clodStats.residentAllocations;
        snapshot.residentClodAllocationBytes = clodStats.residentAllocationBytes;
        snapshot.totalClodStreamedBytes = clodStats.totalStreamedBytes;
        snapshot.queuedClodRequests = clodStats.queuedRequests;
        snapshot.inFlightClodGroups = clodStats.queuedOrInFlightGroups + clodStats.dispatchedOrInFlightGroups;
        snapshot.completedClodResults = clodStats.completedResults;
        snapshot.pendingDirectStorageLaunches = clodStats.pendingDirectStorageLaunches;
        snapshot.pendingDirectStorageUploads = clodStats.pendingDirectStorageUploads;
    }
    const auto taskStats = TaskSchedulerManager::GetInstance().GetQueueStats();
    snapshot.schedulerWorkerCount = TaskSchedulerManager::GetInstance().WorkerCount();
    for (std::size_t index = 0; index < snapshot.schedulerDomains.size(); ++index) {
        const auto& source = taskStats.domains[index];
        auto& target = snapshot.schedulerDomains[index];
        target.queued = source.queued;
        target.active = source.active;
        target.completed = source.completed;
        target.queueWaitMicros = source.queueWaitMicros;
        target.maxQueueWaitMicros = source.maxQueueWaitMicros;
        target.executionMicros = source.executionMicros;
        target.maxExecutionMicros = source.maxExecutionMicros;
        target.highWatermark = source.highWatermark;
        target.concurrency = TaskSchedulerManager::GetInstance().DomainConcurrency(
            static_cast<TaskDomain>(index));
        target.maxQueueWaitTask = source.maxQueueWaitTask;
        target.maxExecutionTask = source.maxExecutionTask;
    }
    if (m_rendererStatePublisher) {
        snapshot.rendererStatePublisher = m_rendererStatePublisher->Stats();
    }
    snapshot.ioTasks = taskStats.ioQueued + taskStats.ioActive;
    snapshot.backgroundTasks = taskStats.backgroundQueued + taskStats.backgroundActive;
    snapshot.shaderCompileTasks = taskStats.shaderCompileQueued + taskStats.shaderCompileActive;
    if (includeExpensiveDiagnostics) {
        const auto deferredReleaseStats = org::DescriptorHeapManager::GetInstance().GetDeferredReleaseStats();
        snapshot.deferredGpuReleaseCount = deferredReleaseStats.releaseCount;
        snapshot.deferredGpuReleaseResourceCount = deferredReleaseStats.resourceCount;
        snapshot.blockedGpuReleaseCount = deferredReleaseStats.blockedReleaseCount;
        snapshot.invalidGpuReleaseTimelineCount = deferredReleaseStats.invalidTimelineCount;
        snapshot.deviceErrorGpuReleaseTimelineCount = deferredReleaseStats.deviceErrorTimelineCount;
        snapshot.incompleteGpuReleaseTimelineCount = deferredReleaseStats.incompleteTimelineCount;
        snapshot.deferredGpuReleaseResourceIDs = std::move(deferredReleaseStats.resourceIDs);
        const auto deletionStats = org::DeletionManager::GetInstance().GetStats();
        snapshot.deletionQueueObjectCount = deletionStats.objectCount;
        snapshot.deletionQueueAllocationCount = deletionStats.allocationCount;
        snapshot.deletionQueueTrackedAllocationCount = deletionStats.trackedAllocationCount;
    }
    if (m_pObjectManager) {
        const auto objectStats = m_pObjectManager->GetStats();
        snapshot.deferredRetireQueueDepth = objectStats.deferredRetireQueueDepth;
        snapshot.drawRecordsAllocated = objectStats.instanceDrawRecordsAllocated;
    }
    return snapshot;
}

void Renderer::BeginFrameTaskGraphCapture() {
    br::telemetry::BeginFrameTaskGraphCapture(m_totalFramesRendered, m_frameIndex);
    m_lastFrameTaskNodeIndex = -1;
}

void Renderer::RecordFrameTaskStage(
    const char* stageName,
    br::telemetry::CpuTaskDomain domain,
    const std::chrono::steady_clock::time_point& stageStart,
    const std::chrono::steady_clock::time_point& stageEnd) {
    m_lastFrameTaskNodeIndex = br::telemetry::RecordFrameTaskNode(stageName, domain, m_lastFrameTaskNodeIndex, stageStart, stageEnd);
}

void Renderer::PublishFrameTaskGraphCapture() {
    br::telemetry::PublishFrameTaskGraphSnapshot();
}


void Renderer::StartAsyncStateGraphTrace(br::render::AsyncStateGraphTraceConfig config) {
    m_pendingAsyncStateGraphTrace = config;
    if (m_asyncStateGraph) m_asyncStateGraph->StartTrace(config);
}

bool Renderer::AsyncStateGraphTraceActive() const {
    return m_asyncStateGraph && m_asyncStateGraph->TraceActive();
}

br::render::AsyncStateGraphTraceReport Renderer::StopAsyncStateGraphTraceAndWriteReport(
    const std::filesystem::path& outputDirectory) {
    m_pendingAsyncStateGraphTrace.reset();
    return m_asyncStateGraph
        ? m_asyncStateGraph->StopTraceAndWriteReport(outputDirectory)
        : br::render::AsyncStateGraphTraceReport{};
}


void D3D12DebugCallback(
    D3D12_MESSAGE_CATEGORY Category,
    D3D12_MESSAGE_SEVERITY Severity,
    D3D12_MESSAGE_ID ID,
    LPCSTR pDescription,
    void* pContext) {
    std::string message(pDescription);

    // Redirect messages to spdlog based on severity
    switch (Severity) {
    case D3D12_MESSAGE_SEVERITY_CORRUPTION:
        spdlog::critical("D3D12 CORRUPTION: {}", message);
        break;
    case D3D12_MESSAGE_SEVERITY_ERROR:
        spdlog::error("D3D12 ERROR: {}", message);
        break;
    case D3D12_MESSAGE_SEVERITY_WARNING:
        spdlog::warn("D3D12 WARNING: {}", message);
        break;
    case D3D12_MESSAGE_SEVERITY_INFO:
        spdlog::info("D3D12 INFO: {}", message);
        break;
    case D3D12_MESSAGE_SEVERITY_MESSAGE:
        spdlog::debug("D3D12 MESSAGE: {}", message);
        break;
    }
}
