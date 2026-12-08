#include <Materials/MaterialBindingSpans.h>

#include <algorithm>
#include <stdexcept>
#include <string>

namespace materials {

	MaterialBindingSpan BuildMaterialBindingSpan(std::vector<MaterialBindingSpanEntry> entries) {
		std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
			return MaterialBindingEntryRole(a) < MaterialBindingEntryRole(b);
		});
		MaterialBindingSpan span;
		for (const auto& entry : entries) {
			const uint32_t role = MaterialBindingEntryRole(entry);
			if (role >= kMaterialBindingRoleCount) {
				throw std::invalid_argument("material binding span: role " + std::to_string(role) + " is out of range");
			}
			if (MaterialBindingSpanHasRole(span.roleMask, role)) {
				throw std::invalid_argument("material binding span: role " + std::to_string(role) + " is bound twice");
			}
			span.roleMask |= 1u << role;
		}
		span.entries = std::move(entries);
		return span;
	}

	uint32_t MaterialBindingSpanAllocator::Allocate(uint32_t count) {
		if (count == 0u) return 0u;
		std::scoped_lock lock(m_mutex);
		m_live += count;
		for (auto it = m_free.begin(); it != m_free.end(); ++it) {
			if (it->second < count) continue;
			const uint32_t offset = it->first;
			const uint32_t remaining = it->second - count;
			m_free.erase(it);
			if (remaining) m_free.emplace(offset + count, remaining);
			return offset;
		}
		// A free range ending at the high water grows in place instead of leaving a hole.
		if (!m_free.empty()) {
			auto last = std::prev(m_free.end());
			if (last->first + last->second == m_highWater) {
				const uint32_t offset = last->first;
				m_free.erase(last);
				m_highWater = offset + count;
				return offset;
			}
		}
		const uint32_t offset = m_highWater;
		m_highWater += count;
		return offset;
	}

	void MaterialBindingSpanAllocator::Release(uint32_t offset, uint32_t count, uint64_t rowsRevision) {
		if (count == 0u || offset == 0u) return;
		std::scoped_lock lock(m_mutex);
		m_live -= count;
		m_retiring.push_back({ offset, count, rowsRevision });
	}

	void MaterialBindingSpanAllocator::Acknowledge(uint64_t acknowledgedRowsRevision) {
		std::scoped_lock lock(m_mutex);
		auto keep = std::partition(m_retiring.begin(), m_retiring.end(),
			[&](const Retiring& r) { return r.revision > acknowledgedRowsRevision; });
		for (auto it = keep; it != m_retiring.end(); ++it) FreeLocked(it->offset, it->count);
		m_retiring.erase(keep, m_retiring.end());
	}

	void MaterialBindingSpanAllocator::FreeLocked(uint32_t offset, uint32_t count) {
		auto next = m_free.lower_bound(offset);
		if (next != m_free.begin()) {
			auto prev = std::prev(next);
			if (prev->first + prev->second == offset) {
				offset = prev->first;
				count += prev->second;
				m_free.erase(prev);
			}
		}
		if (next != m_free.end() && offset + count == next->first) {
			count += next->second;
			m_free.erase(next);
		}
		m_free.emplace(offset, count);
	}

	uint32_t MaterialBindingSpanAllocator::HighWater() const {
		std::scoped_lock lock(m_mutex);
		return m_highWater;
	}

	MaterialBindingSpanAllocatorStats MaterialBindingSpanAllocator::Stats() const {
		std::scoped_lock lock(m_mutex);
		MaterialBindingSpanAllocatorStats stats;
		stats.highWater = m_highWater;
		stats.liveEntries = m_live;
		for (const auto& [offset, count] : m_free) stats.freeEntries += count;
		for (const auto& r : m_retiring) stats.retiringEntries += r.count;
		stats.freeRanges = static_cast<uint32_t>(m_free.size());
		return stats;
	}

} // namespace materials
