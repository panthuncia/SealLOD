#pragma once

// Slab programs shared by material instances (docs/material/Slab_Implementation_Plan.md P3.2). A program is identified by
// its slab::TopologyHash: two materials whose lowered graphs differ only in constants and texture bindings share one.
// Instances are the material slots whose journaled slab row names the program; MaterialManager::JournalMaterialRow binds
// and unbinds them. A program no slot names is retired only once the material publication that stopped naming it has been
// acknowledged (the point buffer-family retirement uses), so a frame still reading an older table never sees its id
// reassigned. Thread-safe: rows are journaled on the acceptance domain and, for reservations, under the registry lock.
//
// CPU-only and free of renderer types, so SlabProgramRegistryTests drives it without a device (P3.4).

#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace materials {

	struct SlabProgramDesc {
		uint64_t topologyHash = 0;
		uint32_t programTemplate = 0;
		uint32_t tier = 0;
		uint32_t closureCount = 0;
	};

	struct SlabProgramRegistryStats {
		uint32_t live = 0;         // programs some slot names
		uint32_t retiring = 0;     // named by no slot, waiting for acknowledgement
		uint32_t freeIds = 0;      // retired ids ready for reuse
		uint32_t highWater = 0;    // largest id handed out
		uint64_t acquisitions = 0; // slot bindings over the registry's life
	};

	class SlabProgramRegistry {
	public:
		// Binds `slot` to the program described by `desc` (interning it), replacing whatever program the slot named.
		// rowsRevision is the material rows revision of the journal write that makes the change visible. Returns the id
		// (>= 1). A desc with programTemplate 0 is the legacy backend: the slot is unbound and 0 returned.
		uint32_t BindSlot(uint32_t slot, const SlabProgramDesc& desc, uint64_t rowsRevision);
		// Unbinds the slot (its row was retired or became legacy).
		void UnbindSlot(uint32_t slot, uint64_t rowsRevision);
		// The published material state at this rows revision is acknowledged: programs released at or before it retire.
		void Acknowledge(uint64_t acknowledgedRowsRevision);

		uint32_t SlotProgram(uint32_t slot) const;
		bool TryGetProgram(uint32_t id, SlabProgramDesc& out) const;
		SlabProgramRegistryStats Stats() const;

	private:
		struct Entry {
			SlabProgramDesc desc;
			uint32_t refCount = 0;
			uint64_t releasedAtRevision = 0; // set when refCount drops to 0
			bool live = false;               // an id in use (not on the free list)
		};
		void ReleaseLocked(uint32_t id, uint64_t rowsRevision);

		mutable std::mutex m_mutex;
		std::vector<Entry> m_entries{ Entry{} }; // index = id; id 0 is reserved for "legacy"
		std::unordered_map<uint64_t, uint32_t> m_idByHash;
		std::vector<uint32_t> m_slotPrograms;
		std::vector<uint32_t> m_freeIds;
		uint64_t m_acquisitions = 0;
	};

} // namespace materials
