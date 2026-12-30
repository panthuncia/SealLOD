// Root handles of the static import (docs/clod-unified-parts-plan.md, stage 8a): a root in use is never let go of, one that
// nobody uses always is, and nothing is left at the end. CPU only.
//
// Cells come and go on several threads like static groups do: they look a template up in a snapshot that may be old, wait for it
// when it is not there, hold it while they are published, share it through a cached binding, and drop it later. One owner thread
// makes the templates, publishes the snapshots and lets go of what stayed unused. The model beside it is a plain count of users
// per root, taken after the handle and given back before it.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <thread>
#include <unordered_map>
#include <vector>

#include <BasicRenderer/StaticImport/Advanced/StaticRootUses.h>
#include <BasicRenderer/Streaming/RootHandle.h>

#include "StaticImport/UnusedRoots.h"

using namespace br::render;
using namespace br::staticimport;
using namespace std::chrono_literals;

namespace {

std::atomic<int> g_failures{ 0 };

void Check(bool holds, const char* what) {
	if (holds || g_failures.fetch_add(1) >= 20) return;
	std::printf("FAILED: %s\n", what);
	std::fflush(stdout);
}

// One made template: what a root names.
struct Template {
	std::shared_ptr<RootRecord> root;
	std::atomic<int> users{ 0 };
	std::atomic<bool> gone{ false };
};
using Snapshot = std::unordered_map<std::uint32_t, std::shared_ptr<Template>>;

class Owner {
public:
	explicit Owner(std::chrono::microseconds grace) : m_unused(grace) {}

	std::shared_ptr<const Snapshot> Load() const {
		std::scoped_lock lock(m_mutex);
		return m_snapshot;
	}
	void Request(std::uint32_t key, std::shared_ptr<StaticVariantHold> hold) {
		std::scoped_lock lock(m_mutex);
		m_requests.push_back({ key, std::move(hold) });
	}
	void Tick(UnusedRoots::Clock::time_point now) {
		std::vector<Wanted> requests;
		{
			std::scoped_lock lock(m_mutex);
			requests.swap(m_requests);
		}
		auto next = std::make_shared<Snapshot>(*m_snapshot);
		for (const auto& [key, hold] : requests) {
			auto& entry = (*next)[key];
			if (!entry || entry->gone.load()) {
				entry = std::make_shared<Template>();
				entry->root = std::make_shared<RootRecord>(key, m_returned);
				m_templates.emplace(entry->root.get(), entry);
				m_unused.Note(entry->root, now);
				++made;
			}
			hold->Add(RootHandle::Acquire(entry->root));
		}
		(void)m_unused.NoteReturned(*m_returned, now);
		(void)m_unused.TakeDue(now, [&](const std::shared_ptr<RootRecord>& root) {
			if (!root->TryLetGo()) return;
			const auto found = m_templates.find(root.get());
			Check(found != m_templates.end(), "a root is let go of once");
			if (found == m_templates.end()) return;
			Check(found->second->users.load() == 0, "a root in use is not let go of");
			found->second->gone.store(true);
			m_templates.erase(found);
			++letGo;
		});
		std::scoped_lock lock(m_mutex);
		m_snapshot = std::move(next); // Still lists what was just let go of, as templateRefs may.
	}
	std::size_t Live() const { return m_templates.size(); }
	std::size_t Waiting() const { return m_unused.Size(); }
	void Close() { m_returned.reset(); }

