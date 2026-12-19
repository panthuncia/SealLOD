#pragma once

#include <memory>
#include <mutex>
#include <atomic>
#include <algorithm>
#include <stdexcept>

#include "Interfaces/IResourceResolver.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include "Resources/Resource.h"

class PublishedStateResourceResolver final : public org::ClonableResolver<PublishedStateResourceResolver> {
public:
    static constexpr uint32_t kQueryCapacityHint = 32;
    PublishedStateResourceResolver() = default;
    PublishedStateResourceResolver(std::shared_ptr<br::render::PublishedStateSource> source,
        br::render::PublishedResourceKey key, std::shared_ptr<org::Resource> fallback = {},
        bool publishedEnabled = true)
        : m_source(std::move(source)), m_key(key), m_exact(true),
          m_configured(true),
          m_fallback(std::make_shared<FallbackState>()),
          m_selection(std::make_shared<SelectionState>()),
          m_leaseBinding(std::make_shared<LeaseBinding>()) {
        m_fallback->resource.store(std::move(fallback), std::memory_order_release);
        m_selection->publishedEnabled.store(publishedEnabled, std::memory_order_release);
        // Exact resolvers have independently mutable fallback/selection policy.
        // Clones share this state; unrelated policies cannot share capture keys.
        m_dependencyIdentity = m_selection;
        CaptureLatestLease();
    }
    PublishedStateResourceResolver(std::shared_ptr<br::render::PublishedStateSource> source,
        br::render::PublishedResourceQuery query)
        : m_source(std::move(source)), m_query(std::move(query)),
          m_configured(true),
          m_leaseBinding(std::make_shared<LeaseBinding>()) {
		m_dependencyIdentity = m_source ? m_source->ResolverDependencyIdentity(m_query) : nullptr;
		CaptureLatestLease();
	}

    // Late binding: the graph sees only the fallback, a stand-in that never changes, so a new publication of the resource
    // is not a binding change of the passes that declare it and does not make their kept recordings stale. Shaders must
    // then read the published backing through an index the host writes into per-frame data (ResolveFrom gives the
    // frame's backing). The selection's GPU waits are still reported, so the passes still wait for its uploads. The
    // published backings are not tracked by the graph: they must be read-only for the passes. Call it before the graph
    // clones the resolver.
    void MakeLateBound() noexcept { m_lateBound = true; }
    [[nodiscard]] bool LateBound() const noexcept { return m_lateBound; }
    // Before the first publication (no published state), a declaration sees the fallback rather than no member, as
    // Resolve() does. A pass that uses the resource as a scalar (indirect arguments) needs one member when it is declared.
    // The first publication is then a membership change, as a later one is. Only for resources whose passes name their
    // views by resource name: a view token taken from the fallback has no slot once the published backing replaces it.
    // Call it before the graph clones the resolver.
    void UseFallbackBeforeFirstPublication() noexcept { m_fallbackBeforeFirstPublication = true; }

    std::vector<std::shared_ptr<org::Resource>> Resolve() const override {
        if (m_lateBound) return ResolveFallback();
        if (m_selection && !m_selection->publishedEnabled.load(std::memory_order_acquire)) {
            return ResolveFallback();
        }
        // Resolution is permitted without a preceding content-version query.
        // Bind the newest published lease here so a resolver cannot remain on
        // its bootstrap fallback merely because the graph reused its layout.
        CaptureLatestLease();
        const auto lease = BoundLease();
        const auto state = lease ? lease->state : nullptr;
        if (!state || !state->resourceCatalog) return ResolveFallback();
        if (!m_exact) return state->resourceCatalog->FindAll(m_query);
        const auto selection = state->resourceCatalog->FindSelection(m_key);
        const auto resources = selection ? selection->resources : state->resourceCatalog->Find(m_key);
        return resources && !resources->empty() ? *resources : ResolveFallback();
    }

    // The newest published lease's hint (HintFor), for a capture without a context, which binds the newest lease.
    uint64_t DeclarationVersionHint() const noexcept override {
        if (!m_configured || !m_source) return 0;
        const auto sourceSequence = m_source->LeaseSequence();
        if (const auto cached = CachedHint(sourceSequence)) return cached;
        const auto lease = m_source->LoadLease();
        return lease ? HintFor(*lease) : 0;
    }
    // The hint of the publication the context names, which CaptureDeclarationState(context) reads (D158, D159): a staged
    // recording captures with its build's lease, and a frame with the lease it took at its start. The newest lease's hint
    // there let a graph keep an older publication's capture until the next publication.
    uint64_t DeclarationVersionHint(const org::ResolverCaptureContext& context) const noexcept override {
        if (!m_configured || !m_source) return 0;
        if (!context.Is<br::render::PublishedManifestLease>()) return 0;
        const auto lease = context.Get<br::render::PublishedManifestLease>();
        if (!lease) return 0;
        if (const auto cached = CachedHint(lease->sequence)) return cached;
        return HintFor(*lease);
    }

