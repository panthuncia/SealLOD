#pragma once

// Dynamic records (docs/material/Materials_Codegen.md §5; Materials_Cutover.md stage 3d): the per-frame (material.*) and
// per-instance (instance.*) values of one material or object, as a host stores them for the generated code's
// MaterialsHostLoadDynamicRow. A record is rows of 16 bytes:
//
//   row 0     a presence mask: bit w (word w >> 5, bit w & 31) says data word w is set
//   rows 1..  the data, in the program's layout of that slot class (slab::mg::ConstantLayout, as the constant block)
//
// A slot whose words are not set reads its default in the program, so a controller may set some of a program's values and
// leave the rest. HLSL twin: shaders/include/materialDynamicRecord.hlsli. CPU-only and free of renderer types.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "SlabCore/MaterialProgram.h"

namespace materials {

	// The data words a record can mark present (the mask row's 128 bits).
	inline constexpr uint32_t kDynamicRecordMaxWords = 128;

	// The record of `layout` with the slots that have a value (one optional per slot, in slot order; missing ones absent). Slots
	// past kDynamicRecordMaxWords and matrix slots are left absent. Values are encoded as the constant block encodes them.
	std::vector<std::array<uint32_t, 4>> PackDynamicRecord(const slab::mg::ConstantLayout& layout, std::span<const std::optional<slab::mg::Value>> values);

} // namespace materials