	std::uint64_t made = 0, letGo = 0;

private:
	struct Wanted {
		std::uint32_t key;
		std::shared_ptr<StaticVariantHold> hold;
	};
	std::shared_ptr<ReturnedRoots> m_returned = std::make_shared<ReturnedRoots>();
	UnusedRoots m_unused;
	std::unordered_map<const RootRecord*, std::shared_ptr<Template>> m_templates;
	mutable std::mutex m_mutex;
	std::shared_ptr<const Snapshot> m_snapshot = std::make_shared<Snapshot>();
	std::vector<Wanted> m_requests;
};

// A variant's cached binding: it knows its templates without using them.
struct Binding {
	std::vector<std::shared_ptr<Template>> templates;
	StaticRootSet roots;
};

struct Variant {
	std::vector<std::uint32_t> keys;
	std::atomic<std::shared_ptr<const Binding>> binding;
};

// What an admitted cell draws with.
struct Cell {
	std::shared_ptr<const Binding> binding;
	std::shared_ptr<const StaticRootUses> uses;
	bool Empty() const { return !binding; }
	void Admit(std::shared_ptr<const Binding> with, std::shared_ptr<const StaticRootUses> roots) {
		binding = std::move(with);
		uses = std::move(roots);
		for (const auto& used : binding->templates) {
			used->users.fetch_add(1);
			Check(!used->gone.load(), "an admitted cell draws with what is there");
		}
	}
	void Retire() {
		for (const auto& used : binding->templates) {
			Check(!used->gone.load(), "a template stays while a cell draws with it");
			used->users.fetch_sub(1);
		}
		uses.reset();
		binding.reset();
	}
};

struct Pending {
	Variant* variant;
	std::shared_ptr<StaticVariantHold> hold;
	bool requested = false;
};

// One preparation of the pending cell: admits it, or requests what is missing.
bool Prepare(Pending& pending, Owner& owner, std::vector<Cell>& cells) {
	if (const auto cached = pending.variant->binding.load()) {
		if (auto uses = cached->roots.Acquire()) {
			cells.emplace_back().Admit(cached, std::move(uses));
			return true;
		}
	}
	const auto snapshot = owner.Load();
	auto uses = std::make_shared<StaticRootUses>();
	auto binding = std::make_shared<Binding>();
	std::vector<std::uint32_t> missing;
	for (const auto key : pending.variant->keys) {
		const auto found = snapshot->find(key);
		if (found != snapshot->end() && uses->Acquire(found->second->root)) binding->templates.push_back(found->second);
		else missing.push_back(key);
	}
	if (!missing.empty()) {
		pending.hold->Keep(uses);
		if (!pending.requested) for (const auto key : missing) owner.Request(key, pending.hold);
		pending.requested = true;
		return false;
	}
	binding->roots.Assign(uses);
	pending.hold->Keep(uses, binding);
	pending.variant->binding.store(binding);
	cells.emplace_back().Admit(binding, std::move(uses));
	return true;
}

void Cells(Owner& owner, std::vector<std::unique_ptr<Variant>>& variants, std::uint32_t seed, std::atomic<bool>& stop, std::vector<Cell>& cells) {
	std::mt19937 random(seed);
	std::vector<Pending> pending;
	while (!stop.load(std::memory_order_relaxed)) {
		const auto action = random() % 8u;
		if (action < 2u && pending.size() < 8u) {
			// Cells favour a window of variants that moves on, so that templates fall out of use and return.
			const auto window = static_cast<std::uint32_t>(std::chrono::steady_clock::now().time_since_epoch() / 3ms);
			pending.push_back({ variants[(window + random() % 6u) % variants.size()].get(), std::make_shared<StaticVariantHold>() });
		} else if (action < 5u && !pending.empty()) {
			const auto index = random() % pending.size();
			const bool leaves = random() % 16u == 0u;
			if (!leaves && !Prepare(pending[index], owner, cells)) {
				pending[index].requested = pending[index].requested && random() % 64u != 0u; // asks again now and then, as a retry does
				std::this_thread::yield();
				continue;
			}
			pending[index].hold->Close();
			pending[index] = std::move(pending.back());
			pending.pop_back();
		} else if (!cells.empty() && (action == 5u || cells.size() > 24u)) {
			const auto index = random() % cells.size();
			cells[index].Retire();
			std::swap(cells[index], cells.back());
			cells.pop_back();
		}
	}
	for (auto& waiting : pending) waiting.hold->Close();
}

void RandomCells(std::uint32_t seed, std::chrono::milliseconds length, bool closeFirst) {
	Owner owner(200us);
	std::mt19937 random(seed);
	std::vector<std::unique_ptr<Variant>> variants;
	for (std::uint32_t index = 0; index < 40u; ++index) {
		auto variant = std::make_unique<Variant>();
		for (std::uint32_t part = 0; part < 1u + random() % 4u; ++part) variant->keys.push_back(random() % 60u);
		variants.push_back(std::move(variant));
	}
	constexpr std::uint32_t kThreads = 6u;
	std::atomic<bool> stop{ false };
	std::vector<std::vector<Cell>> cells(kThreads);
	std::vector<std::thread> threads;
	for (std::uint32_t index = 0; index < kThreads; ++index) {
		threads.emplace_back([&, index] { Cells(owner, variants, seed * 100u + index, stop, cells[index]); });
	}
	const auto end = UnusedRoots::Clock::now() + length;
	while (UnusedRoots::Clock::now() < end) owner.Tick(UnusedRoots::Clock::now());
	stop.store(true);
	for (auto& thread : threads) thread.join();

	const auto later = UnusedRoots::Clock::now();
	owner.Tick(later);
	std::vector<const Template*> used;
	for (const auto& kept : cells) for (const auto& cell : kept) for (const auto& each : cell.binding->templates) used.push_back(each.get());
	std::ranges::sort(used);
	const auto distinct = static_cast<std::size_t>(std::ranges::unique(used).begin() - used.begin());
	owner.Tick(later + 1s);
	owner.Tick(later + 2s);
	Check(owner.Live() == distinct, "every root without a user is let go of, and only those");

	if (closeFirst) owner.Close(); // The owner goes first: the handles just end.
	std::thread([&] {
		for (auto& kept : cells) for (auto& cell : kept) cell.Retire();
	}).join();
	if (!closeFirst) {
		owner.Tick(later + 3s);
		owner.Tick(later + 5s);
		Check(owner.Live() == 0u, "nothing is left at the end");
		Check(owner.made == owner.letGo, "every root that was made is let go of once");
		Check(owner.Waiting() == 0u, "no root still waits for its grace period");
	}
	Check(owner.letGo > 50u && owner.made > 50u, "the run let go of roots and made them again");
	std::printf("seed %u: made %llu, let go %llu, %zu in use at the end\n", seed, static_cast<unsigned long long>(owner.made),
		static_cast<unsigned long long>(owner.letGo), distinct);
}

void Rules() {
	const auto returned = std::make_shared<ReturnedRoots>();
	const auto root = std::make_shared<RootRecord>(7u, returned);
	const auto start = UnusedRoots::Clock::time_point{} + 1h;
	UnusedRoots unused(10s);
	const auto dueAt = [&](UnusedRoots::Clock::time_point now) {
		int due = 0;
		(void)unused.NoteReturned(*returned, now);
		(void)unused.TakeDue(now, [&](const auto&) { ++due; });
		return due;
	};

	auto first = RootHandle::Acquire(root);
	auto second = RootHandle::Acquire(root);
	Check(root->Uses() == 2u, "each handle counts");
	Check(!root->TryLetGo(), "a used root cannot be let go of");
	auto moved = std::move(first);
	Check(root->Uses() == 2u && !first, "a moved handle counts once");
	moved.Release();
	moved.Release();
	Check(root->Uses() == 1u && returned->Empty(), "a second release does nothing");
	const auto other = std::make_shared<RootRecord>(6u, returned);
	second = RootHandle::Acquire(other);
	Check(root->Uses() == 0u && other->Uses() == 1u, "a handle that is assigned to gives up its root");
	Check(!returned->Empty(), "the last release returns the root");

	Check(dueAt(start) == 0 && dueAt(start + 9s) == 0, "a root rests for the grace period");
	{ const auto again = RootHandle::Acquire(root); }
	Check(dueAt(start + 9s) == 0 && dueAt(start + 11s) == 0, "a use in between starts the grace period again");
	auto late = RootHandle::Acquire(root);
	Check(dueAt(start + 30s) == 0 && !unused.NextDue(), "a root in use is not due");
	late.Release();
	Check(dueAt(start + 31s) == 0 && dueAt(start + 41s) == 1, "an unused root becomes due");
	Check(root->TryLetGo() && root->IsLetGo(), "an unused root is let go of");
	Check(!RootHandle::Acquire(root) && !root->TryLetGo(), "a root that is gone is not used again");

	StaticRootSet set;
	const auto kept = std::make_shared<RootRecord>(8u, returned);
	auto uses = std::make_shared<StaticRootUses>();
	Check(uses->Acquire(kept) && uses->Acquire(nullptr) && !uses->Acquire(root), "uses take what is there, and count nothing for a host without records");
	set.Assign(uses);
	Check(set.Acquire() == uses, "the users of a variant share its uses");
	uses.reset();
	Check(kept->Uses() == 0u, "a set does not use its roots");
	Check(set.Acquire() != nullptr, "a set uses its roots again");
	Check(kept->TryLetGo() && !set.Acquire(), "a set with a gone root is gone");

	const auto held = std::make_shared<RootRecord>(9u, returned);
	StaticVariantHold hold;
	hold.Add(RootHandle::Acquire(held));
	Check(held->Uses() == 1u, "a hold keeps what arrived");
	auto found = std::make_shared<StaticRootUses>();
	(void)found->Acquire(held);
	hold.Keep(std::move(found));
	Check(held->Uses() == 1u, "a hold keeps what the last build found");
	hold.Close();
	hold.Add(RootHandle::Acquire(held));
	auto more = std::make_shared<StaticRootUses>();
	(void)more->Acquire(held);
	hold.Keep(std::move(more));
	Check(held->Uses() == 0u, "a closed hold keeps nothing");
}

}

int main() {
	Rules();
	for (std::uint32_t seed = 1u; seed <= 6u; ++seed) RandomCells(seed, 1500ms, seed % 3u == 0u);
	if (g_failures.load() != 0) {
		std::printf("%d checks failed\n", g_failures.load());
		return 1;
	}
	std::puts("PASS");
	return 0;
}