    // A query matches a set that grows as content streams in (one draw-list buffer per workload key, say).
    // An exact selection has one member that rotates in place.
    uint32_t CapacityHint() const noexcept override { return m_exact ? 0u : kQueryCapacityHint; }

    std::shared_ptr<const org::ResolverDeclarationState> CaptureDeclarationState() const override {
        CaptureLatestLease();
        return CaptureDeclarationState(org::ResolverCaptureContext(BoundLease()));
    }

    std::shared_ptr<const org::ResolverDeclarationState> CaptureDeclarationState(
        const org::ResolverCaptureContext& context) const override {
        org::ResolverDeclarationState result;
        if (!m_configured) return std::make_shared<const org::ResolverDeclarationState>();
        if (!context.Is<br::render::PublishedManifestLease>())
            throw std::invalid_argument("Published resolver requires a manifest capture lease");
        const auto lease = context.Get<br::render::PublishedManifestLease>();
        // A null lease represents bootstrap. It must never fall through to the
        // process source: the caller selected this publication explicitly.
        const auto leaseSequence = lease ? lease->sequence : 0u;
        const bool publishedEnabled = !m_selection ||
            m_selection->publishedEnabled.load(std::memory_order_acquire);
        const auto fallbackGeneration = m_fallback
            ? m_fallback->generation.load(std::memory_order_acquire) : 0u;
        const auto selectionGeneration = m_selection
            ? m_selection->generation.load(std::memory_order_acquire) : 0u;
        if (const auto cached = m_declarationCache->value.load(std::memory_order_acquire);
            cached && cached->lease.lock() == lease && cached->leaseSequence == leaseSequence &&
            cached->fallbackGeneration == fallbackGeneration &&
            cached->selectionGeneration == selectionGeneration) {
            if (auto state = cached->state.lock()) return state;
        }
        result.dependencyIdentity = m_dependencyIdentity;
        // Declaration snapshots can outlive the frame in registry metadata.
        // They own the exact Resource objects and waits below, but must not
        // archive an entire publication's semantic consumer pins. The frame's
        // ResolverCaptureContext retains its selected manifest through CPU/GPU
        // completion independently of these declaration snapshots.
        result.tracked = true;
        std::uint64_t entryVersion = 0;
        std::vector<std::shared_ptr<org::Resource>> resources;
        std::vector<org::ExternalTimelinePoint> waits;
        if (publishedEnabled) {
            const auto state = lease ? lease->state : nullptr;
            if (state && state->resourceCatalog) {
                if (m_lateBound) {
                    // The stand-in, whatever the publication holds. Its content version stays 0.
                    resources = ResolveFallback();
                } else {
                    entryVersion = m_exact
                        ? state->resourceCatalog->ContentVersion(m_key)
                        : state->resourceCatalog->ContentVersion(m_query);
                    resources = ResolveFrom(state);
                }
                const auto appendSelection = [&](const br::render::PublishedResourceSelection& selection) {
                    for (const auto& submissions : selection.gpuSubmissions) {
                        if (!submissions) continue;
                        for (const auto& submission : submissions->submissions) {
                            const auto owner = std::static_pointer_cast<const rhi::TimelinePtr>(submission.TimelineOwner());
                            if (!owner || !*owner) continue;
                            waits.push_back({ owner->Get(), submission.TimelineValue() });
                        }
                    }
                };
                if (m_exact) {
                    if (const auto* selection = state->resourceCatalog->FindSelection(m_key)) appendSelection(*selection);
                } else {
                    for (const auto* selection : state->resourceCatalog->FindSelections(m_query))
                        if (selection) appendSelection(*selection);
                }
            } else if (m_fallbackBeforeFirstPublication) {
                resources = ResolveFallback();
            }
        } else {
            resources = ResolveFallback();
        }
        // Late bound: the stand-in also before the first publication, so the set never changes.
        if (m_lateBound) resources = ResolveFallback();
        result.contentRevision = entryVersion;

        auto mix = [](std::uint64_t& hash, std::uint64_t value) {
            hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
        };
        std::uint64_t setLow = 0x7365746964656e74ull;
        std::uint64_t setHigh = 0x7265736f75726365ull;
        for (const auto& resource : resources) {
            const auto id = resource ? resource->GetGlobalResourceID() : 0u;
            mix(setLow, id); mix(setHigh, id ^ 0x94d049bb133111ebull);
        }
        mix(setLow, resources.size());
        result.resourceSetIdentity = { setLow, setHigh };

        std::sort(waits.begin(), waits.end(), [](const auto& lhs, const auto& rhs) {
            const auto lh = lhs.timeline.GetHandle();
            const auto rh = rhs.timeline.GetHandle();
            return lh.index != rh.index ? lh.index < rh.index :
                (lh.generation != rh.generation ? lh.generation < rh.generation : lhs.value < rhs.value);
        });
        std::vector<org::ExternalTimelinePoint> normalized;
        for (const auto& wait : waits) {
            if (!normalized.empty()) {
                const auto previous = normalized.back().timeline.GetHandle();
                const auto current = wait.timeline.GetHandle();
                if (previous.index == current.index && previous.generation == current.generation) {
                    normalized.back().value = (std::max)(normalized.back().value, wait.value);
                    continue;
                }
            }
            normalized.push_back(wait);
        }
        std::uint64_t waitRevision = 0x7761697472657601ull;
        for (const auto& wait : normalized) {
            mix(waitRevision, wait.timeline.GetHandle().index);
            mix(waitRevision, wait.timeline.GetHandle().generation);
            mix(waitRevision, wait.value);
        }
        result.waitRevision = waitRevision;
        result.resources = std::make_shared<const org::ResolverResourceList>(std::move(resources));
        result.waits = std::make_shared<const std::vector<org::ExternalTimelinePoint>>(std::move(normalized));
        auto cached = std::make_shared<CachedDeclaration>();
        cached->lease = lease;
        cached->leaseSequence = leaseSequence;
        cached->fallbackGeneration = fallbackGeneration;
        cached->selectionGeneration = selectionGeneration;
        const auto captured = std::make_shared<const org::ResolverDeclarationState>(std::move(result));
        cached->state = captured;
        m_declarationCache->value.store(std::move(cached), std::memory_order_release);
        return captured;
    }

