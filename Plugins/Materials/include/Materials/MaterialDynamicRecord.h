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

	// Per-instance records (instance.*) are found by (object id, program) in an open-addressed table of uint4 entries
	// (Materials_Cutover.md stage 3d2). Entry 0 is the header: (capacity, 0, 0, 0), capacity a power of two or 0. Entries
	// 1..capacity are (id low, id high, program, the record's first row), first row ~0 when empty. A lookup probes linearly from
	// InstanceRecordHash & (capacity - 1) and stops at an empty entry; the table is kept at most half full.
	// HLSL twin: MaterialsInstanceRecordHash, MaterialsFindInstanceRecord.
	inline constexpr uint32_t kInstanceRecordEmpty = 0xFFFFFFFFu;

	inline uint32_t InstanceRecordHash(uint32_t idLo, uint32_t idHi, uint32_t program) {
		uint32_t x = idLo * 0x9E3779B1u;
		x ^= idHi * 0x85EBCA77u + 0x165667B1u;
		x ^= program * 0xC2B2AE3Du;
		x ^= x >> 16;
		x *= 0x7FEB352Du;
		x ^= x >> 15;
		x *= 0x846CA68Bu;
		x ^= x >> 16;
		return x;
	}

	struct InstanceRecordKey {
		uint64_t id = 0;       // the object's stable id
		uint32_t program = 0;  // the program's slot in the host's program table
		uint32_t firstRow = 0; // the record's first row in the host's record pool
	};

	// The table of `keys` (ids and programs distinct), header included. With no keys: the header alone, capacity 0.
	std::vector<std::array<uint32_t, 4>> BuildInstanceRecordTable(std::span<const InstanceRecordKey> keys);
	// The first row of (id, program)'s record in `table`, or kInstanceRecordEmpty: the CPU twin of the HLSL lookup, for tests.
	uint32_t FindInstanceRecord(std::span<const std::array<uint32_t, 4>> table, uint64_t id, uint32_t program);

} // namespace materials
