#pragma once

// Counting who uses a root (a registered static template and its CLod base, or a loaded asset).
//
// Whoever draws or prepares with a root holds a RootHandle. The last handle to go puts the root in the queue of the root's
// owner, which drains it on its own thread: a handle never calls into the owner and takes no lock of its own.

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

#include <tbb/concurrent_queue.h>

namespace br::render {

class RootRecord;

// The roots whose last handle went away. The owner of the roots holds it and drains it; one that is in the queue may be in use
// again by the time it is taken.
class ReturnedRoots {
public:
	[[nodiscard]] bool TryPop(std::shared_ptr<RootRecord>& root) { return m_roots.try_pop(root); }
	[[nodiscard]] bool Empty() const { return m_roots.empty(); }

private:
	friend class RootHandle;
	tbb::concurrent_queue<std::shared_ptr<RootRecord>> m_roots;
};

// One root's count. Whoever may have to use the root keeps the record, which does not keep the root.
class RootRecord {
public:
	RootRecord(std::uint64_t id, std::weak_ptr<ReturnedRoots> returned) : m_id(id), m_returned(std::move(returned)) {}

	// The owner's own name for the root.
	[[nodiscard]] std::uint64_t ID() const noexcept { return m_id; }
	[[nodiscard]] std::uint32_t Uses() const noexcept { return m_state.load(std::memory_order_acquire) & ~kLetGo; }
	[[nodiscard]] bool IsLetGo() const noexcept { return (m_state.load(std::memory_order_acquire) & kLetGo) != 0u; }

	// The owner lets go of the root: true when nobody uses it, and then nobody can any more.
	[[nodiscard]] bool TryLetGo() noexcept {
		std::uint32_t unused = 0u;
		return m_state.compare_exchange_strong(unused, kLetGo, std::memory_order_acq_rel, std::memory_order_acquire);
	}

private:
	friend class RootHandle;
	static constexpr std::uint32_t kLetGo = 0x80000000u;

	const std::uint64_t m_id;
	std::atomic<std::uint32_t> m_state{ 0u };
	// Weak: a handle may outlive the owner, and the queue holds records.
	const std::weak_ptr<ReturnedRoots> m_returned;
};

// One use of a root. Any thread may take, move and drop handles.
class RootHandle {
public:
	RootHandle() = default;
	RootHandle(RootHandle&& other) noexcept = default;
	RootHandle& operator=(RootHandle&& other) noexcept {
		if (this != &other) {
			Release();
			m_root = std::move(other.m_root);
		}
		return *this;
	}
	~RootHandle() { Release(); }

	// Empty when the root was let go: it has to be made again.
	[[nodiscard]] static RootHandle Acquire(std::shared_ptr<RootRecord> root) {
		RootHandle handle;
		if (!root) return handle;
		std::uint32_t state = root->m_state.load(std::memory_order_acquire);
		do {
			if ((state & RootRecord::kLetGo) != 0u) return handle;
		} while (!root->m_state.compare_exchange_weak(state, state + 1u, std::memory_order_acq_rel, std::memory_order_acquire));
		handle.m_root = std::move(root);
		return handle;
	}

	[[nodiscard]] explicit operator bool() const noexcept { return m_root != nullptr; }
	[[nodiscard]] const std::shared_ptr<RootRecord>& Root() const noexcept { return m_root; }

	void Release() {
		const std::shared_ptr<RootRecord> root = std::move(m_root);
		m_root.reset();
		if (!root || root->m_state.fetch_sub(1u, std::memory_order_acq_rel) != 1u) return;
		if (const auto returned = root->m_returned.lock()) returned->m_roots.push(root);
	}

private:
	std::shared_ptr<RootRecord> m_root;
};

} // namespace br::render
