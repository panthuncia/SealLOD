#pragma once

// What keeps a static group's roots in use: its templates and its asset, from the group's preparation until its retirement is
// published.

#include <atomic>
#include <memory>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

#include <BasicRenderer/Streaming/RootHandle.h>

namespace br::staticimport
{
	// The uses of one variant's roots, shared by all its groups: the roots become unused when the last group drops it.
	struct StaticRootUses
	{
		std::vector<br::render::RootHandle> roots;

		// False when the root was let go. A template without a record (made by a host that counts no uses) is always there.
		[[nodiscard]] bool Acquire(const std::shared_ptr<br::render::RootRecord>& root)
		{
			if (!root) return true;
			auto handle = br::render::RootHandle::Acquire(root);
			if (!handle) return false;
			roots.push_back(std::move(handle));
			return true;
		}
	};

	// The roots of something that is kept without using them, such as a cached variant binding.
	class StaticRootSet
	{
	public:
		// Called once, before other threads see the set. `uses` holds every root of the set.
		void Assign(const std::shared_ptr<const StaticRootUses>& uses)
		{
			_roots.clear();
			_roots.reserve(uses->roots.size());
			for (const auto& handle : uses->roots) _roots.push_back(handle.Root());
			_uses.store(uses, std::memory_order_release);
		}

		// Null when one of the roots was let go: what holds the set describes roots that are gone, and has to be made again.
		[[nodiscard]] std::shared_ptr<const StaticRootUses> Acquire() const
		{
			if (auto current = _uses.load(std::memory_order_acquire).lock()) return current;
			// Two threads may both get here; each result is a valid use.
			auto uses = std::make_shared<StaticRootUses>();
			uses->roots.reserve(_roots.size());
			for (const auto& root : _roots) {
				if (!uses->Acquire(root)) return nullptr;
			}
			_uses.store(uses, std::memory_order_release);
			return uses;
		}

	private:
		std::vector<std::shared_ptr<br::render::RootRecord>> _roots;
		mutable std::atomic<std::weak_ptr<const StaticRootUses>> _uses;
	};

	// What the pending groups of a variant, or a blocked host key, keep in use while nobody owns it yet. The coordinator closes a
	// variant's when no group is pending; builds that still run after that keep nothing through it. A host key's ends with it.
	class StaticVariantHold
	{
	public:
		// The roots a build of the variant found, in place of those of the build before. `binding` is the variant's binding, if
		// it got that far.
		void Keep(std::shared_ptr<const StaticRootUses> uses, std::shared_ptr<const void> binding = {})
		{
			std::vector<br::render::RootHandle> arrived;
			std::lock_guard lock(_mutex);
			if (_closed) return;
			_uses.swap(uses);
			_binding.swap(binding);
			_arrived.swap(arrived);
		}

		// A root that the variant waited for was made.
		void Add(br::render::RootHandle root)
		{
			std::lock_guard lock(_mutex);
			if (!_closed) _arrived.push_back(std::move(root));
		}

		// Nobody waits for the variant any more: a build that still runs for it is not needed.
		[[nodiscard]] bool IsClosed()
		{
			std::lock_guard lock(_mutex);
			return _closed;
		}

		void Close()
		{
			std::shared_ptr<const StaticRootUses> uses;
			std::shared_ptr<const void> binding;
			std::vector<br::render::RootHandle> arrived;
			std::lock_guard lock(_mutex);
			_closed = true;
			_uses.swap(uses);
			_binding.swap(binding);
			_arrived.swap(arrived);
		}

	private:
		std::mutex _mutex;
		bool _closed{ false };
		std::shared_ptr<const StaticRootUses> _uses;
		std::shared_ptr<const void> _binding;
		std::vector<br::render::RootHandle> _arrived;
	};
}
