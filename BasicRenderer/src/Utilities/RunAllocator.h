#pragma once

#include <cstdint>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

// Rows of a table given out in runs: neighbours that one reader finds from the first. Freed rows join the free runs beside them, so
// the rows of a run may be freed one by one. Not thread safe.
class RunAllocator {
public:
	// The first row of `count` neighbours: the smallest free run that holds them, else new rows at the end.
	std::uint32_t Allocate(std::uint32_t count) {
		if (count == 0u) throw std::invalid_argument("RunAllocator: a run has at least one row");
		if (const auto fit = m_bySize.lower_bound({ count, 0u }); fit != m_bySize.end()) {
			const auto [size, first] = *fit;
			Remove(first, size);
			if (size > count) Insert(first + count, size - count);
			return first;
		}
		std::uint32_t first = m_end;
		if (!m_byFirst.empty()) {
			const auto last = std::prev(m_byFirst.end());
			if (last->first + last->second == m_end) {
				first = last->first;
				Remove(last->first, last->second);
			}
		}
		if (count > UINT32_MAX - first) throw std::length_error("RunAllocator: the table is full");
		m_end = first + count;
		return first;
	}

	void Free(std::uint32_t row) {
		if (row >= m_end || IsFree(row)) throw std::logic_error("RunAllocator: a row was freed that nobody holds");
		std::uint32_t first = row;
		std::uint32_t count = 1u;
		const auto next = m_byFirst.upper_bound(row);
		if (next != m_byFirst.begin()) {
			if (const auto before = std::prev(next); before->first + before->second == row) {
				first = before->first;
				count += before->second;
			}
		}
		if (next != m_byFirst.end() && next->first == row + 1u) {
			const std::uint32_t size = next->second;
			Remove(row + 1u, size);
			count += size;
		}
		if (first != row) Remove(first, row - first);
		Insert(first, count);
	}

	[[nodiscard]] bool IsFree(std::uint32_t row) const {
		if (row >= m_end) return true;
		const auto next = m_byFirst.upper_bound(row);
		if (next == m_byFirst.begin()) return false;
		const auto run = std::prev(next);
		return row - run->first < run->second;
	}

	// One past the last row that was ever given out.
	[[nodiscard]] std::uint32_t End() const noexcept { return m_end; }

private:
	void Insert(std::uint32_t first, std::uint32_t count) {
		m_byFirst.emplace(first, count);
		m_bySize.emplace(count, first);
	}
	void Remove(std::uint32_t first, std::uint32_t count) {
		m_byFirst.erase(first);
		m_bySize.erase({ count, first });
	}

	std::map<std::uint32_t, std::uint32_t> m_byFirst; // free runs: first row, rows
	std::set<std::pair<std::uint32_t, std::uint32_t>> m_bySize; // the same as (rows, first row)
	std::uint32_t m_end = 0;
};
