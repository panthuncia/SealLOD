// RunAllocator against a table of used rows: a run is free neighbours, the smallest hole that holds it, and freed rows are given out
// again before the table grows.

#include "Utilities/RunAllocator.h"

#include <algorithm>
#include <cstdio>
#include <random>
#include <vector>

int main()
{
	std::mt19937 random(1u);
	RunAllocator rows;
	std::vector<bool> used;
	std::vector<std::uint32_t> held;
	const auto fail = [](const char* what) {
		std::printf("BUG: %s\n", what);
		return 1;
	};
	// The smallest hole of at least `count` rows, the first of equals; the hole at the end of the table only if none is.
	const auto expected = [&](std::uint32_t count) {
		std::uint32_t best = UINT32_MAX, bestSize = UINT32_MAX, first = 0;
		for (std::uint32_t row = 0; row <= used.size(); ++row) {
			if (row < used.size() && !used[row]) continue;
			if (const std::uint32_t size = row - first; size >= count && size < bestSize) {
				best = first;
				bestSize = size;
			}
			if (row == used.size() && best == UINT32_MAX) best = first;
			first = row + 1u;
		}
		return best;
	};
	std::size_t most = 0;
	for (int step = 0; step < 20000; ++step) {
		const bool growing = (step / 2000) % 2 == 0;
		if (held.empty() || random() % 100u < (growing ? 45u : 20u)) {
			const std::uint32_t count = random() % 4u ? 1u : 1u + random() % 9u;
			const std::uint32_t want = expected(count);
			const std::uint32_t first = rows.Allocate(count);
			if (first != want) return fail("a run is not in the smallest hole");
			if (used.size() < first + count) used.resize(first + count);
			for (std::uint32_t row = first; row < first + count; ++row) {
				if (used[row]) return fail("a row was given out twice");
				used[row] = true;
				held.push_back(row);
			}
			most = (std::max)(most, held.size());
		}
		else {
			std::swap(held[random() % held.size()], held.back());
			rows.Free(held.back());
			used[held.back()] = false;
			held.pop_back();
		}
		if (rows.End() != used.size()) return fail("the table has another size");
		if (const std::uint32_t row = random() % (static_cast<std::uint32_t>(used.size()) + 2u); rows.IsFree(row) != (row >= used.size() || !used[row])) return fail("a row's state is wrong");
	}
	if (most < 50u) return fail("the test held too few rows to mean anything");
	const std::uint32_t row = rows.Allocate(1u);
	rows.Free(row);
	try {
		rows.Free(row);
		return fail("a row was freed twice");
	} catch (const std::logic_error&) {
	}
	std::printf("PASS\n");
	return 0;
}