    // Returns the immutable manifest lease used by this resolver. Consumers
    // that need logical metadata alongside a capacity-classed resource must
    // read both from the same published state instead of inferring counts from
    // the backing allocation size.
    [[nodiscard]] std::shared_ptr<const br::render::PublishedRendererState> ResolvePublishedState() const {
        CaptureLatestLease();
        const auto lease = BoundLease();
        return lease ? lease->state : nullptr;
    }

    // Resolve against an explicit frame lease. Pass execution must use this
    // form when metadata and backing resources have to remain coherent for the
    // whole frame; Resolve() intentionally follows the newest process state.
    std::vector<std::shared_ptr<org::Resource>> ResolveFrom(
        const std::shared_ptr<const br::render::PublishedRendererState>& state) const {
        if (m_selection && !m_selection->publishedEnabled.load(std::memory_order_acquire)) {
            return ResolveFallback();
        }
        if (!state || !state->resourceCatalog) return ResolveFallback();
        if (!m_exact) return state->resourceCatalog->FindAll(m_query);
        const auto selection = state->resourceCatalog->FindSelection(m_key);
        const auto resources = selection ? selection->resources : state->resourceCatalog->Find(m_key);
        return resources && !resources->empty() ? *resources : ResolveFallback();
    }

    void SetPublishedEnabled(bool enabled) noexcept {
        if (!m_selection) return;
        const bool previous = m_selection->publishedEnabled.exchange(enabled, std::memory_order_acq_rel);
        if (previous != enabled) m_selection->generation.fetch_add(1, std::memory_order_acq_rel);
    }

