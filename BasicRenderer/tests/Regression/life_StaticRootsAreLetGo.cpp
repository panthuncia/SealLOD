// Root handles of the static import (docs/clod-unified-parts-plan.md, stage 8a): a root in use is never let go of, one that
// nobody uses always is, and nothing is left at the end. CPU only.
//
// Cells come and go on several threads like static groups do: they look a template up in a snapshot that may be old, wait for it
// when it is not there, hold it while they are published, share it through a cached binding, and drop it later. One owner thread
// makes the templates, publishes the snapshots and lets go of what stayed unused. The model beside it is a plain count of users
// per root, taken after the handle and given back before it.
//
// Each template names a row, and rows are used again. One thread renders: it publishes the draw set now and then, its frames name
// the rows of the set that was published when they began, and they end a few frames later. A row goes back through the
// renderer's own queue (SceneRetirementQueue); a frame that finds another template in a row it names is a failure. The grace
// period has no part in that, so the cells run without one too.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <BasicRenderer/StaticImport/Advanced/StaticRootUses.h>
#include <BasicRenderer/Streaming/RootHandle.h>

#include "Scene/Ingestion/SceneRetirementQueue.h"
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

// Rows that templates take and give back. The last one given back is taken first.
class Rows {
public:
	std::uint32_t Take(std::uint64_t serial) {
		std::scoped_lock lock(m_mutex);
		if (m_free.empty()) {
			m_free.push_back(static_cast<std::uint32_t>(m_holders.size()));
			m_holders.push_back(0u);
		} else {
			++m_reused;
		}
		const auto row = m_free.back();
		m_free.pop_back();
		m_holders[row] = serial;
		return row;
	}
	void Give(std::uint32_t row) {
		std::scoped_lock lock(m_mutex);
		Check(m_holders[row] != 0u, "a row is given back once");
		m_holders[row] = 0u;
		m_free.push_back(row);
	}
	bool Holds(std::uint32_t row, std::uint64_t serial) const {
		std::scoped_lock lock(m_mutex);
		return m_holders[row] == serial;
	}
	std::size_t Taken() const { return m_holders.size() - m_free.size(); }
	std::uint64_t Reused() const { return m_reused; }

private:
	mutable std::mutex m_mutex;
	std::vector<std::uint64_t> m_holders;
	std::vector<std::uint32_t> m_free;
	std::atomic<std::uint64_t> m_reused{ 0 };
};

// One made template: what a root names.
struct Template {
	std::shared_ptr<RootRecord> root;
	std::uint64_t serial = 0;
	std::uint32_t row = 0;
	std::atomic<int> users{ 0 };
	std::atomic<bool> gone{ false };
};
using Snapshot = std::unordered_map<std::uint32_t, std::shared_ptr<Template>>;

// The draw set and the frames that draw it.
class Renderer {
public:
	explicit Renderer(const Rows& rows) : m_rows(rows) {}

	// Any thread: the authoring state.
	void Add(const Template& used) {
		std::scoped_lock lock(m_mutex);
		++m_drawn[&used];
		++m_written;
	}
	void Remove(const Template& used) {
		std::scoped_lock lock(m_mutex);
		const auto found = m_drawn.find(&used);
		if (--found->second == 0) m_drawn.erase(found);
		++m_written;
	}

	// The render thread.
	void Frame(bool publish) {
		if (publish) {
			std::scoped_lock lock(m_mutex);
			auto next = std::make_shared<DrawSet>();
			for (const auto& [used, count] : m_drawn) next->push_back({ used->row, used->serial });
			m_published = std::move(next);
			m_publishedSequence = m_written;
		}
		const auto written = [this] {
			std::scoped_lock lock(m_mutex);
			return m_written;
		};
		if (m_alive.size() == kFramesInFlight) EndOldest();
		for (const auto& release : retirements->TakeReady(written, m_publishedSequence, m_ended, m_begun)) release();
		m_alive.push_back(m_published);
		++m_begun;
	}
	void Finish() {
		while (!m_alive.empty()) EndOldest();
	}

	const std::shared_ptr<SceneRetirementQueue> retirements = std::make_shared<SceneRetirementQueue>();

private:
	static constexpr std::size_t kFramesInFlight = 3u;
	using DrawSet = std::vector<std::pair<std::uint32_t, std::uint64_t>>;
	void EndOldest() {
		for (const auto& [row, serial] : *m_alive.front()) Check(m_rows.Holds(row, serial), "no row is reused while a frame names it");
		m_alive.pop_front();
		++m_ended;
	}

