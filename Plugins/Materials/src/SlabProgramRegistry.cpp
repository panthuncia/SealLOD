#include <Materials/SlabProgramRegistry.h>

namespace materials {

	uint32_t SlabProgramRegistry::BindSlot(uint32_t slot, const SlabProgramDesc& desc, uint64_t rowsRevision) {
		std::scoped_lock lock(m_mutex);
		if (slot >= m_slotPrograms.size()) {
			m_slotPrograms.resize(static_cast<size_t>(slot) + 1u, 0u);
		}
		const uint32_t previous = m_slotPrograms[slot];
		if (desc.programTemplate == 0) {
			m_slotPrograms[slot] = 0;
			if (previous != 0) {
				ReleaseLocked(previous, rowsRevision);
			}
			return 0;
		}

		uint32_t id = 0;
		if (const auto found = m_idByHash.find(desc.topologyHash); found != m_idByHash.end()) {
			id = found->second; // live, or retiring and revived before it retired
		} else {
			if (!m_freeIds.empty()) {
				id = m_freeIds.back();
				m_freeIds.pop_back();
			} else {
				id = static_cast<uint32_t>(m_entries.size());
				m_entries.emplace_back();
			}
			Entry& entry = m_entries[id];
			entry = Entry{};
			entry.desc = desc;
			entry.live = true;
			m_idByHash.emplace(desc.topologyHash, id);
		}
		// Acquire before release: rebinding a slot to its own program never drops it to zero.
		++m_entries[id].refCount;
		++m_acquisitions;
		m_slotPrograms[slot] = id;
		if (previous != 0) {
			ReleaseLocked(previous, rowsRevision);
		}
		return id;
	}

	void SlabProgramRegistry::UnbindSlot(uint32_t slot, uint64_t rowsRevision) {
		std::scoped_lock lock(m_mutex);
		if (slot >= m_slotPrograms.size() || m_slotPrograms[slot] == 0) {
			return;
		}
		const uint32_t previous = m_slotPrograms[slot];
		m_slotPrograms[slot] = 0;
		ReleaseLocked(previous, rowsRevision);
	}

	void SlabProgramRegistry::ReleaseLocked(uint32_t id, uint64_t rowsRevision) {
		Entry& entry = m_entries[id];
		if (entry.refCount == 0) {
			return;
		}
		if (--entry.refCount == 0) {
			entry.releasedAtRevision = rowsRevision;
		}
	}

	void SlabProgramRegistry::Acknowledge(uint64_t acknowledgedRowsRevision) {
		std::scoped_lock lock(m_mutex);
		for (uint32_t id = 1; id < m_entries.size(); ++id) {
			Entry& entry = m_entries[id];
			if (entry.live && entry.refCount == 0 && entry.releasedAtRevision <= acknowledgedRowsRevision) {
				m_idByHash.erase(entry.desc.topologyHash);
				entry = Entry{};
				m_freeIds.push_back(id);
			}
		}
	}

	uint32_t SlabProgramRegistry::SlotProgram(uint32_t slot) const {
		std::scoped_lock lock(m_mutex);
		return slot < m_slotPrograms.size() ? m_slotPrograms[slot] : 0u;
	}

	bool SlabProgramRegistry::TryGetProgram(uint32_t id, SlabProgramDesc& out) const {
		std::scoped_lock lock(m_mutex);
		if (id == 0 || id >= m_entries.size() || !m_entries[id].live) {
			return false;
		}
		out = m_entries[id].desc;
		return true;
	}

	SlabProgramRegistryStats SlabProgramRegistry::Stats() const {
		std::scoped_lock lock(m_mutex);
		SlabProgramRegistryStats stats;
		for (uint32_t id = 1; id < m_entries.size(); ++id) {
			const Entry& entry = m_entries[id];
			if (!entry.live) {
				continue;
			}
			if (entry.refCount > 0) {
				++stats.live;
			} else {
				++stats.retiring;
			}
		}
		stats.freeIds = static_cast<uint32_t>(m_freeIds.size());
		stats.highWater = static_cast<uint32_t>(m_entries.size() - 1);
		stats.acquisitions = m_acquisitions;
		return stats;
	}

} // namespace materials
