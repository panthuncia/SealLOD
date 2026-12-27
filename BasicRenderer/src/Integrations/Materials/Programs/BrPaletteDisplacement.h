#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

// A hierarchy root's displacement bound: the largest displacement among its palette's materials, which the program table publishes in
// a row of its own (BrMaterialProgramTable::SetPaletteDisplacementRow), so culling reads one record per root whatever its palette.
namespace br::render {

	// Material rows that may displace, each with the largest scale the root places its clusters with.
	using PaletteRowScales = std::vector<std::pair<uint32_t, float>>;

	// Sorted by row, each row once with its largest scale. Scales are at least 1 (a bound also serves the parts' own spaces) and
	// rounded up to quarters, so roots with nearly the same scales share a row.
	inline PaletteRowScales CanonicalPaletteRowScales(PaletteRowScales rows) {
		for (auto& [row, scale] : rows) scale = std::ceil((std::max)(scale, 1.0f) * 4.0f) / 4.0f;
		std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first < b.first : a.second > b.second; });
		rows.erase(std::unique(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first == b.first; }), rows.end());
		return rows;
	}

	// The entry with the largest scaled bound, holding that bound; a default one (no displacement) when none of the rows is live.
	template <class Entry>
	Entry LargestDisplacement(std::span<const Entry> entries, const PaletteRowScales& rows) {
		Entry largest{};
		for (const auto& [row, scale] : rows) {
			if (row >= entries.size() || entries[row].displacementCase == 0u) continue;
			const float bound = entries[row].bound * scale;
			if (bound <= largest.bound) continue;
			largest = entries[row];
			largest.bound = bound;
		}
		return largest;
	}

} // namespace br::render
