// Material binding spans (docs/material/Slab_Implementation_Plan.md P3.3): span building, role lookup and the span table's
// allocator. The materials here bind more textures than any current asset does (the six OpenPBR coat/fuzz roles plus up to
// 24 program textures), so the table's lookup and churn are exercised before a real material needs them. CPU-only.

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <Materials/MaterialBindingSpans.h>

using namespace materials;

namespace {

	void Require(bool condition, const std::string& message) {
		if (!condition) throw std::runtime_error(message);
	}

	MaterialBindingSpanEntry Entry(uint32_t role, uint32_t seed) {
		MaterialBindingSpanEntry e;
		e.descriptorIndex = 1000u + seed * 37u + role;
		e.samplerIndex = 7u + (seed + role) % 5u;
		e.streamingTextureID = (seed + role) % 3u == 0u ? 0u : 500u + seed * 32u + role;
		const uint32_t channels[4] = { (role + 1u) & 3u, (role + 2u) & 3u, (role + 3u) & 3u, role & 3u };
		e.packedRole = PackMaterialBindingRole(role, role % 4u, PackMaterialBindingChannels(channels));
		return e;
	}

	// A material's roles: the given OpenPBR roles plus `additional` program roles, scattered over [8, 32).
	std::vector<MaterialBindingSpanEntry> Material(uint32_t openPbrMask, uint32_t additional, uint32_t seed, std::mt19937& rng) {
		std::vector<MaterialBindingSpanEntry> entries;
		for (uint32_t role = 0; role < kMaterialBindingRoleOpenPbrCount; ++role)
			if ((openPbrMask >> role) & 1u) entries.push_back(Entry(role, seed));
		std::vector<uint32_t> roles;
		for (uint32_t role = kMaterialBindingRoleFirstAdditional; role < kMaterialBindingRoleCount; ++role) roles.push_back(role);
		std::shuffle(roles.begin(), roles.end(), rng);
		for (uint32_t i = 0; i < additional && i < roles.size(); ++i) entries.push_back(Entry(roles[i], seed));
		std::shuffle(entries.begin(), entries.end(), rng); // the builder must sort
		return entries;
	}

	// Every role of the mask is found at its popcount index, with its own entry; no other role is.
	void CheckLookup(const MaterialBindingSpan& span, const std::vector<MaterialBindingSpanEntry>& table, uint32_t offset) {
		Require(std::is_sorted(span.entries.begin(), span.entries.end(), [](const auto& a, const auto& b) {
			return MaterialBindingEntryRole(a) < MaterialBindingEntryRole(b); }), "entries sorted by role");
		Require(static_cast<uint32_t>(std::popcount(span.roleMask)) == span.entries.size(), "mask size");
		for (uint32_t role = 0; role < kMaterialBindingRoleCount; ++role) {
			if (!MaterialBindingSpanHasRole(span.roleMask, role)) continue;
			const auto index = MaterialBindingSpanIndex(span.roleMask, role);
			Require(index < span.entries.size(), "index inside the span");
			const auto& entry = table[offset + index];
			Require(MaterialBindingEntryRole(entry) == role, "role " + std::to_string(role) + " found at its index");
			Require(entry == span.entries[index], "the table holds the span's entry");
		}
	}

	void TestBuildAndPack() {
		std::mt19937 rng(1);
		// The most complex material the mask allows: all six OpenPBR roles and all 24 program roles.
		const auto full = BuildMaterialBindingSpan(Material(0x3Fu, 24u, 3u, rng));
		Require(full.entries.size() == 30u && full.roleMask == 0xFFFFFF3Fu, "full span");
		CheckLookup(full, full.entries, 0u);
		const auto& coatWeight = full.entries[MaterialBindingSpanIndex(full.roleMask, 1u)];
		Require(MaterialBindingEntryUvSet(coatWeight) == 1u && MaterialBindingEntryChannel(coatWeight, 0) == 2u &&
			MaterialBindingEntryChannel(coatWeight, 3) == 1u, "packed uv set and channels");
		const uint32_t two[2] = { 3u, 0u };
		const uint32_t packed = PackMaterialBindingChannels(two);
		Require((packed & 3u) == 3u && ((packed >> 2u) & 3u) == 0u && ((packed >> 4u) & 3u) == 2u && ((packed >> 6u) & 3u) == 3u,
			"missing channels keep the identity");
		Require(BuildMaterialBindingSpan({}).roleMask == 0u, "empty span");

		bool threw = false;
		try { BuildMaterialBindingSpan({ Entry(9u, 0u), Entry(9u, 1u) }); } catch (const std::invalid_argument&) { threw = true; }
		Require(threw, "a role bound twice is rejected");
		threw = false;
		MaterialBindingSpanEntry bad = Entry(0u, 0u);
		bad.packedRole = PackMaterialBindingRole(40u, 0u);
		try { BuildMaterialBindingSpan({ bad }); } catch (const std::invalid_argument&) { threw = true; }
		Require(threw, "a role past the mask is rejected");
	}

