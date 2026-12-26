#pragma once

#include <atomic>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <map>
#include <span>
#include <string>
#include <vector>

#include <BasicRenderer/Streaming/ArtifactTypes.h>
#include <BasicRenderer/Streaming/PublishedTypes.h>

namespace br::render {
struct PublicationBundle;
struct PublishedRendererState;
class RendererStatePublisher;
class AsyncStateGraph;
class VersionedBufferRuntime;

class RendererStateRequestService {
public:
    RendererStateRequestService(AsyncStateGraph& graph, RendererStatePublisher& publisher);
    void RegisterProducer(ArtifactKind kind, ArtifactProducerRegistration registration);
    [[nodiscard]] std::function<void(std::uint64_t)> MakeSuspensionNotifier();
    ~RendererStateRequestService();

    ArtifactRequestResult Request(ArtifactAddress address, std::uint64_t revision,
        std::vector<ArtifactRequirement> requirements = {}, ArtifactPayload input = {},
        std::uint64_t inputFingerprint = 0);
    ArtifactRequestResult RequestExact(ArtifactAddress address, std::uint64_t revision,
        std::vector<ArtifactRequirement> requirements = {}, ArtifactPayload input = {},
        std::uint64_t inputFingerprint = 0);
    ArtifactRequestResult SubmitLatest(ArtifactIntent intent);
    std::vector<ArtifactRequestResult> SubmitLatestBatch(std::vector<ArtifactIntent> intents);
    // Fire-and-forget submission that never enters the graph mutex; for the
    // renderer owner thread. See AsyncStateGraph::PostIntents.
    void PostLatest(ArtifactIntent intent);
    void PostLatestBatch(std::vector<ArtifactIntent> intents);
    bool Invalidate(ArtifactKey key, std::uint64_t revision);
    void Cancel(ArtifactKey key);
    void Release(ArtifactKey key);
    void ReleaseBatch(std::span<const ArtifactKey> keys);
    [[nodiscard]] ArtifactDiagnostic Diagnose(ArtifactKey key) const;
    [[nodiscard]] std::uint64_t DesiredRevision(ArtifactKey key) const;
    [[nodiscard]] ArtifactSnapshot Snapshot(ArtifactAddress address) const;
    [[nodiscard]] ArtifactSnapshot Snapshot(ArtifactVersionID version) const;
    [[nodiscard]] ArtifactObservation ObserveWithSnapshot(ArtifactAddress address,
        std::function<void(std::uint64_t, const ArtifactSnapshot&)> callback);
	[[nodiscard]] ArtifactObservation ObserveKind(ArtifactKind kind,
		std::function<void(std::uint64_t, const ArtifactSnapshot&)> callback);
	[[nodiscard]] ArtifactAwaiter AwaitExact(ArtifactVersionHandle handle,
		ArtifactReadiness milestone, TaskLane lane, TaskDomain domain,
		std::function<void(const ArtifactSnapshot&)> onReached,
		std::function<void(const ArtifactTermination&)> onTerminal);
    // The renderer's versioned-buffer runtime (its publisher's): families and pools are made from it.
    [[nodiscard]] VersionedBufferRuntime& VersionedBuffers() const;
    [[nodiscard]] AsyncStateGraphStats Stats() const;
    [[nodiscard]] std::uint64_t Outstanding(ArtifactKind kind) const;
    [[nodiscard]] bool TraceActive() const;
    void TraceEvent(AsyncStateGraphTraceEventID event, ArtifactAddress address,
        std::uint64_t revision = 0, std::uint64_t generation = 0,
        AsyncStateGraphTracePayload payload = {}, ArtifactAddress related = {},
        std::uint64_t relatedRevision = 0);
    [[nodiscard]] std::uint64_t SubscribeReady(
        std::function<void(const ArtifactSnapshot&)> callback);
    void UnsubscribeReady(std::uint64_t subscription);
    void Stop();

    // Scheduler-boundary callback. Public so Renderer can wire it without
    // exposing graph producer registration to RendererHost.
    void OnArtifactReady(const ArtifactSnapshot& artifact);
    void OnCandidateRejected(std::uint64_t activeEpoch);
    // Cheap level-triggered wake used once per frame. It only submits work when
    // a retained ready root is newer than the active published fragment.
    void RefreshPublication();
    // The frames that have asked for it. Any thread: tells a publication that waits for a frame from one that frames pass by.
    [[nodiscard]] std::uint64_t PublicationFrames() const noexcept { return m_publicationFrames.load(std::memory_order_relaxed); }
    // The manifest state, the retained roots, the last builds' decisions and the publisher's pending patches (start-stall report).
    [[nodiscard]] std::string DescribePublication() const;

private:
    struct PublicationNodeCache {
        std::mutex mutex;
        std::map<ArtifactVersionID, std::weak_ptr<const PublicationBundle>> nodes;
        // Expired nodes are dropped when the map reaches this size, which is then set to twice what is left.
        std::size_t sweepAt = 128;
    };
    struct ManifestInput {
        std::uint64_t baseEpoch = 0;
        std::uint64_t dirtyGeneration = 0;
        std::shared_ptr<const PublishedRendererState> base;
        std::vector<ArtifactSnapshot> roots;
        std::shared_ptr<PublicationNodeCache> publicationNodes;
    };
    void MarkManifestDirty();
    void RequestManifest();
    // Manifest requests enter the graph; owner-thread callers schedule them on
    // the graph control domain instead of submitting inline.
    void ScheduleRequestManifest();
    static ArtifactBuildResult BuildManifest(const ArtifactBuildContext& context);

    AsyncStateGraph& m_graph;
    RendererStatePublisher& m_publisher;
    mutable std::mutex m_mutex;
    // Each slot retains the active root and the newest ready successor. A
    // single latest-root entry loses the old half of a coherent combination
    // when interdependent slots complete out of order.
    std::array<std::vector<ArtifactSnapshot>, kPublishedFragmentCount> m_roots;
    std::uint64_t m_manifestRevision = 0;
    std::uint64_t m_manifestDirtyGeneration = 0;
    std::uint64_t m_manifestSubmittedDirtyGeneration = 0;
    std::uint64_t m_manifestCompletedDirtyGeneration = 0;
    std::uint64_t m_manifestInFlightRevision = 0;
    bool m_manifestInFlight = false;
    std::shared_ptr<PublicationNodeCache> m_publicationNodes =
        std::make_shared<PublicationNodeCache>();
    std::atomic_bool m_accepting{ true };
    std::atomic_uint64_t m_publicationFrames{ 0 };
    TaskScope m_manifestScope;
};

} // namespace br::render
