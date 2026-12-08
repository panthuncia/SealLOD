#pragma once

// The closure, cover and distribution-variant kind ids (SlabKinds.h), apart from the kinds themselves so the graph (SlabGraph.h) can name a
// slab's kind without the lighting model. Stable: slabKinds.hlsli defines them as SLAB_CLOSURE_KIND_* and
// SLAB_COVER_KIND_*, and deferred storage writes them.

#include <cstdint>

namespace slab {

	// Ids 0-15 are the built-in kinds (SlabKinds.cpp); 16-31 are kinds a module registers (RegisterClosureKind and the others,
	// P5b.5), which deferred storage names in the header's 5-bit extension field (SlabStorage.h, layout 6).
	inline constexpr uint32_t kFirstRegisteredKindId = 16;
	inline constexpr uint32_t kLastRegisteredKindId = 31;

	enum class ClosureKind : uint32_t { Slab = 0, Fuzz = 1 };
	enum class CoverKind : uint32_t { Dielectric = 0, Fuzz = 1 };
	// Distribution variants: a modulation of a closure's specular D (SLAB_VARIANT_KIND_*).
	enum class VariantKind : uint32_t { Glint = 0 };

} // namespace slab
