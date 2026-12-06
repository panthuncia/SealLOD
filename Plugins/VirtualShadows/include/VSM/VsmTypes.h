#pragma once

// The virtual shadow map library's plain types: its limits, caster mobility, invalidations, and the configuration and frame
// state writers read (vsm::State). No graph or GPU types, so any code may include it.

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

namespace vsm {

// The sun's clipmap levels the page table has room for. A writer sizes per-clipmap arrays with it.
inline constexpr uint32_t kMaxDirectionalClipmapCount = 22u;
// The clip info flag that marks a clipmap level whose skinned and deforming casters draw into the dynamic layer.
inline constexpr uint32_t kClipmapDynamicSkinnedFlag = 0x4u;

enum class CasterMobility : uint8_t {
    Rigid,
    SkinnedOrDeformable,
};

// Whether a caster of this mobility draws into the dynamic layer of a clipmap level with these clip info flags.
inline constexpr bool UsesDynamicLayer(
    CasterMobility mobility,
    uint32_t clipmapFlags,
    uint32_t dynamicSkinnedFlag = kClipmapDynamicSkinnedFlag) noexcept
{
    return mobility == CasterMobility::SkinnedOrDeformable && (clipmapFlags & dynamicSkinnedFlag) != 0u;
}

// A world-space sphere whose cached pages must be redrawn.
struct InvalidationBounds {
    std::array<float, 3> center{};
    float radius = 0.0f;
    CasterMobility mobility = CasterMobility::Rigid;
    uint32_t clipmapMask = 0xFFFFFFFFu;
    uint32_t providerLabel = 0u;
};

struct InvalidationBatch {
    std::vector<InvalidationBounds> bounds;
    bool invalidateAllActiveClipmaps = false;
};

// Invalidations writers enqueue from any thread; the VSM drains them once a frame. On overflow the next drain invalidates
// every active clipmap instead.
class InvalidationQueue {
public:
    static constexpr uint32_t DefaultCapacity = 65536u;

    explicit InvalidationQueue(uint32_t capacity = DefaultCapacity);
    bool Enqueue(const InvalidationBounds& bounds);
    InvalidationBatch Drain(uint32_t dynamicSkinnedClipmapCount);
    uint64_t GetOverflowCount() const;

private:
    const uint32_t m_capacity;
    mutable std::mutex m_mutex;
    std::vector<InvalidationBounds> m_pending;
    bool m_overflowed = false;
    uint64_t m_overflowCount = 0u;
};

// The page table and physical atlas sizes and the sun's level-of-detail bias, as the VSM resolves them from its settings.
struct ResolutionConfig {
    uint32_t virtualResolution = 0u;
    uint32_t pageTableResolution = 0u;
    uint32_t physicalAtlasPagesWide = 0u;
    uint32_t physicalAtlasPagesHigh = 0u;
    uint32_t maxPhysicalPages = 0u;
    uint32_t maxAllocationRequests = 0u;
    float directionalLodBias = 0.0f;
};

// The sun's clipmap classification of the last frame the VSM set up.
struct FrameSnapshot {
    uint32_t activeClipmapCount = 0u;
    uint32_t effectiveDynamicClipmapCount = 0u; // levels whose skinned and deforming casters draw into the dynamic layer
    uint32_t dynamicClipmapMask = 0u;
    uint64_t classificationGeneration = 0u;     // advances when a level changes between the static and dynamic layers
    uint64_t oneShotInvalidationCount = 0u;     // levels invalidated by such changes, in total
    uint32_t activeLocalFaceCount = 0u;         // local light faces holding slices
};

// The counters behind FrameSnapshot. The VSM's setup writes them while it sets up a frame; anything may read them.
struct FrameCounters {
    std::atomic<uint32_t> activeClipmapCount{0u};
    std::atomic<uint32_t> effectiveDynamicClipmapCount{0u};
    std::atomic<uint32_t> dynamicClipmapMask{0u};
    std::atomic<uint64_t> classificationGeneration{0u};
    std::atomic<uint64_t> oneShotInvalidationCount{0u};
    std::atomic<uint32_t> activeLocalFaceCount{0u}; // local light faces holding slices this frame
};

// What a writer reads of the VSM's configuration and frame, at execution as well as at build: one per VSM, shared.
class State {
public:
    using ResolutionSource = std::function<ResolutionConfig()>;

    explicit State(ResolutionSource resolution = {});

    // The current resolution configuration: the source's answer, or a zero config without one.
    ResolutionConfig Resolution() const;
    FrameSnapshot Frame() const;

    // For the VSM: its setup publishes the frame's classification here.
    FrameCounters& Counters() noexcept { return m_counters; }
    const FrameCounters& Counters() const noexcept { return m_counters; }

    // Set by a writer after it lost a frame of feedback (CLod streaming, once a readback slot is free again); the VSM's setup
    // takes it and refreshes conservatively for one frame.
    std::atomic<bool>& FeedbackRecoveryRequest() noexcept { return m_feedbackRecoveryRequest; }

private:
    ResolutionSource m_resolution;
    FrameCounters m_counters;
    std::atomic<bool> m_feedbackRecoveryRequest{false};
};

} // namespace vsm