	void TestAllocator() {
		MaterialBindingSpanAllocator a;
		Require(a.Allocate(0u) == 0u && a.HighWater() == 1u, "row 0 reserved; empty spans take nothing");
		const uint32_t x = a.Allocate(4u), y = a.Allocate(6u), z = a.Allocate(2u);
		Require(x == 1u && y == 5u && z == 11u && a.HighWater() == 13u, "bump allocation");
		a.Release(x, 4u, 10u);
		a.Release(y, 6u, 11u);
		Require(a.Allocate(3u) == 13u, "released rows wait for acknowledgement");
		a.Acknowledge(10u);
		Require(a.Stats().retiringEntries == 6u && a.Stats().freeEntries == 4u, "acknowledged up to the release revision only");
		a.Acknowledge(11u);
		Require(a.Stats().freeRanges == 1u && a.Stats().freeEntries == 10u, "neighbouring releases coalesce");
		Require(a.Allocate(10u) == 1u, "a coalesced range is reused whole");
		a.Release(z, 2u, 12u);
		a.Release(13u, 3u, 12u);
		a.Acknowledge(12u);
		Require(a.Allocate(8u) == 11u && a.HighWater() == 19u, "a free tail grows in place");
		const auto stats = a.Stats();
		Require(stats.liveEntries == 18u && stats.freeEntries == 0u && stats.retiringEntries == 0u, "stats");
	}

	// Many materials churn through one table from several threads: spans are allocated, written, looked up, released at
	// a revision and reused after acknowledgement. No two live spans overlap and every lookup returns its own entry.
	void TestChurn() {
		constexpr uint32_t kThreads = 8, kRounds = 4000;
		MaterialBindingSpanAllocator allocator;
		constexpr uint32_t kTableRows = 1u << 20;
		std::vector<std::atomic<uint32_t>> owner(kTableRows);
		std::vector<MaterialBindingSpanEntry> table(kTableRows);
		std::atomic<uint64_t> revision{ 1 };
		std::atomic<bool> failed{ false };
		std::string failure;
		std::mutex failureMutex;
		auto worker = [&](uint32_t thread) {
			try {
				std::mt19937 rng(100u + thread);
				struct Live { uint32_t offset; MaterialBindingSpan span; };
				std::vector<Live> live;
				for (uint32_t round = 0; round < kRounds && !failed; ++round) {
					if (!live.empty() && (rng() % 3u == 0u || live.size() > 32u)) {
						const size_t pick = rng() % live.size();
						auto& l = live[pick];
						CheckLookup(l.span, table, l.offset);
						const auto count = static_cast<uint32_t>(l.span.entries.size());
						for (uint32_t i = 0; i < count; ++i) owner[l.offset + i].store(0u);
						allocator.Release(l.offset, count, revision.fetch_add(1));
						live[pick] = std::move(live.back());
						live.pop_back();
					} else {
						const uint32_t seed = thread * kRounds + round;
						auto span = BuildMaterialBindingSpan(Material(rng() & 0x3Fu, rng() % 25u, seed, rng));
						const auto count = static_cast<uint32_t>(span.entries.size());
						const uint32_t offset = allocator.Allocate(count);
						Require(count == 0u || offset >= 1u, "spans never use row 0");
						Require(offset + count <= kTableRows, "table rows");
						for (uint32_t i = 0; i < count; ++i) {
							uint32_t expected = 0u;
							Require(owner[offset + i].compare_exchange_strong(expected, seed + 1u), "live spans overlap");
							table[offset + i] = span.entries[i];
						}
						if (count) live.push_back({ offset, std::move(span) });
					}
					if (round % 64u == 0u) allocator.Acknowledge(revision.load() - 8u);
				}
				for (auto& l : live) CheckLookup(l.span, table, l.offset);
			} catch (const std::exception& e) {
				std::scoped_lock lock(failureMutex);
				failure = e.what();
				failed = true;
			}
		};
		std::vector<std::thread> threads;
		for (uint32_t t = 0; t < kThreads; ++t) threads.emplace_back(worker, t);
		for (auto& t : threads) t.join();
		Require(!failed, failure);
		allocator.Acknowledge(revision.load());
		const auto stats = allocator.Stats();
		Require(stats.retiringEntries == 0u && stats.liveEntries + stats.freeEntries + 1u == stats.highWater,
			"every row is live, free or reserved");
		// Reuse keeps the table compact: without it the rows written would be several times the high water.
		Require(stats.highWater < 4u * 8u * 33u * 30u, "released rows are reused (high water " + std::to_string(stats.highWater) + ")");
	}
}

int main() {
	struct Test { const char* name; void (*fn)(); };
	const Test tests[] = { { "BuildAndPack", TestBuildAndPack }, { "Allocator", TestAllocator }, { "Churn", TestChurn } };
	int failures = 0;
	for (const auto& test : tests) {
		try {
			test.fn();
			std::printf("[pass] %s\n", test.name);
		} catch (const std::exception& e) {
			std::printf("[FAIL] %s: %s\n", test.name, e.what());
			++failures;
		}
	}
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