    void ClearFallback() noexcept {
        if (!m_fallback) return;
        m_fallback->resource.store({}, std::memory_order_release);
        m_fallback->generation.fetch_add(1, std::memory_order_acq_rel);
    }

private:
    struct FallbackState {
        std::atomic<std::shared_ptr<org::Resource>> resource;
        std::atomic<std::uint64_t> generation{ 0 };
    };
    struct SelectionState {
        std::atomic<bool> publishedEnabled{ true };
        std::atomic<std::uint64_t> generation{ 0 };
    };
    struct LeaseBinding {
        std::mutex mutex;
        std::weak_ptr<const br::render::PublishedManifestLease> lease;
    };
    struct CachedDeclaration {
        std::weak_ptr<const br::render::PublishedManifestLease> lease;
        std::uint64_t leaseSequence = 0;
        std::uint64_t fallbackGeneration = 0;
        std::uint64_t selectionGeneration = 0;
        std::weak_ptr<const org::ResolverDeclarationState> state;
    };
    struct DeclarationCache {
        std::atomic<std::shared_ptr<const CachedDeclaration>> value;
    };
    // The cached hint when it was taken for this lease sequence and the generations are unchanged, else 0.
    uint64_t CachedHint(std::uint64_t leaseSequence) const noexcept {
        const auto fallbackGeneration = m_fallback ? m_fallback->generation.load(std::memory_order_acquire) : 0u;
        const auto selectionGeneration = m_selection ? m_selection->generation.load(std::memory_order_acquire) : 0u;
        return m_hintValue && m_hintLeaseSequence == leaseSequence && m_hintFallbackGeneration == fallbackGeneration
            && m_hintSelectionGeneration == selectionGeneration ? m_hintValue : 0u;
    }
    // The captured state is a function of the lease's owner shards and the fallback/selection generations. Leases advance
    // every publication, but a query only observes the owner shards it matches; those shard objects are reused while that
    // owner's selections (content versions and GPU submissions) are unchanged.
    uint64_t HintFor(const br::render::PublishedManifestLease& lease) const noexcept {
        const auto fallbackGeneration = m_fallback ? m_fallback->generation.load(std::memory_order_acquire) : 0u;
        const auto selectionGeneration = m_selection ? m_selection->generation.load(std::memory_order_acquire) : 0u;
        uint64_t hint = 0x70756273746174ull;
        auto mix = [&](uint64_t value) { hint ^= value + 0x9e3779b97f4a7c15ull + (hint << 6u) + (hint >> 2u); };
        const auto* catalog = lease.state ? lease.state->resourceCatalog.get() : nullptr;
        if (!catalog) mix(lease.sequence);
        else for (std::size_t index = 0; index < br::render::kPublishedFragmentCount; ++index) {
            if (m_exact ? static_cast<std::size_t>(m_key.owner) != index
                : (m_query.owner && static_cast<std::size_t>(*m_query.owner) != index)) continue;
            const auto& shard = catalog->ownerShards[index];
            if (shard) mix(reinterpret_cast<std::uintptr_t>(shard.get()));
            else { mix(lease.sequence); mix(index); }
        }
        mix(fallbackGeneration);
        mix(selectionGeneration);
        hint = hint ? hint : 1;
        m_hintLeaseSequence = lease.sequence;
        m_hintFallbackGeneration = fallbackGeneration;
        m_hintSelectionGeneration = selectionGeneration;
        m_hintValue = hint;
        return hint;
    }
    void CaptureLatestLease() const {
        if (!m_leaseBinding) return;
        if (!m_source) return;
        auto lease = m_source->LoadLease();
        if (!lease) lease = m_source->AcquireLease(0u);
        std::lock_guard lock(m_leaseBinding->mutex);
        const auto current = m_leaseBinding->lease.lock();
        if (!lease || (current && current->sequence >= lease->sequence)) return;
        m_leaseBinding->lease = lease;
    }
    [[nodiscard]] std::shared_ptr<const br::render::PublishedManifestLease> BoundLease() const {
        if (!m_leaseBinding) return {};
        std::lock_guard lock(m_leaseBinding->mutex);
        return m_leaseBinding->lease.lock();
    }
    std::vector<std::shared_ptr<org::Resource>> ResolveFallback() const {
        const auto fallback = m_fallback
            ? m_fallback->resource.load(std::memory_order_acquire) : nullptr;
        return fallback ? std::vector<std::shared_ptr<org::Resource>>{ fallback }
                        : std::vector<std::shared_ptr<org::Resource>>{};
    }
    std::shared_ptr<br::render::PublishedStateSource> m_source;
    br::render::PublishedResourceKey m_key;
    br::render::PublishedResourceQuery m_query;
    bool m_exact = false;
    bool m_configured = false;
    bool m_lateBound = false;
    bool m_fallbackBeforeFirstPublication = false;
    std::shared_ptr<FallbackState> m_fallback;
    std::shared_ptr<SelectionState> m_selection;
    std::shared_ptr<LeaseBinding> m_leaseBinding;
    std::shared_ptr<DeclarationCache> m_declarationCache = std::make_shared<DeclarationCache>();
	std::shared_ptr<const void> m_dependencyIdentity;
	// DeclarationVersionHint observation (owner thread).
	mutable uint64_t m_hintLeaseSequence = 0, m_hintFallbackGeneration = 0, m_hintSelectionGeneration = 0, m_hintValue = 0;
};
