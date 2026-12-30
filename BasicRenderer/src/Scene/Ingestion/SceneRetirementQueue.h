#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace br::render {

// Releases of what scene objects hold in the renderer's stores: material uses, override rows, skinning slots and palettes.
// Their owners drop them on any thread. Each release runs on the render thread, once, after the published draw set lacks the
// objects that drew with it and every frame that could still read the draw set before that has retired.
class SceneRetirementQueue {
public:
    using Release = std::function<void()>;

    // Any thread. The objects that used the resource must have left the draw set's authoring state already.
    void Retire(Release release) {
        std::scoped_lock lock(m_mutex);
        m_incoming.push_back(std::move(release));
    }

    // Render thread, once per frame. writtenDrawSet(): the draw set's authoring sequence. It is read here, after the releases
    // that came in were taken: read before, it could miss the removal that a release followed. publishedDrawSet: the sequence
    // the published draw set covers, or nullopt while none is published. completed and safeAt: the retirement clock, and the clock
    // point at which nothing superseded now is in use any more (VersionedBufferRuntime::SupersededSafeAt).
    // The caller runs what this returns.
    template <class WrittenDrawSet>
    [[nodiscard]] std::vector<Release> TakeReady(WrittenDrawSet&& writtenDrawSet, std::optional<std::uint64_t> publishedDrawSet,
        std::uint64_t completed, std::uint64_t safeAt) {
        std::vector<Release> incoming;
        {
            std::scoped_lock lock(m_mutex);
            incoming.swap(m_incoming);
        }
        if (!incoming.empty()) {
            const std::uint64_t written = writtenDrawSet();
            for (auto& release : incoming) m_waiting.push_back({ std::move(release), written, std::nullopt });
        }
        std::vector<Release> ready;
        std::size_t kept = 0;
        for (std::size_t i = 0; i < m_waiting.size(); ++i) {
            auto& entry = m_waiting[i];
            if (!entry.safeAt && (!publishedDrawSet || *publishedDrawSet >= entry.drawSet)) entry.safeAt = safeAt;
            if (entry.safeAt && *entry.safeAt <= completed) {
                ready.push_back(std::move(entry.release));
                continue;
            }
            if (kept != i) m_waiting[kept] = std::move(entry);
            ++kept;
        }
        m_waiting.resize(kept);
        return ready;
    }

    // Render thread, with the device idle: everything that still waits.
    [[nodiscard]] std::vector<Release> TakeAll() {
        std::vector<Release> all;
        all.reserve(m_waiting.size());
        for (auto& entry : m_waiting) all.push_back(std::move(entry.release));
        m_waiting.clear();
        std::scoped_lock lock(m_mutex);
        for (auto& release : m_incoming) all.push_back(std::move(release));
        m_incoming.clear();
        return all;
    }

private:
    struct Entry {
        Release release;
        std::uint64_t drawSet = 0;
        std::optional<std::uint64_t> safeAt;
    };
    std::mutex m_mutex;
    std::vector<Release> m_incoming; // m_mutex
    std::vector<Entry> m_waiting;    // render thread
};

} // namespace br::render
