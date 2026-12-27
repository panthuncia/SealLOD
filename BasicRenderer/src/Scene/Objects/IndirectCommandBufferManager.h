#pragma once
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <memory>
#include <mutex>
#include <span>
#include <atomic>

#include "BasicRenderer/Scene/Components.h"
#include "BasicRenderer/Assets/TechniqueDescriptor.h"
#include "Scene/Objects/IndirectStateArtifacts.h"
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include "BasicRenderer/Extensions/Buffers/SortedUnsignedIntBuffer.h"
#include <BasicRenderer/Streaming/WorkloadRequests.h>

namespace org { class DynamicGloballyIndexedResource; }
namespace org { class ResourceGroup; }
class ObjectManager;
class SortedUnsignedIntBuffer;
namespace org::runtime { class IUploadService; }
namespace br::render { class RendererStateRequestService; }
namespace br::render { struct PublishedRendererState; }

struct RenderPhase; // forward

class IndirectCommandBufferManager {
public:
    ~IndirectCommandBufferManager();

    static std::unique_ptr<IndirectCommandBufferManager> CreateUnique() {
        return std::unique_ptr<IndirectCommandBufferManager>(new IndirectCommandBufferManager());
    }
    static std::shared_ptr<IndirectCommandBufferManager> CreateShared() {
        return std::shared_ptr<IndirectCommandBufferManager>(new IndirectCommandBufferManager());
    }

    // Tell the manager about a draw workload once. This builds the inverted index:
    // RenderPhase -> [workloadKey].
    void RegisterWorkload(const DrawWorkloadKey& workloadKey);

    // Ensure we have buffers for all known workloads for this view.
    void CreateBuffersForView(uint64_t viewID, bool materializeIndirectArguments);

    // Remove buffers associated with a view
    void UnregisterBuffers(uint64_t viewID);

    // Update the buffer associated with the workload to accommodate numDraws.
    // Rounds up to increment size. Triggers per-view reallocation for that workload,
    // and resizes meshlet buffers (sum of all flags sizes).
    void UpdateBuffersForWorkload(const DrawWorkloadKey& workloadKey, unsigned int numDraws);
    void UpdateBuffersForWorkloads(std::span<const WorkloadCountUpdate> updates);
    void RequestWorkloadCount(const DrawWorkloadKey& workloadKey, unsigned int numDraws);
    void RequestWorkloadCounts(std::span<const WorkloadCountUpdate> updates);
    // Ingestion-time subscription. The object store pushes immutable active-list
    // journal changes through this boundary; artifact builds never query it.
    void AttachActiveDrawSource(ObjectManager& objectManager);
    // The revision of the first indirect root that holds every active-list change so far: a published root
    // (PublishedRendererState::indirectWorkloads.revision) at or past it lists every object added until now.
    std::uint64_t ActiveListRevision() const;
    // Captured publication inputs for one desired-state revision. The caller
    // selects these values from the object publication owner before scheduling.
    void PublishDesiredState(
        std::optional<br::render::ArtifactRequirement> objectBufferRequirement,
        std::uint64_t residentDrawRecordCount,
        const std::shared_ptr<const br::render::PublishedRendererState>& selectedState);
    void SetRendererStateServices(br::render::RendererStateRequestService* requests,
        std::shared_ptr<org::runtime::IUploadService> uploads);
    // End preparation while borrowed request/upload services are still alive.
    // Idempotent; must run before those services are destroyed.
    void Shutdown();

    // Set growth granularity
    void SetIncrementSize(unsigned int incrementSize);

private:
    IndirectCommandBufferManager();

    struct ActiveJournal {
        std::uint64_t revision = 0;
        std::shared_ptr<const std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry>> base;
        std::vector<std::shared_ptr<const std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry>>> appends;
        std::shared_ptr<br::render::VersionedGpuBufferJournal> bufferJournal;
        std::shared_ptr<br::render::VersionedGpuBufferBackingPool> backingPool;
        std::shared_ptr<const br::render::PublishedGpuBufferVersion> published;  // last acknowledged
    };
    struct DesiredSnapshot {
        std::uint64_t revision = 0;
        std::uint64_t activeMaterialRevision = 0;
        std::optional<br::render::ArtifactRequirement> objectBufferRequirement;
        std::uint64_t residentDrawRecordCount = 0;
        unsigned int incrementSize = 1000;
        std::unordered_map<DrawWorkloadKey, unsigned int, DrawWorkloadKey::Hasher> requestedCounts;
        std::unordered_map<DrawWorkloadKey, unsigned int, DrawWorkloadKey::Hasher> capacities;
        std::unordered_map<DrawWorkloadKey, std::uint64_t, DrawWorkloadKey::Hasher> workloadIDs;
        std::unordered_map<DrawWorkloadKey, ActiveJournal, DrawWorkloadKey::Hasher> activeJournals;
        std::unordered_map<DrawWorkloadKey, br::render::VersionedGpuBufferJournal::Capture,
            DrawWorkloadKey::Hasher> activeCaptures;
        std::unordered_set<std::uint64_t> viewIDs;
        std::unordered_set<std::uint64_t> argumentViewIDs;
        std::unordered_map<std::uint64_t, std::uint64_t> viewLifetimeRevisions;
    };

