#include "Scene/Objects/MovedObjectRows.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace br::render {

std::span<const std::byte> MovedRows::Find(std::uint64_t row) const {
	const auto found = std::ranges::lower_bound(rows, row);
	if (found == rows.end() || *found != row) return {};
	return std::span(bytes).subspan(static_cast<std::size_t>(found - rows.begin()) * stride, stride);
}

const MovedRows* MovedObjectRows::Find(std::uint64_t variant) const {
	const auto found = std::ranges::find(kMovedRowVariants, variant);
	return found == kMovedRowVariants.end() ? nullptr : &buffers[static_cast<std::size_t>(found - kMovedRowVariants.begin())];
}

void MovedRowTracker::Allocated(std::uint64_t row, std::uint64_t sequence) {
	m_entries[row] = Entry{ .allocated = sequence };
}

void MovedRowTracker::Written(std::uint64_t row, std::span<const std::byte> bytes, std::uint64_t sequence) {
	if (bytes.size() != m_stride) throw std::invalid_argument("MovedRowTracker: a write must be one row");
	auto& entry = m_entries[row];
	entry.written = sequence;
	entry.bytes.assign(bytes.begin(), bytes.end());
}

MovedRows MovedRowTracker::Capture(std::uint64_t publishedSequence, std::uint64_t publishedRowCount) {
	MovedRows result;
	result.stride = m_stride;
	result.contentSequence = publishedSequence;
	std::vector<std::pair<std::uint64_t, const Entry*>> newer;
	for (auto it = m_entries.begin(); it != m_entries.end();) {
		const Entry& entry = it->second;
		if (publishedSequence >= (std::max)(entry.allocated, entry.written)) {
			it = m_entries.erase(it);
			continue;
		}
		if (publishedSequence >= entry.allocated && it->first < publishedRowCount) newer.emplace_back(it->first, &entry);
		++it;
	}
	std::ranges::sort(newer, {}, &std::pair<std::uint64_t, const Entry*>::first);
	result.rows.reserve(newer.size());
	result.bytes.reserve(newer.size() * m_stride);
	for (const auto& [row, entry] : newer) {
		result.rows.push_back(row);
		result.bytes.insert(result.bytes.end(), entry->bytes.begin(), entry->bytes.end());
		result.contentSequence = (std::max)(result.contentSequence, entry->written);
	}
	return result;
}

} // namespace br::render
