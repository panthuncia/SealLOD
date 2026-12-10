#include "Materials/MaterialDynamicRecord.h"

#include <cstring>

namespace materials {

	std::vector<std::array<uint32_t, 4>> PackDynamicRecord(const slab::mg::ConstantLayout& layout, std::span<const std::optional<slab::mg::Value>> values) {
		std::vector<slab::mg::Value> all;
		all.reserve(layout.slots.size());
		for (size_t s = 0; s < layout.slots.size(); ++s) {
			const bool set = s < values.size() && values[s].has_value();
			all.push_back(set ? *values[s] : slab::mg::Value::Of(layout.slots[s].type));
		}
		const std::vector<uint8_t> block = slab::mg::EncodeConstantBlock(layout, all);
		std::vector<std::array<uint32_t, 4>> rows(1u + block.size() / 16u);
		for (size_t r = 0; r < block.size() / 16u; ++r) {
			std::memcpy(rows[1u + r].data(), block.data() + 16u * r, 16u);
		}
		for (size_t s = 0; s < layout.slots.size() && s < values.size(); ++s) {
			const slab::mg::ConstantSlot& slot = layout.slots[s];
			if (!values[s].has_value() || slot.size == 0u || slot.size > 16u) continue;
			for (uint32_t w = slot.offset / 4u; w < (slot.offset + slot.size) / 4u && w < kDynamicRecordMaxWords; ++w) {
				rows[0][w >> 5] |= 1u << (w & 31u);
			}
		}
		return rows;
	}

	std::vector<std::array<uint32_t, 4>> BuildInstanceRecordTable(std::span<const InstanceRecordKey> keys) {
		if (keys.empty()) return { { 0u, 0u, 0u, 0u } };
		uint32_t capacity = 16u;
		while (capacity < 2u * keys.size()) capacity *= 2u;
		std::vector<std::array<uint32_t, 4>> table(1u + capacity, { 0u, 0u, 0u, kInstanceRecordEmpty });
		table[0] = { capacity, 0u, 0u, 0u };
		for (const InstanceRecordKey& key : keys) {
			const uint32_t lo = static_cast<uint32_t>(key.id), hi = static_cast<uint32_t>(key.id >> 32);
			uint32_t slot = InstanceRecordHash(lo, hi, key.program) & (capacity - 1u);
			while (table[1u + slot][3] != kInstanceRecordEmpty) slot = (slot + 1u) & (capacity - 1u);
			table[1u + slot] = { lo, hi, key.program, key.firstRow };
		}
		return table;
	}

	uint32_t FindInstanceRecord(std::span<const std::array<uint32_t, 4>> table, uint64_t id, uint32_t program) {
		const uint32_t capacity = table.empty() ? 0u : table[0][0];
		if (capacity == 0u || table.size() < 1u + capacity) return kInstanceRecordEmpty;
		const uint32_t lo = static_cast<uint32_t>(id), hi = static_cast<uint32_t>(id >> 32);
		uint32_t slot = InstanceRecordHash(lo, hi, program) & (capacity - 1u);
		for (uint32_t i = 0; i < capacity; ++i, slot = (slot + 1u) & (capacity - 1u)) {
			const auto& entry = table[1u + slot];
			if (entry[3] == kInstanceRecordEmpty) return kInstanceRecordEmpty;
			if (entry[0] == lo && entry[1] == hi && entry[2] == program) return entry[3];
		}
		return kInstanceRecordEmpty;
	}

} // namespace materials
