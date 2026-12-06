#include <VSM/VsmWriter.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace vsm {

std::string Anchors::Resolve(std::string_view anchor) const
{
    if (anchor == kAnchorPrepare) return prepare;
    if (anchor == kAnchorRasterBegin) return rasterBegin;
    if (anchor == kAnchorRasterEnd) return rasterEnd;
    if (anchor == kAnchorFinalize) return finalize;
    return std::string(anchor);
}

void Anchors::AddTo(org::ModuleBindings& bindings) const
{
    bindings.anchors[std::string(kAnchorPrepare)] = prepare;
    bindings.anchors[std::string(kAnchorRasterBegin)] = rasterBegin;
    bindings.anchors[std::string(kAnchorRasterEnd)] = rasterEnd;
    bindings.anchors[std::string(kAnchorFinalize)] = finalize;
}

InvalidationQueue::InvalidationQueue(uint32_t capacity)
    : m_capacity(std::max(1u, capacity))
{
    m_pending.reserve(std::min(m_capacity, 4096u));
}

bool InvalidationQueue::Enqueue(const InvalidationBounds& bounds)
{
    if (bounds.radius < 0.0f) {
        return false;
    }
    std::scoped_lock lock(m_mutex);
    if (m_pending.size() >= m_capacity) {
        m_overflowed = true;
        ++m_overflowCount;
        return false;
    }
    m_pending.push_back(bounds);
    return true;
}

InvalidationBatch InvalidationQueue::Drain(uint32_t dynamicSkinnedClipmapCount)
{
    std::scoped_lock lock(m_mutex);
    InvalidationBatch result;
    result.invalidateAllActiveClipmaps = m_overflowed;
    result.bounds.swap(m_pending);
    m_overflowed = false;

    const uint32_t skinnedMask = dynamicSkinnedClipmapCount >= 32u
        ? 0u
        : (0xFFFFFFFFu << dynamicSkinnedClipmapCount);
    for (auto& bounds : result.bounds) {
        if (bounds.mobility == CasterMobility::SkinnedOrDeformable) {
            bounds.clipmapMask &= skinnedMask;
        }
    }
    std::erase_if(result.bounds, [](const auto& bounds) { return bounds.clipmapMask == 0u; });
    return result;
}

uint64_t InvalidationQueue::GetOverflowCount() const
{
    std::scoped_lock lock(m_mutex);
    return m_overflowCount;
}

State::State(ResolutionSource resolution)
    : m_resolution(std::move(resolution))
{}

ResolutionConfig State::Resolution() const
{
    return m_resolution ? m_resolution() : ResolutionConfig{};
}

FrameSnapshot State::Frame() const
{
    return FrameSnapshot{
        .activeClipmapCount = m_counters.activeClipmapCount.load(std::memory_order_relaxed),
        .effectiveDynamicClipmapCount = m_counters.effectiveDynamicClipmapCount.load(std::memory_order_relaxed),
        .dynamicClipmapMask = m_counters.dynamicClipmapMask.load(std::memory_order_relaxed),
        .classificationGeneration = m_counters.classificationGeneration.load(std::memory_order_relaxed),
        .oneShotInvalidationCount = m_counters.oneShotInvalidationCount.load(std::memory_order_relaxed),
        .activeLocalFaceCount = m_counters.activeLocalFaceCount.load(std::memory_order_relaxed),
    };
}

PassBuilder::PassBuilder(std::vector<org::ExternalPassDesc>& passes, std::string afterPass, std::string beforePass)
    : m_passes(passes)
    , m_lastPass(std::move(afterPass))
    , m_beforePass(std::move(beforePass))
{}

void PassBuilder::Add(org::ExternalPassDesc pass)
{
    if (pass.name.empty()) {
        throw std::invalid_argument("Virtual shadow writer pass must have a stable name");
    }
    auto insertion = org::ExternalInsertPoint::After(m_lastPass);
    if (!m_beforePass.empty()) {
        insertion.AlsoBefore(m_beforePass);
    }
    pass.At(std::move(insertion));
    m_lastPass = pass.name;
    m_passes.push_back(std::move(pass));
}

void PassBuilder::AddOrdered(std::vector<org::ExternalPassDesc> passes, std::string lastPass)
{
    for (auto& pass : passes) {
        if (pass.name.empty()) {
            throw std::invalid_argument("Virtual shadow writer pass must have a stable name");
        }
        m_passes.push_back(std::move(pass));
    }
    if (!lastPass.empty()) {
        m_lastPass = std::move(lastPass);
    }
}

const std::string& PassBuilder::LastPassName() const
{
    return m_lastPass;
}

WriterRegistry::WriterRegistry(std::shared_ptr<InvalidationQueue> invalidationQueue, std::shared_ptr<const State> state, Anchors anchors)
    : m_invalidationQueue(invalidationQueue ? std::move(invalidationQueue) : std::make_shared<InvalidationQueue>())
    , m_state(state ? std::move(state) : std::make_shared<const State>())
    , m_anchors(std::move(anchors))
{}

void WriterRegistry::Register(IWriter& writer)
{
    const std::string id(writer.Id());
    if (id.empty()) {
        throw std::invalid_argument("Virtual shadow writer ID cannot be empty");
    }
    if (!m_writerIds.emplace(id, &writer).second) {
        throw std::runtime_error("Duplicate virtual shadow writer ID: " + id);
    }
    m_writers.push_back(&writer);
    writer.OnRegistered(Registration{ m_invalidationQueue, m_state, m_anchors });
}

float WriterRegistry::RequestedDynamicRadius() const
{
    float radius = 0.0f;
    for (const auto* writer : m_writers) {
        const float requested = writer->RequestedDynamicRadius();
        if (std::isfinite(requested) && requested > radius) {
            radius = requested;
        }
    }
    return radius;
}

void WriterRegistry::GatherPreparation(const WriterContext& context, PassBuilder& builder) const
{
    for (auto* writer : m_writers) {
        writer->GatherPreparation(context, builder);
    }
}

void WriterRegistry::GatherRaster(const WriterContext& context, PassBuilder& builder) const
{
    for (auto* writer : m_writers) {
        writer->GatherRaster(context, builder);
    }
}

} // namespace vsm
