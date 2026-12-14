#pragma once

// Material instance data (Materials_Overhaul_Plan.md §5.2; docs/material/Materials_Codegen.md §5): what a generated program reads
// for one instance, packed on the CPU. Not wired to the renderer yet (OP4 uploads it).
//
//   - An instance row (16 bytes; HLSL MaterialsInstanceRow in materialProgram.hlsli): the program's slot in the host's program
//     table, the byte offset of the instance's constant block in the pooled constant buffer, the offset of its binding span in
//     the span pool, and flags (bits 0-23: the presence of the program's geometry streams, in GeneratedProgram::streams order;
//     bit 31: the instance renders as its proxy).
//   - The constant pool: every instance's material-constant block (slab::mg::Instance::block, the program's layout), each at a
//     16-byte boundary. Per-frame and per-instance values are the host's dynamic records, not here.
//   - The binding span pool: one entry per binding role of the program, in role order (the generated code reads
//     row.spanOffset + role). An entry is a MaterialBindingSpanEntry: the role's texture and sampler, and packedRole with the role
//     index in bits 0-7, MaterialX's "constant" address mode per axis in bits 24 (u) and 25 (v), and bit 26 when the view decodes
//     sRGB.
//
// CPU-only and free of renderer types.

#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "Materials/MaterialBindingSpans.h"
#include "SlabCore/MaterialHlsl.h"
#include "SlabCore/MaterialProgram.h"

namespace materials {

	// HLSL: MaterialsInstanceRow.
	struct MaterialInstanceRow {
		uint32_t program = 0;
		uint32_t constantOffset = 0; // bytes, a multiple of 16
		uint32_t spanOffset = 0;	 // entries
		uint32_t flags = 0;
	};
	static_assert(sizeof(MaterialInstanceRow) == 16);

	inline constexpr uint32_t kInstanceRowStreamMask = 0x00FFFFFFu; // at most 24 geometry streams per program
	inline constexpr uint32_t kInstanceRowProxy = 0x80000000u;
	inline constexpr uint32_t kSpanConstantU = 0x01000000u; // HLSL MATERIALS_SPAN_CONSTANT_U
	inline constexpr uint32_t kSpanConstantV = 0x02000000u;
	// The role's view is sRGB: the hardware decoded the texel before filtering, so the program does not decode it again (language
	// reference §2: an sRGB texture is an sRGB view). HLSL MATERIALS_SPAN_SRGB_VIEW.
	inline constexpr uint32_t kSpanSrgbView = 0x04000000u;

	// packedRole of a program role's span entry.
	inline uint32_t PackProgramSpanRole(uint32_t role, const slab::mg::RoleBinding &binding) {
		return (role & 0xFFu) | (binding.uaddressmode == "constant" ? kSpanConstantU : 0u) | (binding.vaddressmode == "constant" ? kSpanConstantV : 0u);
	}

	// The presence bits of a program's geometry streams for a mesh with the given streams (by name). Streams past bit 23 are
	// never present (the generator reports programs that read more).
	uint32_t StreamPresence(const slab::mg::GeneratedProgram &program, std::span<const std::string> meshStreams);

	// The host's descriptors for one role's texture: the SRV and sampler indices and the streaming id.
	struct ProgramTextureBinding {
		uint32_t descriptorIndex = kMaterialBindingInvalidIndex;
		uint32_t samplerIndex = kMaterialBindingInvalidIndex;
		uint32_t streamingTextureID = 0;
		bool srgbView = false; // the SRV decodes sRGB (kSpanSrgbView)
	};
	using ResolveProgramTexture = std::function<ProgramTextureBinding(uint32_t role, const slab::mg::RoleBinding &binding)>;

	// The pools and the rows. A removed row is reused by the next Add of its layout, so the pools are as large as the most rows of
	// each layout live at once.
	class MaterialInstancePool {
	  public:
		// Packs an instance of `program` (its generated source for the stream order). Returns the row index. Throws
		// std::invalid_argument when the instance is not the program's.
		uint32_t Add(uint32_t programSlot, const slab::mg::Program &program, const slab::mg::Instance &instance, const slab::mg::GeneratedProgram &source,
					 std::span<const std::string> meshStreams, const ResolveProgramTexture &resolve, bool proxy = false);
		// Repacks row `row` in place for another instance of the same program (a value or texture edit): its constant block and
		// spans keep their offsets. Throws std::invalid_argument when the row is not of `program`'s layout.
		void Replace(uint32_t row, const slab::mg::Program &program, const slab::mg::Instance &instance, const slab::mg::GeneratedProgram &source,
					 std::span<const std::string> meshStreams, const ResolveProgramTexture &resolve, bool proxy = false);

		// A new row with row `row`'s data (its constant block, spans and flags) for program slot `programSlot` (a program of the
		// same layout: a compose variant, OP7.4). Returns the new row's index.
		uint32_t Copy(uint32_t row, uint32_t programSlot);

		// Frees row `row`: a later Add of the same layout (constant block bytes and role count) takes it, packed in place. The row's
		// data stays until then; the host must no longer reference it.
		void Remove(uint32_t row);
		// Rows freed and not taken again.
		size_t FreeRows() const;

		const std::vector<MaterialInstanceRow> &Rows() const { return m_rows; }
		const std::vector<uint8_t> &Constants() const { return m_constants; } // a multiple of 16 bytes
		const std::vector<MaterialBindingSpanEntry> &Spans() const { return m_spans; }

	  private:
		std::vector<MaterialInstanceRow> m_rows;
		std::vector<uint8_t> m_constants;
		std::vector<MaterialBindingSpanEntry> m_spans;
		std::vector<uint32_t> m_blockSizes; // per row: its constant block's bytes and role count, to check a Replace
		std::vector<uint32_t> m_roleCounts;
		std::vector<uint8_t> m_free;                     // per row: freed by Remove
		std::map<uint64_t, std::vector<uint32_t>> m_freeByLayout; // (block bytes << 32 | role count) -> freed rows
	};

} // namespace materials
