#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <utility>

namespace br::render {

// Counts the renderer's frames by what the GPU has done of them. A frame is submitted once all its graphs' executions are, and finished
// once the graph host has retired every submission made until then, on every queue. The counts go on from one renderer to the next.
class FrameClock {
public:
    // Render thread, after a frame's last execution: the graph host's count of submissions.
    void NoteSubmitted(std::uint64_t submissionsMade) {
        std::scoped_lock lock(m_mutex);
        const auto frame = m_submitted.load(std::memory_order_relaxed) + 1u;
        m_running.emplace_back(frame, submissionsMade);
        m_submitted.store(frame);
        // The host reports a count once: it may have come before this call, or be that of a frame before one that submitted nothing.
        FinishRetired();
    }
    // The graph host's retired callback, on any thread.
    void NoteRetired(std::uint64_t submissions) {
        std::scoped_lock lock(m_mutex);
        m_retired = submissions;
        FinishRetired();
    }
    // The device is idle and the graph host gone: the next one counts its submissions from 0.
    void NoteIdle() {
        std::scoped_lock lock(m_mutex);
        m_running.clear();
        m_retired = 0;
        m_finished.store(m_submitted.load(std::memory_order_relaxed));
    }

    // Any thread.
    [[nodiscard]] std::uint64_t Submitted() const noexcept { return m_submitted.load(); }
    [[nodiscard]] std::uint64_t Finished() const noexcept { return m_finished.load(); }

private:
    void FinishRetired() {
        while (!m_running.empty() && m_running.front().second <= m_retired) {
            m_finished.store(m_running.front().first);
            m_running.pop_front();
        }
    }

    std::mutex m_mutex;
    std::deque<std::pair<std::uint64_t, std::uint64_t>> m_running; // m_mutex: a frame, and the submissions made with it
    std::uint64_t m_retired = 0; // m_mutex: the host's submissions
    std::atomic<std::uint64_t> m_submitted{ 0 };
    std::atomic<std::uint64_t> m_finished{ 0 };
};

// The process's: one renderer runs at a time.
inline FrameClock& RendererFrameClock() {
    static FrameClock clock;
    return clock;
}

} // namespace br::render
