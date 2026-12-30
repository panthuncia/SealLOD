#pragma once

// The roots nobody uses, until each has been unused for the whole grace period.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>

#include <BasicRenderer/Streaming/RootHandle.h>

namespace br::staticimport
{
	// One thread at a time. The work follows the notes: a root in use, or let go, costs nothing.
	class UnusedRoots
	{
	public:
		using Clock = std::chrono::steady_clock;

		// How long a root that its owner could not drop waits at least before it is tried again, whatever the grace period is.
		static constexpr Clock::duration kRefusedWait = std::chrono::seconds(1);

		explicit UnusedRoots(Clock::duration grace) : _grace(grace) {}

		// `root` lost its last handle, or was made and has none yet. A later note starts its grace period again.
		void Note(std::shared_ptr<br::render::RootRecord> root, Clock::time_point now)
		{
			Add(_waiting, std::move(root), now + _grace);
		}

		// TakeDue handed `root` out and its owner could not drop it, for a reason that no handle tells the end of.
		void NoteRefused(std::shared_ptr<br::render::RootRecord> root, Clock::time_point now)
		{
			Add(_refused, std::move(root), now + (std::max)(_grace, kRefusedWait));
		}

		// Notes what `returned` holds. Returns whether there was anything.
		bool NoteReturned(br::render::ReturnedRoots& returned, Clock::time_point now)
		{
			bool any = false;
			std::shared_ptr<br::render::RootRecord> root;
			while (returned.TryPop(root)) {
				Note(std::move(root), now);
				any = true;
			}
			return any;
		}

		// Hands `due` each root whose grace period ended. One that is in use by then is forgotten here: dropping its last
		// handle notes it again. So `due` decides with RootRecord::TryLetGo, and gives what it cannot drop to NoteRefused.
		template <class Due>
		bool TakeDue(Clock::time_point now, Due&& due)
		{
			bool any = false;
			for (auto* waiting : { &_waiting, &_refused }) {
				while (!waiting->empty() && waiting->front().due <= now) {
					auto entry = std::move(waiting->front());
					waiting->pop_front();
					const auto newest = _newest.find(entry.root.get());
					if (newest == _newest.end() || newest->second != entry.serial) continue;
					_newest.erase(newest);
					if (entry.root->Uses() != 0u || entry.root->IsLetGo()) continue;
					any = true;
					due(entry.root);
				}
			}
			return any;
		}

		// When TakeDue has something to look at.
		[[nodiscard]] std::optional<Clock::time_point> NextDue() const
		{
			if (_waiting.empty() && _refused.empty()) return std::nullopt;
			if (_waiting.empty() || _refused.empty()) return (_waiting.empty() ? _refused : _waiting).front().due;
			return (std::min)(_waiting.front().due, _refused.front().due);
		}

		[[nodiscard]] std::size_t Size() const noexcept { return _newest.size(); }

	private:
		struct Waiting
		{
			Clock::time_point due;
			std::uint64_t serial{ 0 };
			std::shared_ptr<br::render::RootRecord> root;
		};

		void Add(std::deque<Waiting>& waiting, std::shared_ptr<br::render::RootRecord> root, Clock::time_point due)
		{
			if (!root) return;
			const auto serial = ++_lastSerial;
			_newest.insert_or_assign(root.get(), serial);
			waiting.push_back({ due, serial, std::move(root) });
		}

		const Clock::duration _grace;
		// Each in order of its notes, and so of their ends.
		std::deque<Waiting> _waiting;
		std::deque<Waiting> _refused;
		std::unordered_map<const br::render::RootRecord*, std::uint64_t> _newest;
		std::uint64_t _lastSerial{ 0 };
	};
}
