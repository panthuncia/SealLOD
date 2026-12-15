#pragma once
// The compose pass's fit plans (Materials_Overhaul_Plan.md §7, OP7.5, OP7.6; Materials_Blend_Approach_Study.md R0-R3): plans as data, so
// the one compose pass (MaterialEvaluation.h Stage::Compose, materialOverlayCompose.hlsl) composes over any stored surface
// without a compile per program.
//
// The compose pass reads a pixel's stored surface (MaterialsDecodeSurface), composes an overlay source over it (MixOver or
// LayerOver) and refits the composed form with a plan for that stored shape and that source shape (PlanOverlayFit), which it
// finds in the plan table by the stored shape's key. A stored shape is what a program's high-preset fit stores, so the table
// holds, per program, the plans for its stored shape under each operator. A composed form within the high budget needs no
// plan: a pixel whose shape has none composes only when the composed form is within it (the pass checks; Stage::ComposeForm).
//
// The key of a stored surface, from its encoding (storage layout 8, Materials_Storage_Layout.md) and decoding:
//   shape: the record's word 0 (its tree code and closure kinds); a simple pixel has no key (it never needs a plan)
//   flags: closures (3 bits) | extra bases << 3 (2 bits) | operator << 5 | per closure i < 4, 4 bits at 6 + 4 i: medium | glint << 1
//          | basis label << 2, where a closure's basis label is the rank of its normal among the surface's distinct normals in
//          closure order (so labels are canonical, as the GPU decoder sees them)
//   table: the record's extension table word (§5.6: each extension's closure and kind, in storage order), 0 for a record
//          without one; so a surface with registered extensions or two on a closure has its own plans (W81)
//
// The table (Materials::Programs::ComposePlans, a uint buffer):
//   word 0 entries, 1-3 the high budget (closures, covers, record bytes), then 5 words per entry (shape, flags, source,
//   first op | op count << 16, table), then the op words (kind | first << 8 | second << 16, surfaceFit.hlsli MATERIALS_FIT_OP).
// Sources: each overlay source under its id (OverlaySourceId; ProgramRuntime::SetComposeSources, OP7.6); id 0 is no source
// (kComposeSourceNone; OP7.5's screen overlay, deleted in OP7.6, had it).

#include <cstdint>
#include <span>
#include <vector>

#include "SlabCore/MaterialProgram.h"
#include "SlabCore/SlabRecord.h"

namespace materials {

	inline constexpr uint32_t kComposeSourceNone = 0u;
	inline constexpr uint32_t kComposeTableHeaderWords = 4u;
	inline constexpr uint32_t kComposeEntryWords = 5u;
	// The Mix nodes a plan may append (Sink): the compose pass's form holds this many (MATERIALS_COMPOSE_MAX_SINKS).
	inline constexpr uint32_t kComposeMaxSinks = 3u;

	struct ComposeKey {
		uint32_t shape = 0;
		uint32_t flags = 0;
		uint32_t table = 0;
		bool operator==(const ComposeKey &) const = default;
	};

	struct ComposePlan {
		ComposeKey key;
		uint32_t source = kComposeSourceNone;
		std::vector<uint32_t> ops;
		bool operator==(const ComposePlan &) const = default;
	};

	// The key of an encoded surface under `op` (0 MixOver, 1 LayerOver), with its decoding; none for a simple pixel.
	bool ComposeKeyOf(const slab::EncodedSurface &encoded, const slab::RecordSurface &decoded, uint32_t op, ComposeKey &key);

	// The plans for a fitted program's stored surface (its high preset) with `sourceShape` composed over it under each operator,
	// those within the high budget and kComposeMaxSinks. None for a program whose pixels are simple or that has no fit.
	std::vector<ComposePlan> ProgramComposePlans(const slab::mg::Program &program, uint32_t source, const slab::NormalForm &sourceShape);

	// The table image, entries deduplicated by (key, source) in the order given.
	std::vector<uint32_t> ComposePlanTable(std::span<const ComposePlan> plans, const slab::FitBudget &budget);

} // namespace materials