	const Rows& m_rows;
	std::mutex m_mutex;
	std::unordered_map<const Template*, int> m_drawn;
	std::uint64_t m_written = 0;
	std::shared_ptr<const DrawSet> m_published = std::make_shared<DrawSet>();
	std::uint64_t m_publishedSequence = 0;
	std::deque<std::shared_ptr<const DrawSet>> m_alive;
	std::uint64_t m_begun = 0, m_ended = 0;
};

class Owner {
public:
	Owner(std::chrono::microseconds grace, Rows& rows, std::weak_ptr<SceneRetirementQueue> retirements)
		: m_unused(grace), m_rows(rows), m_retirements(std::move(retirements)) {}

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
		std::shared_ptr<const Template> ripe;
		while (m_ripe->try_pop(ripe)) m_rows.Give(ripe->row);
		auto next = std::make_shared<Snapshot>(*m_snapshot);
		for (const auto& [key, hold] : requests) {
			auto& entry = (*next)[key];
			if (!entry || entry->gone.load()) {
				entry = std::make_shared<Template>();
				entry->root = std::make_shared<RootRecord>(key, m_returned);
				entry->serial = ++made;
				entry->row = m_rows.Take(entry->serial);
				m_templates.emplace(entry->root.get(), entry);
				m_unused.Note(entry->root, now);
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
			// As StaticImportCoordinator::LetGoOfTemplate does.
			if (const auto retirements = m_retirements.lock()) {
				retirements->Retire([gone = std::shared_ptr<const Template>(found->second), ripeRows = std::weak_ptr(m_ripe)] {
					if (const auto queue = ripeRows.lock()) queue->push(gone);
				});
			}
			m_templates.erase(found);
			++letGo;
		});
		std::scoped_lock lock(m_mutex);
		m_snapshot = std::move(next); // Still lists what was just let go of, as templateRefs may.
	}
	std::size_t Live() const { return m_templates.size(); }
	std::size_t Waiting() const { return m_unused.Size(); }
	void Close() {
		m_returned.reset();
		m_ripe.reset();
	}

	std::uint64_t made = 0, letGo = 0;

