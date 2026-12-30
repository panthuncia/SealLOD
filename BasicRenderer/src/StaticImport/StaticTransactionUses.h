#pragma once

// Which static transactions the state graph can forget. Every transaction has an address of its own, and the graph keeps an
// address with its payload (the groups, and through their ownership records whatever the groups hold) until it is released.

#include <bitset>
#include <cstddef>
#include <unordered_map>
#include <utility>
#include <vector>

#include <BasicRenderer/Streaming/StaticSceneArtifacts.h>

namespace br::staticimport
{
	// One thread at a time.
	class StaticTransactionUses
	{
	public:
		using Pages = std::bitset<br::render::kStaticScenePageCount>;

		// A user names `transaction`: a group that is published from it, or whoever still hands its groups out.
		void Add(const br::render::ArtifactVersionID& transaction) { ++_uses[transaction.address]; }

		// `building` are the pages with a build in flight. One of them may name the transaction and can still need it.
		void Remove(const br::render::ArtifactVersionID& transaction, const Pages& building)
		{
			const auto found = _uses.find(transaction.address);
			if (found == _uses.end() || --found->second != 0) return;
			_uses.erase(found);
			if (building.none()) _unused.push_back(transaction.address);
			else _waiting.emplace_back(transaction.address, building);
		}

		// The build that `page` had in flight ended, in whatever way.
		void PageBuildEnded(std::size_t page)
		{
			std::erase_if(_waiting, [&](auto& waiting) {
				waiting.second.reset(page);
				if (waiting.second.any()) return false;
				_unused.push_back(waiting.first);
				return true;
			});
		}

		// The transactions that nothing names any more. Each is handed out once.
		[[nodiscard]] std::vector<br::render::ArtifactKey> TakeUnused() { return std::exchange(_unused, {}); }

		[[nodiscard]] std::size_t InUse() const noexcept { return _uses.size(); }

	private:
		std::unordered_map<br::render::ArtifactKey, std::size_t, br::render::ArtifactKey::Hasher> _uses;
		std::vector<std::pair<br::render::ArtifactKey, Pages>> _waiting;
		std::vector<br::render::ArtifactKey> _unused;
	};
}
