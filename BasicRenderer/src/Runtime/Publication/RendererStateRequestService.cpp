#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>

#include <algorithm>
#include <map>
#include <tuple>
#include <unordered_set>

#include <BasicTelemetry/Telemetry.h>

#include <BasicRenderer/Streaming/StaticSceneArtifacts.h>
#include "Integrations/Materials/Store/MaterialStateArtifacts.h"
#include "Integrations/CLod/GeometryBufferStateArtifacts.h"
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Render/RenderGraph/ExecutionState.h"
#include "Resources/Resource.h"

namespace br::render {

namespace {
// What the last manifest builds decided, for the start-stall report (DescribePublication).
struct ManifestBuildTrace {
    std::mutex mutex;
    std::uint64_t builds = 0, cancelled = 0, notMonotonic = 0, notCoherent = 0;
    std::size_t lastRoots = 0, lastClosures = 0;
    std::uint64_t lastSelectedMask = 0;
    std::string lastUnready;
};
ManifestBuildTrace& BuildTrace() {
    static ManifestBuildTrace trace;
    return trace;
}

// The first snapshot in a root's closure that has not reached its publication milestone, or empty.
std::string FirstUnready(const ArtifactSnapshot& root, std::vector<ArtifactVersionID>& visited) {
    const auto requiredReadiness = root.gpuSubmissions ? ArtifactReadiness::UploadSubmitted : ArtifactReadiness::CpuReady;
    if (!root.Version() || !ArtifactReachedMilestone(root.readiness, requiredReadiness)) {
        return std::format("{}:{}:{} rev {} gen {} readiness {}", static_cast<unsigned>(root.key.kind), root.key.primaryID,
            root.key.variantID, root.revision, root.generation, static_cast<unsigned>(root.readiness));
    }
    if (std::ranges::contains(visited, root.Version())) return {};
    visited.push_back(root.Version());
    const auto artifact = root.payload.Get<RendererStateFragmentArtifact>();
    if (!artifact) return {};
    for (const auto& dependency : artifact->fragment.dependencyClosure) {
        if (auto found = FirstUnready(dependency, visited); !found.empty()) return found;
    }
    return {};
}
}

std::string RendererStateRequestService::DescribePublication() const {
    const auto active = m_publisher.Active();
    std::string text;
    {
        std::lock_guard lock(m_mutex);
        text = std::format("accepting={} inFlight={} inFlightRevision={} manifestRevision={} dirty={} submitted={} completed={};",
            m_accepting.load(std::memory_order_acquire), m_manifestInFlight, m_manifestInFlightRevision, m_manifestRevision,
            m_manifestDirtyGeneration, m_manifestSubmittedDirtyGeneration, m_manifestCompletedDirtyGeneration);
        for (std::size_t index = 0; index < m_roots.size(); ++index) {
            const auto activeRoot = active ? active->Fragment(static_cast<PublishedFragmentKind>(index)).publicationRoot
                                           : ArtifactVersionID{};
            if (m_roots[index].empty() && !activeRoot) continue;
            text += std::format(" fragment {}: active rev {} gen {};", index, activeRoot.revision, activeRoot.generation);
            for (const auto& root : m_roots[index]) {
                std::vector<ArtifactVersionID> visited;
                const auto unready = FirstUnready(root, visited);
                text += std::format(" root {}:{}:{} rev {} gen {} readiness {} gpu {} unready '{}';",
                    static_cast<unsigned>(root.key.kind), root.key.primaryID, root.key.variantID, root.revision,
                    root.generation, static_cast<unsigned>(root.readiness), static_cast<bool>(root.gpuSubmissions), unready);
            }
        }
    }
    {
        auto& trace = BuildTrace();
        std::lock_guard lock(trace.mutex);
        text += std::format(" builds={} cancelled={} notMonotonic={} notCoherent={} lastRoots={} lastClosures={} lastSelected=0x{:x} lastUnready='{}';",
            trace.builds, trace.cancelled, trace.notMonotonic, trace.notCoherent, trace.lastRoots, trace.lastClosures,
            trace.lastSelectedMask, trace.lastUnready);
    }
    text += " publisher: " + m_publisher.DescribePending();
    return text;
}

std::function<void(std::uint64_t)> RendererStateRequestService::MakeSuspensionNotifier() {
    return m_graph.MakeSuspensionNotifier();
}

void RendererStateRequestService::RegisterProducer(ArtifactKind kind, ArtifactProducerRegistration registration) {
        m_graph.RegisterProducer(kind, std::move(registration));
    }


void RendererStateRequestService::Release(ArtifactKey key) { m_graph.Release(key); }

void RendererStateRequestService::ReleaseBatch(std::span<const ArtifactKey> keys) { m_graph.ReleaseBatch(keys); }

ArtifactSnapshot RendererStateRequestService::Snapshot(ArtifactAddress address) const {
        return m_graph.Snapshot(address);
    }

ArtifactSnapshot RendererStateRequestService::Snapshot(ArtifactVersionID version) const {
        return m_graph.Snapshot(version);
    }

ArtifactObservation RendererStateRequestService::ObserveWithSnapshot(ArtifactAddress address,
        std::function<void(std::uint64_t, const ArtifactSnapshot&)> callback) {
        return m_graph.ObserveWithSnapshot(address, std::move(callback));
    }

ArtifactObservation RendererStateRequestService::ObserveKind(ArtifactKind kind,
		std::function<void(std::uint64_t, const ArtifactSnapshot&)> callback) {
		return m_graph.ObserveKind(kind, std::move(callback));
	}

ArtifactAwaiter RendererStateRequestService::AwaitExact(ArtifactVersionHandle handle,
		ArtifactReadiness milestone, TaskLane lane, TaskDomain domain,
		std::function<void(const ArtifactSnapshot&)> onReached,
		std::function<void(const ArtifactTermination&)> onTerminal) {
		return m_graph.AwaitExact(std::move(handle), milestone, lane, domain,
			std::move(onReached), std::move(onTerminal));
	}

AsyncStateGraphStats RendererStateRequestService::Stats() const { return m_graph.Stats(); }
VersionedBufferRuntime& RendererStateRequestService::VersionedBuffers() const { return *m_publisher.VersionedBuffers(); }

std::uint64_t RendererStateRequestService::Outstanding(ArtifactKind kind) const {
        return m_graph.Outstanding(kind);
    }

bool RendererStateRequestService::TraceActive() const { return m_graph.TraceActive(); }

void RendererStateRequestService::TraceEvent(AsyncStateGraphTraceEventID event, ArtifactAddress address,
        std::uint64_t revision, std::uint64_t generation,
        AsyncStateGraphTracePayload payload, ArtifactAddress related,
        std::uint64_t relatedRevision) {
        m_graph.TraceEvent(event, address, revision, generation, payload,
            related, relatedRevision);
    }

std::uint64_t RendererStateRequestService::SubscribeReady(
        std::function<void(const ArtifactSnapshot&)> callback) {
        return m_graph.AddReadyCallback(std::move(callback));
    }

void RendererStateRequestService::UnsubscribeReady(std::uint64_t subscription) {
        m_graph.RemoveReadyCallback(subscription);
    }

RendererStateRequestService::RendererStateRequestService(
    AsyncStateGraph& graph, RendererStatePublisher& publisher)
    : m_graph(graph), m_publisher(publisher) {
    m_manifestScope = TaskSchedulerManager::GetInstance().CreateScope("RendererStateRequestService::Manifest");
    m_graph.RegisterProducer(ArtifactKind::FrameManifest, {
        TaskLane::Streaming, TaskDomain::GraphPublication,
        "RendererStateRequestService::BuildManifest", &RendererStateRequestService::BuildManifest });
}

RendererStateRequestService::~RendererStateRequestService() { Stop(); }

ArtifactRequestResult RendererStateRequestService::Request(ArtifactAddress key, std::uint64_t revision,
    std::vector<ArtifactRequirement> requirements, ArtifactPayload input,
    std::uint64_t inputFingerprint) {
    if (!m_accepting.load(std::memory_order_acquire)) {
        return { ArtifactRequestStatus::ShuttingDown, 0, {} };
    }
    return RequestExact(key, revision, std::move(requirements), std::move(input), inputFingerprint);
}

ArtifactRequestResult RendererStateRequestService::RequestExact(ArtifactAddress key,
    std::uint64_t revision, std::vector<ArtifactRequirement> requirements,
    ArtifactPayload input, std::uint64_t inputFingerprint) {
    if (!m_accepting.load(std::memory_order_acquire)) {
        return { ArtifactRequestStatus::ShuttingDown, 0, {} };
    }
    // Exact requests post like every other submission. They are not coalescible:
    // an exact request names one version, so latest-wins supersession would be
    // wrong for it. A refusal is no longer a call-time status; it is delivered
    // on the returned version, which fails any consumer that required it and
    // dispatches the terminal branch of any awaiter registered against it.
    return m_graph.PostRequest({ key, revision, std::move(requirements),
        std::move(input), inputFingerprint }, /*coalescible*/ false);
}

// Every production submission is posted: the caller gets a predicted handle and
// the drain installs the request. The synchronous entry points on AsyncStateGraph
// remain for tests and teardown, which need a decision on the calling thread.
ArtifactRequestResult RendererStateRequestService::SubmitLatest(ArtifactIntent intent) {
    if (!m_accepting.load(std::memory_order_acquire)) {
        return { ArtifactRequestStatus::ShuttingDown, 0, {} };
    }
    return m_graph.PostRequest(std::move(intent));
}

std::vector<ArtifactRequestResult> RendererStateRequestService::SubmitLatestBatch(
    std::vector<ArtifactIntent> intents) {
    if (!m_accepting.load(std::memory_order_acquire)) {
        return std::vector<ArtifactRequestResult>(intents.size(),
            ArtifactRequestResult{ ArtifactRequestStatus::ShuttingDown, 0, {} });
    }
    return m_graph.PostIntentBatch(std::move(intents));
}

void RendererStateRequestService::PostLatest(ArtifactIntent intent) {
    if (!m_accepting.load(std::memory_order_acquire)) return;
    std::vector<ArtifactIntent> intents;
    intents.push_back(std::move(intent));
    m_graph.PostIntents(std::move(intents));
}

void RendererStateRequestService::PostLatestBatch(std::vector<ArtifactIntent> intents) {
    if (!m_accepting.load(std::memory_order_acquire)) return;
    m_graph.PostIntents(std::move(intents));
}

void RendererStateRequestService::ScheduleRequestManifest() {
    if (!m_accepting.load(std::memory_order_acquire)) return;
    const bool submitted = m_manifestScope.Valid() && TaskSchedulerManager::GetInstance().Submit(
        m_manifestScope, TaskLane::FrameCritical, TaskDomain::GraphControl,
        "RendererStateRequestService::RequestManifest",
        [this](const br::TaskContext& context) {
            if (!context.StopRequested()) RequestManifest();
        });
    if (!submitted) basic_telemetry::AddCounter("SARP.RendererStateManifest.ScheduleRejected");
}

bool RendererStateRequestService::Invalidate(ArtifactKey key, std::uint64_t revision) {
    return m_accepting.load(std::memory_order_acquire) && m_graph.Invalidate(key, revision);
}

void RendererStateRequestService::Cancel(ArtifactKey key) { m_graph.Cancel(key); }
ArtifactDiagnostic RendererStateRequestService::Diagnose(ArtifactKey key) const { return m_graph.Diagnose(key); }
std::uint64_t RendererStateRequestService::DesiredRevision(ArtifactKey key) const {
    return m_graph.DesiredRevision(key);
}

void RendererStateRequestService::OnArtifactReady(const ArtifactSnapshot& artifact) {
    if (!m_accepting.load(std::memory_order_acquire)) return;
    if (artifact.key.kind == ArtifactKind::FrameManifest) {
        const bool publishable = artifact.readiness == ArtifactReadiness::UploadSubmitted ||
            artifact.readiness == ArtifactReadiness::GpuReady ||
            artifact.readiness == ArtifactReadiness::Published;
        const bool terminal = artifact.readiness == ArtifactReadiness::Failed ||
            artifact.readiness == ArtifactReadiness::Cancelled ||
            artifact.readiness == ArtifactReadiness::Superseded;
        if (!publishable && !terminal) return;
        std::uint64_t coveredDirtyGenerations = 0;
        {
            std::lock_guard lock(m_mutex);
            if (artifact.revision == m_manifestInFlightRevision) {
                coveredDirtyGenerations = m_manifestSubmittedDirtyGeneration -
                    (std::min)(m_manifestCompletedDirtyGeneration,
                        m_manifestSubmittedDirtyGeneration);
                m_manifestCompletedDirtyGeneration = m_manifestSubmittedDirtyGeneration;
                m_manifestInFlight = false;
                m_manifestInFlightRevision = 0;
            } else {
                return;
            }
        }
        basic_telemetry::AddCounter("SARP.RendererStateManifest.BuildsCompleted");
        basic_telemetry::Record("SARP.RendererStateManifest.DirtyGenerationsCovered",
            coveredDirtyGenerations);
        if (m_publisher.PublishArtifact(artifact)) {
            basic_telemetry::AddCounter("SARP.RendererStateManifest.AcceptedCommits");
        } else {
            basic_telemetry::AddCounter("SARP.RendererStateManifest.UnchangedCommits");
        }
        // PublishArtifact only enqueues a candidate. Renderer::Update commits it
        // before calling RefreshPublication for the frame. Building a successor
        // here would therefore capture the previous active epoch and guarantees
        // needless rejection whenever roots arrived during this build. Let the
        // level-trigger below chain the successor from the committed base.
        return;
    }
    const auto fragment = artifact.payload.Get<RendererStateFragmentArtifact>();
    if (!fragment || !fragment->publishRoot) return;
    {
        std::lock_guard lock(m_mutex);
        const auto index = static_cast<std::size_t>(fragment->kind);
        if (index >= m_roots.size()) return;
        auto& roots = m_roots[index];
        const auto existing = std::ranges::find_if(roots, [&](const ArtifactSnapshot& value) {
            return value.Version() == artifact.Version();
        });
        bool changed = false;
        if (existing != roots.end()) {
            changed = existing->readiness != artifact.readiness;
            *existing = artifact;
        } else {
            roots.push_back(artifact);
            changed = true;
        }

        const auto newest = std::ranges::max_element(roots, [](const ArtifactSnapshot& left,
            const ArtifactSnapshot& right) {
            return std::tie(left.revision, left.generation) <
                std::tie(right.revision, right.generation);
        });
        const auto newestVersion = newest != roots.end() ? newest->Version() : ArtifactVersionID{};
        std::erase_if(roots, [&](const ArtifactSnapshot& value) {
			// The publisher, process source, and in-flight frame slots already own
			// the active root. Retaining it here as well adds an extra exact closure
			// beyond the bounded backing-ring model. Manifest inputs carry the active
			// state as their base, so only the newest candidate root belongs here.
            return value.Version() != newestVersion;
        });
        if (!changed) return;
        ++m_manifestDirtyGeneration;
        basic_telemetry::AddCounter("SARP.RendererStateManifest.WakeRequests");
        basic_telemetry::SetGauge("SARP.RendererStateManifest.DirtyGeneration",
            static_cast<std::int64_t>(m_manifestDirtyGeneration));
    }
    RequestManifest();
}

void RendererStateRequestService::OnCandidateRejected(std::uint64_t) {
    if (m_accepting.load(std::memory_order_acquire)) MarkManifestDirty();
}

void RendererStateRequestService::RefreshPublication() {
    m_publicationFrames.fetch_add(1, std::memory_order_relaxed);
    if (!m_accepting.load(std::memory_order_acquire)) return;
    const auto active = m_publisher.Active();
    bool needsManifest = false;
    {
        std::lock_guard lock(m_mutex);
        for (std::size_t index = 0; index < m_roots.size() && !needsManifest; ++index) {
            const auto activeRoot = active
                ? active->Fragment(static_cast<PublishedFragmentKind>(index)).publicationRoot
                : ArtifactVersionID{};
            needsManifest = std::ranges::any_of(m_roots[index], [&](const auto& root) {
                return root.Version() != activeRoot &&
                    (!activeRoot || root.revision > activeRoot.revision ||
                        (root.revision == activeRoot.revision &&
                            root.generation > activeRoot.generation));
            });
        }
        // This is a level-triggered recovery path. A completed manifest may be
        // cancelled, replaced as a candidate, or fail to advance the active
        // state. Once no successor is pending, mint exactly one new dirty
        // generation so retained newer roots cannot remain stranded.
        if (needsManifest && !m_manifestInFlight &&
            m_manifestDirtyGeneration <= m_manifestSubmittedDirtyGeneration) {
            ++m_manifestDirtyGeneration;
            basic_telemetry::AddCounter("SARP.RendererStateManifest.WakeRequests");
            basic_telemetry::AddCounter("SARP.RendererStateManifest.LevelTriggeredWakes");
            basic_telemetry::SetGauge("SARP.RendererStateManifest.DirtyGeneration",
                static_cast<std::int64_t>(m_manifestDirtyGeneration));
        }
    }
    // RequestManifest performs both the dirty-generation and single-in-flight
    // checks. Calling it for every level-triggered newer root is required when
    // dirtyGeneration already exceeds submittedGeneration: that is precisely
    // the case left after a candidate was enqueued and then committed. It is
    // scheduled because this is the renderer owner thread.
    if (needsManifest) ScheduleRequestManifest();
}

void RendererStateRequestService::MarkManifestDirty() {
    {
        std::lock_guard lock(m_mutex);
        if (!m_accepting.load(std::memory_order_acquire)) return;
        ++m_manifestDirtyGeneration;
        basic_telemetry::AddCounter("SARP.RendererStateManifest.WakeRequests");
        basic_telemetry::SetGauge("SARP.RendererStateManifest.DirtyGeneration",
            static_cast<std::int64_t>(m_manifestDirtyGeneration));
    }
    // Reached from the publisher's rejection callback on the owner thread.
    ScheduleRequestManifest();
}

void RendererStateRequestService::RequestManifest() {
    auto input = std::make_shared<ManifestInput>();
    std::uint64_t manifestRevision = 0;
    {
        std::lock_guard lock(m_mutex);
        if (!m_accepting.load(std::memory_order_acquire) ||
            m_manifestDirtyGeneration <= m_manifestSubmittedDirtyGeneration) return;
        if (m_manifestInFlight) {
            basic_telemetry::AddCounter("SARP.RendererStateManifest.CoalescedWakes");
            return;
        }
        if (const auto active = m_publisher.Active()) {
            // Graph versions retain immutable build inputs beyond frame
            // retirement. A coherence base is not a semantic GPU consumer:
            // archiving its catalog/bindings pins every old backing ring slot.
            // Selection below consults only fragment metadata and payloads.
            auto base = std::make_shared<PublishedRendererState>(*active);
            base->resourceCatalog.reset();
            base->bindingBundle.reset();
            input->base = std::move(base);
        }
        input->baseEpoch = input->base ? input->base->epoch : 0u;
        input->dirtyGeneration = m_manifestDirtyGeneration;
        input->publicationNodes = m_publicationNodes;
        input->roots.reserve(m_roots.size() * 2u);
        const auto appendRoot = [&input](const ArtifactSnapshot& root) {
            const auto duplicate = std::ranges::any_of(input->roots, [&](const ArtifactSnapshot& value) {
                return value.Version() == root.Version();
            });
            if (!duplicate) input->roots.push_back(root);
        };
        for (const auto& roots : m_roots) {
            for (const auto& root : roots) appendRoot(root);
        }
        // A ready successor may have been built from an intermediate root that
        // is no longer the active or newest root for that slot. Its exact
        // dependency snapshot is the authoritative history needed to assemble
        // the coherent combination; do not require producers to republish it.
        for (std::size_t cursor = 0; cursor < input->roots.size(); ++cursor) {
            const auto artifact = input->roots[cursor].payload.Get<RendererStateFragmentArtifact>();
            if (!artifact) continue;
            for (const auto& dependency : artifact->fragment.dependencyClosure) {
                const auto dependencyRoot = dependency.payload.Get<RendererStateFragmentArtifact>();
                if (dependencyRoot && dependencyRoot->publishRoot) appendRoot(dependency);
            }
        }
        manifestRevision = ++m_manifestRevision;
        m_manifestSubmittedDirtyGeneration = input->dirtyGeneration;
        m_manifestInFlightRevision = manifestRevision;
        m_manifestInFlight = true;
    }
    // Posted: this runs on the single-slot GraphControl domain that also hosts
    // the graph drain, so a synchronous (waiting) submission here would wait on
    // a drain that cannot run until this task yields.
    const auto status = m_graph.PostRequest({ { ArtifactKind::FrameManifest, 0, 0 },
        manifestRevision, {}, ArtifactPayload::Make<ManifestInput>(input), manifestRevision }).status;
    // ArtifactRequestStatus is not a truth value: Accepted intentionally has
    // the zero enumerator.  Converting it to bool inverted the common path,
    // cleared the in-flight revision, and caused OnArtifactReady to discard
    // every successfully built manifest.
    if (status == ArtifactRequestStatus::Accepted ||
        status == ArtifactRequestStatus::AlreadyDesired) {
        basic_telemetry::AddCounter("SARP.RendererStateManifest.BuildsSubmitted");
        return;
    }
    std::lock_guard lock(m_mutex);
    if (m_manifestInFlightRevision == manifestRevision) {
        m_manifestInFlight = false;
        m_manifestInFlightRevision = 0;
        m_manifestSubmittedDirtyGeneration = m_manifestCompletedDirtyGeneration;
    }
    basic_telemetry::AddCounter("SARP.RendererStateManifest.SubmissionFailures");
    basic_telemetry::SetGauge("SARP.RendererStateManifest.SubmissionFailureStatus",
        static_cast<std::int64_t>(status));
}

ArtifactBuildResult RendererStateRequestService::BuildManifest(const ArtifactBuildContext& context) {
    const auto input = context.input.Get<ManifestInput>();
    if (!input) return ArtifactBuildResult::Failure("frame manifest input type mismatch");

    const auto coherent = [](const PublishedRendererState& candidate) {
        for (std::size_t index = 0; index < kPublishedFragmentCount; ++index) {
            const auto kind = static_cast<PublishedFragmentKind>(index);
            const auto& fragment = candidate.Fragment(kind);
            if (fragment.revision == 0) continue;
            for (const auto& dependency : fragment.dependencyClosure) {
                const auto root = dependency.payload.Get<RendererStateFragmentArtifact>();
                if (!root || !root->publishRoot) continue;
                const auto& selected = candidate.Fragment(root->kind);
                if (selected.publicationRoot != dependency.Version()) return false;
            }
            for (const auto& dependency : fragment.publicationDependencies) {
                if (dependency.publishRoot &&
                    candidate.Fragment(dependency.fragmentKind).publicationRoot !=
                        dependency.artifact) return false;
            }
        }
        return true;
    };

    using Selection = std::array<std::optional<ArtifactSnapshot>, kPublishedFragmentCount>;
    const auto sameArtifact = [](const ArtifactSnapshot& left, const ArtifactSnapshot& right) {
        return left.Version() == right.Version();
    };
    const auto publicationReady = [](auto&& self, const ArtifactSnapshot& root,
        std::vector<ArtifactVersionID>& visited) -> bool {
        const auto requiredReadiness = root.gpuSubmissions
            ? ArtifactReadiness::UploadSubmitted : ArtifactReadiness::CpuReady;
        if (!root.Version() || !ArtifactReachedMilestone(
            root.readiness, requiredReadiness)) return false;
        if (std::ranges::contains(visited, root.Version())) return true;
        visited.push_back(root.Version());
        const auto artifact = root.payload.Get<RendererStateFragmentArtifact>();
        if (!artifact) return true;
        return std::ranges::all_of(artifact->fragment.dependencyClosure,
            [&](const ArtifactSnapshot& dependency) {
                return self(self, dependency, visited);
            });
    };
    const auto addClosure = [&](auto&& self, const ArtifactSnapshot& root, Selection& selection) -> bool {
        const auto artifact = root.payload.Get<RendererStateFragmentArtifact>();
        if (!artifact || !artifact->publishRoot || artifact->kind == PublishedFragmentKind::Count) {
            return false;
        }
        auto& slot = selection[static_cast<std::size_t>(artifact->kind)];
        if (slot) return sameArtifact(*slot, root);
        slot = root;
        for (const auto& dependency : artifact->fragment.dependencyClosure) {
            const auto dependencyRoot = dependency.payload.Get<RendererStateFragmentArtifact>();
            if (dependencyRoot && dependencyRoot->publishRoot &&
                !self(self, dependency, selection)) return false;
        }
        return true;
    };
    const auto merge = [&](Selection& destination, const Selection& source) {
        for (std::size_t index = 0; index < source.size(); ++index) {
            if (destination[index] && source[index] &&
                !sameArtifact(*destination[index], *source[index])) return false;
        }
        for (std::size_t index = 0; index < source.size(); ++index) {
            if (source[index]) destination[index] = source[index];
        }
        return true;
    };
    const auto makeBundle = [&input](const ArtifactSnapshot& root) {
        std::map<ArtifactVersionID, std::shared_ptr<const PublicationBundle>> nodes;
        const auto buildNode = [&](auto&& self, const ArtifactSnapshot& snapshot)
            -> std::shared_ptr<const PublicationBundle> {
            const auto requiredReadiness = snapshot.gpuSubmissions
                ? ArtifactReadiness::UploadSubmitted : ArtifactReadiness::CpuReady;
            if (!snapshot.Version() || !ArtifactReachedMilestone(
                snapshot.readiness, requiredReadiness)) return {};
            if (const auto found = nodes.find(snapshot.Version()); found != nodes.end()) {
                return found->second;
            }
            if (input->publicationNodes) {
                std::lock_guard cacheLock(input->publicationNodes->mutex);
                if (const auto found = input->publicationNodes->nodes.find(snapshot.Version());
                    found != input->publicationNodes->nodes.end()) {
                    if (auto cached = found->second.lock()) {
                        nodes.emplace(snapshot.Version(), cached);
                        basic_telemetry::AddCounter(
                            "SARP.RendererStatePublisher.PublicationNodeCacheHits");
                        return cached;
                    }
                    input->publicationNodes->nodes.erase(found);
                }
            }
            auto node = std::make_shared<PublicationBundle>();
            node->root = snapshot.Version();
            node->versions.push_back(snapshot.Version());
            if (snapshot.gpuSubmissions) node->gpuSubmissions.push_back(snapshot.gpuSubmissions);
            nodes.emplace(snapshot.Version(), node);
            const auto fragment = snapshot.payload.Get<RendererStateFragmentArtifact>();
            if (!fragment) {
                if (const auto page = snapshot.payload.Get<PublishedStaticScenePage>()) {
                    for (const auto& version : page->publicationDependencies) {
                        if (version && !std::ranges::contains(node->versions, version))
                            node->versions.push_back(version);
                    }
                }
                return node;
            }
            node->resourceHolds.insert(node->resourceHolds.end(),
                fragment->fragment.resourceHolds.begin(),
                fragment->fragment.resourceHolds.end());
            for (const auto& dependency : fragment->fragment.dependencyClosure) {
                auto parent = self(self, dependency);
                if (!parent) return {};
                node->parents.push_back(std::move(parent));
            }
            for (const auto& parent : node->parents) {
                for (const auto& version : parent->versions) {
                    if (!std::ranges::contains(node->versions, version))
                        node->versions.push_back(version);
                }
            }
            if (const auto scene = fragment->fragment.payload.Get<PublishedStaticSceneState>();
                scene && scene->ownership) {
                node->sceneOwnershipHolds.push_back(scene->ownership);
            }
            // Each node stores the submissions reachable from its own root.
            // Successor manifests can therefore reuse the immutable node
            // without traversing and rebuilding its entire dependency closure.
            std::vector<std::shared_ptr<const GpuSubmissionSet>> submissions =
                node->gpuSubmissions;
            for (const auto& parent : node->parents) {
                for (const auto& submission : parent->gpuSubmissions) {
                    if (submission && !std::ranges::contains(submissions, submission))
                        submissions.push_back(submission);
                }
            }
            node->gpuSubmissions = std::move(submissions);
            if (input->publicationNodes) {
                std::lock_guard cacheLock(input->publicationNodes->mutex);
                auto& cache = *input->publicationNodes;
                if (cache.nodes.size() >= cache.sweepAt) {
                    std::erase_if(cache.nodes, [](const auto& entry) { return entry.second.expired(); });
                    cache.sweepAt = (std::max)(std::size_t{ 128 }, cache.nodes.size() * 2u);
                }
                cache.nodes.insert_or_assign(snapshot.Version(), node);
            }
            return node;
        };
        auto bundle = buildNode(buildNode, root);
        if (!bundle) return bundle;
        basic_telemetry::Record("SARP.RendererStatePublisher.PublicationDagNodes", nodes.size());
        return bundle;
    };
    const auto materialize = [&](const Selection& selection, bool buildBundles) {
        auto candidate = input->base ? *input->base : PublishedRendererState{};
        for (std::size_t index = 0; index < selection.size(); ++index) {
            if (!selection[index]) continue;
            const auto artifact = selection[index]->payload.Get<RendererStateFragmentArtifact>();
            auto fragment = artifact->fragment;
            fragment.publicationRoot = selection[index]->Version();
            if (buildBundles) fragment.publicationBundle = makeBundle(*selection[index]);
            candidate.Fragment(static_cast<PublishedFragmentKind>(index)) = std::move(fragment);
        }
        return candidate;
    };
    const auto monotonicSuccessor = [&](const Selection& selection) {
        if (!input->base) return true;
        for (std::size_t index = 0; index < kPublishedFragmentCount; ++index) {
            if (!selection[index]) continue;
            const auto kind = static_cast<PublishedFragmentKind>(index);
            const auto artifact = selection[index]->payload.Get<RendererStateFragmentArtifact>();
            auto successor = artifact->fragment;
            successor.publicationRoot = selection[index]->Version();
            if (!IsMonotonicFragmentSuccessor(
                input->base->Fragment(kind), successor)) return false;
        }
        return true;
    };

    std::vector<Selection> closures;
    closures.reserve(input->roots.size());
    std::string unready;
    for (const auto& root : input->roots) {
        std::vector<ArtifactVersionID> visited;
        if (!publicationReady(publicationReady, root, visited)) {
            std::vector<ArtifactVersionID> traced;
            if (unready.size() < 600) unready += FirstUnready(root, traced) + "; ";
            continue;
        }
        Selection closure;
        if (addClosure(addClosure, root, closure)) closures.push_back(std::move(closure));
    }
    std::uint64_t notMonotonic = 0, notCoherent = 0;
    const auto closureScore = [](const Selection& selection) {
        std::pair<std::size_t, std::uint64_t> result{};
        for (const auto& root : selection) {
            if (!root) continue;
            ++result.first;
            result.second += root->revision;
        }
        return result;
    };
    const auto candidateScore = [&](const Selection& selection) {
        std::size_t advancingFragments = 0;
        std::uint64_t advancement = 0;
        const auto [fragmentCount, revisionSum] = closureScore(selection);
        for (std::size_t index = 0; index < selection.size(); ++index) {
            if (!selection[index]) continue;
            const auto kind = static_cast<PublishedFragmentKind>(index);
            const auto activeRoot = input->base
                ? input->base->Fragment(kind).publicationRoot : ArtifactVersionID{};
            if (activeRoot == selection[index]->Version()) continue;
            ++advancingFragments;
            if (activeRoot.address == selection[index]->key &&
                selection[index]->revision >= activeRoot.revision) {
                advancement += selection[index]->revision - activeRoot.revision;
            } else {
                advancement += selection[index]->revision;
            }
        }
        return std::tuple{ advancingFragments, advancement, fragmentCount, revisionSum };
    };
    std::ranges::sort(closures, [&](const Selection& left, const Selection& right) {
        return closureScore(left) > closureScore(right);
    });

    Selection selected;
    std::optional<decltype(candidateScore(selected))> bestScore;
    for (std::size_t seed = 0; seed < closures.size(); ++seed) {
        auto trial = closures[seed];
        for (std::size_t index = 0; index < closures.size(); ++index) {
            if (index == seed) continue;
            auto merged = trial;
            if (merge(merged, closures[index])) trial = std::move(merged);
        }
        const auto score = candidateScore(trial);
        if (bestScore && score <= *bestScore) continue;
        if (!monotonicSuccessor(trial)) {
            ++notMonotonic;
            continue;
        }
        const auto candidate = materialize(trial, false);
        if (coherent(candidate)) {
            bestScore = score;
            selected = std::move(trial);
        } else {
            ++notCoherent;
        }
    }
    {
        auto& trace = BuildTrace();
        std::lock_guard lock(trace.mutex);
        ++trace.builds;
        trace.cancelled += bestScore ? 0u : 1u;
        trace.notMonotonic += notMonotonic;
        trace.notCoherent += notCoherent;
        trace.lastRoots = input->roots.size();
        trace.lastClosures = closures.size();
        trace.lastUnready = std::move(unready);
        trace.lastSelectedMask = 0;
        for (std::size_t index = 0; index < selected.size(); ++index) {
            if (selected[index]) trace.lastSelectedMask |= 1ull << index;
        }
    }
    if (!bestScore) return ArtifactBuildResult::Cancelled();

    auto patch = std::make_shared<PublishedStatePatch>();
    patch->sourceEpoch = input->baseEpoch;
    std::uint64_t selectedMask = 0;
    for (std::size_t index = 0; index < selected.size(); ++index) {
        if (!selected[index]) continue;
        const auto kind = static_cast<PublishedFragmentKind>(index);
        if (input->base && input->base->Fragment(kind).publicationRoot ==
            selected[index]->Version()) continue;
        const auto artifact = selected[index]->payload.Get<RendererStateFragmentArtifact>();
        auto fragment = artifact->fragment;
        fragment.publicationRoot = selected[index]->Version();
        fragment.publicationBundle = makeBundle(*selected[index]);
        for (const auto& dependency : fragment.dependencyClosure) {
            const auto dependencyRoot = dependency.payload.Get<RendererStateFragmentArtifact>();
            const auto requiredReadiness = dependency.gpuSubmissions
                ? ArtifactReadiness::UploadSubmitted : ArtifactReadiness::CpuReady;
            fragment.publicationDependencies.push_back({ dependency.Version(),
                dependencyRoot ? dependencyRoot->kind : PublishedFragmentKind::Count,
                dependencyRoot && dependencyRoot->publishRoot, requiredReadiness });
            if (kind == PublishedFragmentKind::Geometry &&
                dependency.key.kind == ArtifactKind::GeometryBufferState && dependencyRoot) {
                fragment.selectedState = dependencyRoot->fragment.payload;
            }
        }
        fragment.dependencyClosure.clear();
        patch->fragments[index] = std::move(fragment);
        selectedMask |= PublishedFragmentMask(kind);
        patch->catalogOwnerMask |= artifact->catalogOwnerMask != 0
            ? artifact->catalogOwnerMask : PublishedFragmentMask(kind);
        patch->catalogEntries.insert(patch->catalogEntries.end(),
            artifact->catalogEntries.begin(), artifact->catalogEntries.end());
        for (const auto& [key, resources] : artifact->catalogEntries) {
            PublishedResourceSelection selection;
            selection.resources = resources;
            selection.contentVersion = selected[index]->revision;
            selection.sourceArtifact = selected[index]->Version();
            selection.lifetimeHolds = artifact->fragment.resourceHolds;
            selection.publicationBundle = patch->fragments[index]->publicationBundle;
            std::vector<std::shared_ptr<const PublishedGpuBufferVersion>> versions;
            if (key.owner == PublishedFragmentKind::Materials) {
                if (const auto material = artifact->fragment.payload.Get<PublishedMaterialState>();
                    material && material->baseTable && material->baseTable->hostState)
                    versions = {material->baseTable, material->coverageTable};
            } else if (key.owner == PublishedFragmentKind::Geometry) {
                const auto geometry = patch->fragments[index]->selectedState.Get<PublishedGeometryBufferState>();
                if (geometry && !geometry->versions.empty() && geometry->versions.front()->hostState) versions = geometry->versions;
            }
            if (resources && !versions.empty()) {
                auto seeds = std::make_shared<std::vector<org::compiler::PreparedBackingState>>();
                for (const auto& resource : *resources) {
                    if (!resource) continue;
                    for (const auto& version : versions) {
                        const auto initial = version ? PreparedBackingStateOf(*version) : nullptr;
                        if (initial && initial->graphResourceID == resource->GetGlobalResourceID()) {
                            seeds->push_back(*initial); break;
                        }
                    }
                }
                if (!seeds->empty()) selection.initialStates = std::move(seeds);
            }
            if (selection.publicationBundle) {
                selection.gpuSubmissions = selection.publicationBundle->gpuSubmissions;
            }
            patch->catalogSelections.emplace_back(key, std::move(selection));
        }
    }
    // Only unchanged fragments whose exact closure mentions a replaced slot
    // constrain rebasing. Completely independent fragments may advance while
    // this manifest is being built.
    if (input->base) {
        for (std::size_t index = 0; index < kPublishedFragmentCount; ++index) {
            const auto kind = static_cast<PublishedFragmentKind>(index);
            if ((selectedMask & PublishedFragmentMask(kind)) != 0) continue;
            const auto& fragment = input->base->Fragment(kind);
            const bool observesReplacement = std::ranges::any_of(
                fragment.dependencyClosure, [&](const ArtifactSnapshot& dependency) {
                    const auto root = dependency.payload.Get<RendererStateFragmentArtifact>();
                    return root && root->publishRoot &&
                        (selectedMask & PublishedFragmentMask(root->kind)) != 0;
                }) || std::ranges::any_of(fragment.publicationDependencies,
                    [&](const PublishedDependencyRef& dependency) {
                        return dependency.publishRoot &&
                            (selectedMask & PublishedFragmentMask(dependency.fragmentKind)) != 0;
                    });
            if (observesReplacement) {
                patch->preconditions.push_back({ kind, fragment.publicationRoot });
            }
        }
    }
    auto manifest = std::make_shared<FrameManifestPayload>();
    manifest->baseEpoch = input->baseEpoch;
    // Publish the fragment patch, not the state materialized against the base
    // captured when this worker build started.  Streaming continuously advances
    // independent fragment slots; a whole-state candidate therefore becomes
    // stale before Renderer::Update can commit it and strands otherwise-ready
    // roots at GpuReady.  The patch carries the exact preconditions needed by
    // fragments that observe a replaced slot and can safely rebase across
    // unrelated publication epochs in RendererStatePublisher::Commit.
    manifest->patch = std::move(patch);
    return ArtifactBuildResult::Ready(ArtifactPayload::Make<FrameManifestPayload>(std::move(manifest)));
}

void RendererStateRequestService::Stop() {
    if (!m_accepting.exchange(false, std::memory_order_acq_rel)) return;
    if (m_manifestScope.Valid()) m_manifestScope.CancelAndWait();
    std::lock_guard lock(m_mutex);
    m_manifestInFlight = false;
    m_manifestInFlightRevision = 0;
    for (auto& roots : m_roots) roots.clear();
}

} // namespace br::render
