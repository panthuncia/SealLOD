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

} // namespace materials
