// Material binding spans (docs/material/Slab_Implementation_Plan.md P3.3): span building and role lookup. The materials here bind
// more textures than any current asset does (the six OpenPBR coat/fuzz roles plus up to 24 program textures). CPU-only.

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

}

int main() {
	struct Test { const char* name; void (*fn)(); };
	const Test tests[] = { { "BuildAndPack", TestBuildAndPack } };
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