    std::unordered_map<DrawWorkloadKey, unsigned int, DrawWorkloadKey::Hasher> m_workloadToCapacity;
    std::unordered_map<DrawWorkloadKey, unsigned int, DrawWorkloadKey::Hasher> m_workloadToRequestedCount;
    std::unordered_map<DrawWorkloadKey, unsigned int, DrawWorkloadKey::Hasher> m_workloadToPublishedCount;
    std::unordered_map<DrawWorkloadKey, std::uint64_t, DrawWorkloadKey::Hasher> m_workloadIDs;
    std::uint64_t m_nextWorkloadID = 1;
    std::unordered_set<std::uint64_t> m_viewIDs;
    // Culling needs an active workload for every view, but only views that
    // execute mesh draws need a private indirect-argument buffer/counter.
    std::unordered_set<std::uint64_t> m_argumentViewIDs;
    std::unordered_map<std::uint64_t, std::uint64_t> m_viewLifetimeRevisions;
    unsigned int m_incrementSize = 1000;
    br::render::RendererStateRequestService* m_rendererStateRequests = nullptr;
    std::shared_ptr<org::runtime::IUploadService> m_uploadService;
    std::unordered_map<DrawWorkloadKey, ActiveJournal, DrawWorkloadKey::Hasher> m_activeJournals;
    mutable std::mutex m_desiredMutex;
    TaskScope m_buildScope;
    std::atomic_bool m_buildScheduled{ false };
    std::atomic_bool m_stopping{ false };
	std::atomic<std::uint64_t> m_admittedRootRevision{ 0 };
	std::atomic<std::uint64_t> m_publishedRootRevision{ 0 };
	std::atomic<std::uint64_t> m_lastAdmissionRetirementEpoch{ 0 };
    struct ActiveDrawObserverState {
        std::mutex mutex;
        IndirectCommandBufferManager* owner = nullptr;
    };
    std::shared_ptr<ActiveDrawObserverState> m_activeDrawObserver;
    std::uint64_t m_desiredMutationRevision = 1;
    std::uint64_t m_activeListRevision = 0; // m_desiredMutationRevision at the last change of an active list
    std::uint64_t m_consumedMutationRevision = 0;
    std::uint64_t m_lastObjectBufferRevision = 0;
    std::optional<br::render::ArtifactRequirement> m_objectBufferRequirement;
    std::uint64_t m_lastMaterialRevision = 0;
    std::uint64_t m_lastResidentDrawRecordCount = 0;
    struct SubmittedArtifact {
        std::uint64_t revision = 0;
        br::render::ArtifactVersionHandle handle;
    };
    std::mutex m_submissionCacheMutex;
    std::unordered_map<br::render::ArtifactAddress, SubmittedArtifact,
        br::render::ArtifactAddress::Hasher> m_submittedArtifacts;
    // The root m_admittedRootRevision names, until it is published or fails. Guarded by m_submissionCacheMutex, as are
    // m_failedBuilds and every write of m_admittedRootRevision.
    br::render::ArtifactVersionHandle m_admittedRoot;
    // Failed versions of each cached artifact. A failed version never becomes ready and asking for its revision again returns
    // it, so the count is part of the revisions requested afterwards. It never decreases: revisions of an address only grow.
    std::unordered_map<br::render::ArtifactAddress, std::uint64_t,
        br::render::ArtifactAddress::Hasher> m_failedBuilds;
    // Roots that failed since the last published one. Lengthens the wait before the next build.
    std::atomic<std::uint32_t> m_failedRootBuilds{ 0 };
    // Gives up an admitted root that ended without becoming ready: it is never published, so the admission gate would stay
    // closed. Returns whether it did, in which case the desired state must be built again.
    [[nodiscard]] bool RetireFailedRoot();
    // A removed view's lifetime and argument artifacts, kept until an indirect root built without the view is published
    // (D143): the published root and any admitted one still name them, and releasing them under those roots left the
    // workload node rebuilding the published root and never building the admitted one, so indirect state, and with it every
    // object buffer publication (transforms, new objects), stopped. Guarded by m_desiredMutex.
    struct PendingViewRelease {
        std::uint64_t revision = 0; // the first desired revision without the view
        std::vector<br::render::ArtifactAddress> addresses;
    };
    std::vector<PendingViewRelease> m_pendingViewReleases;
    void ReleaseRetiredViews(std::uint64_t publishedRootRevision);

    void OnActiveDrawSetMutation(const DrawWorkloadKey& workloadKey, bool replace,
        std::uint64_t revision,
        std::shared_ptr<const std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry>> entries);
    void ScheduleDesiredBuild();
    void DrainDesiredBuild(const br::TaskContext& context);
    [[nodiscard]] bool BuildDesiredState(DesiredSnapshot snapshot);
    [[nodiscard]] DesiredSnapshot CaptureDesiredSnapshotLocked() const;
    void EnsureWorkloadRegistered(const DrawWorkloadKey& workloadKey);
};