private:
	struct Wanted {
		std::uint32_t key;
		std::shared_ptr<StaticVariantHold> hold;
	};
	std::shared_ptr<ReturnedRoots> m_returned = std::make_shared<ReturnedRoots>();
	UnusedRoots m_unused;
	Rows& m_rows;
	const std::weak_ptr<SceneRetirementQueue> m_retirements;
	std::shared_ptr<tbb::concurrent_queue<std::shared_ptr<const Template>>> m_ripe = std::make_shared<tbb::concurrent_queue<std::shared_ptr<const Template>>>();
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
	Renderer* renderer = nullptr;
	void Admit(Renderer& draws, std::shared_ptr<const Binding> with, std::shared_ptr<const StaticRootUses> roots) {
		renderer = &draws;
		binding = std::move(with);
		uses = std::move(roots);
		for (const auto& used : binding->templates) {
			used->users.fetch_add(1);
			Check(!used->gone.load(), "an admitted cell draws with what is there");
			renderer->Add(*used);
		}
	}
	void Retire() {
		for (const auto& used : binding->templates) {
			Check(!used->gone.load(), "a template stays while a cell draws with it");
			renderer->Remove(*used);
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
bool Prepare(Pending& pending, Owner& owner, Renderer& renderer, std::vector<Cell>& cells) {
	if (const auto cached = pending.variant->binding.load()) {
		if (auto uses = cached->roots.Acquire()) {
			cells.emplace_back().Admit(renderer, cached, std::move(uses));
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
	cells.emplace_back().Admit(renderer, binding, std::move(uses));
	return true;
}

void Cells(Owner& owner, Renderer& renderer, std::vector<std::unique_ptr<Variant>>& variants, std::uint32_t seed, std::atomic<bool>& stop, std::vector<Cell>& cells) {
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
			if (!leaves && !Prepare(pending[index], owner, renderer, cells)) {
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

void RandomCells(std::uint32_t seed, std::chrono::milliseconds length, std::chrono::microseconds grace, bool closeFirst) {
	Rows rows;
	Renderer renderer(rows);
	Owner owner(grace, rows, renderer.retirements);
	std::mt19937 random(seed);
	std::vector<std::unique_ptr<Variant>> variants;
	for (std::uint32_t index = 0; index < 40u; ++index) {
		auto variant = std::make_unique<Variant>();
		for (std::uint32_t part = 0; part < 1u + random() % 4u; ++part) variant->keys.push_back(random() % 60u);
		variants.push_back(std::move(variant));
	}
	constexpr std::uint32_t kThreads = 6u;
	constexpr std::uint64_t kEnough = 50u;
	std::atomic<bool> stop{ false };
	std::vector<std::vector<Cell>> cells(kThreads);
	std::vector<std::thread> threads;
	for (std::uint32_t index = 0; index < kThreads; ++index) {
		threads.emplace_back([&, index] { Cells(owner, renderer, variants, seed * 100u + index, stop, cells[index]); });
	}
	threads.emplace_back([&] {
		std::mt19937 choice(seed * 100u + 99u);
		std::uint32_t held = 0; // frames for which nothing is published, as when a load blocks the publication
		while (!stop.load(std::memory_order_relaxed)) {
			if (held == 0u && choice() % 64u == 0u) held = choice() % 40u;
			renderer.Frame(held == 0u && choice() % 3u != 0u);
			if (held != 0u) --held;
			if (choice() % 256u == 0u) std::this_thread::sleep_for(3ms); // a hitch: longer than the grace period
			else std::this_thread::yield();
		}
	});
	const auto end = UnusedRoots::Clock::now() + length;
	// A busy machine does less in that time, so the run goes on, up to 5 s more, until it has done what is checked below.
	const auto enough = [&] { return rows.Reused() > kEnough && owner.letGo > kEnough && owner.made > kEnough; };
	for (auto now = UnusedRoots::Clock::now(); now < end || (now < end + 5s && !enough()); now = UnusedRoots::Clock::now()) owner.Tick(now);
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

	if (closeFirst) {
		// The owner goes first: the handles just end, and the renderer's queue finds nobody to give rows to.
		owner.Close();
		renderer.Finish();
		for (const auto& release : renderer.retirements->TakeAll()) release();
	}
	std::thread([&] {
		for (auto& kept : cells) for (auto& cell : kept) cell.Retire();
	}).join();
	if (!closeFirst) {
		owner.Tick(later + 3s);
		owner.Tick(later + 5s);
		Check(owner.Live() == 0u, "nothing is left at the end");
		Check(owner.made == owner.letGo, "every root that was made is let go of once");
		Check(owner.Waiting() == 0u, "no root still waits for its grace period");
		for (int frame = 0; frame < 8; ++frame) renderer.Frame(true);
		owner.Tick(later + 6s);
		Check(rows.Taken() == 0u, "every row is given back");
	}
	renderer.Finish();
	Check(rows.Reused() > kEnough, "the run used rows again");
	Check(owner.letGo > kEnough && owner.made > kEnough, "the run let go of roots and made them again");
	std::printf("seed %u, grace %lld us: made %llu, let go %llu, rows used again %llu, %zu in use at the end\n", seed,
		static_cast<long long>(grace.count()), static_cast<unsigned long long>(owner.made),
		static_cast<unsigned long long>(owner.letGo), static_cast<unsigned long long>(rows.Reused()), distinct);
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

	UnusedRoots eager(0s);
	const auto refused = std::make_shared<RootRecord>(5u, returned);
	eager.Note(refused, start);
	int tries = 0;
	auto clock = start;
	const auto refuse = [&](const std::shared_ptr<RootRecord>& again) {
		if (++tries < 10) eager.NoteRefused(again, clock);
	};
	(void)eager.TakeDue(clock, refuse);
	Check(tries == 1 && eager.NextDue() == start + UnusedRoots::kRefusedWait, "a refused root waits before it is tried again, also without a grace period");
	clock += UnusedRoots::kRefusedWait;
	(void)eager.TakeDue(clock, refuse);
	Check(tries == 2, "a refused root is tried again");

	// Another thread takes an object out of the draw set and retires what it held, just when the queue reads the sequence.
	SceneRetirementQueue queue;
	std::uint64_t written = 1u;
	int ran = 0;
	bool raced = false;
	queue.Retire([] {});
	const auto readWritten = [&] {
		const auto before = written;
		if (!std::exchange(raced, true)) {
			++written;
			queue.Retire([&] { ++ran; });
		}
		return before;
	};
	const auto frame = [&](std::uint64_t published) {
		for (const auto& release : queue.TakeReady(readWritten, published, 0u, 0u)) release();
	};
	frame(1u);
	frame(1u);
	Check(raced && ran == 0, "a release waits for the publication of its own removal");
	frame(2u);
	Check(ran == 1, "a release runs once its removal is published");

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
	Check(!hold.IsClosed(), "a hold is open at first");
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
	Check(held->Uses() == 0u && hold.IsClosed(), "a closed hold keeps nothing");
}

}

int main() {
	Rules();
	for (std::uint32_t seed = 1u; seed <= 8u; ++seed) RandomCells(seed, 1200ms, seed % 2u == 0u ? 0us : 200us, seed % 4u >= 2u && seed > 4u);
	if (g_failures.load() != 0) {
		std::printf("%d checks failed\n", g_failures.load());
		return 1;
	}
	std::puts("PASS");
	return 0;
}
