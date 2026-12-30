#pragma once

// The roots nobody uses, until each has been unused for the whole grace period.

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

		explicit UnusedRoots(Clock::duration grace) : _grace(grace) {}

		// `root` lost its last handle, or was made and has none yet. A later note starts its grace period again.
		void Note(std::shared_ptr<br::render::RootRecord> root, Clock::time_point now)
		{
			if (!root) return;
			const auto serial = ++_lastSerial;
			_newest.insert_or_assign(root.get(), serial);
			_waiting.push_back({ now + _grace, serial, std::move(root) });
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
		// handle notes it again. So `due` decides with RootRecord::TryLetGo, and notes what it cannot drop yet once more.
		template <class Due>
		bool TakeDue(Clock::time_point now, Due&& due)
		{
			bool any = false;
			while (!_waiting.empty() && _waiting.front().due <= now) {
				auto entry = std::move(_waiting.front());
				_waiting.pop_front();
				const auto newest = _newest.find(entry.root.get());
				if (newest == _newest.end() || newest->second != entry.serial) continue;
				_newest.erase(newest);
				if (entry.root->Uses() != 0u || entry.root->IsLetGo()) continue;
				any = true;
				due(entry.root);
			}
			return any;
		}

		// When TakeDue has something to look at.
		[[nodiscard]] std::optional<Clock::time_point> NextDue() const
		{
			return _waiting.empty() ? std::nullopt : std::optional{ _waiting.front().due };
		}

		[[nodiscard]] std::size_t Size() const noexcept { return _newest.size(); }

	private:
		struct Waiting
		{
			Clock::time_point due;
			std::uint64_t serial{ 0 };
			std::shared_ptr<br::render::RootRecord> root;
		};

		const Clock::duration _grace;
		// In order of their notes, and so of their ends.
		std::deque<Waiting> _waiting;
		std::unordered_map<const br::render::RootRecord*, std::uint64_t> _newest;
		std::uint64_t _lastSerial{ 0 };
	};
}
