#pragma once

// The closure, cover and extension kind ids (SlabKinds.h), apart from the kinds themselves so the graph (SlabGraph.h) can name a
// slab's kind without the lighting model. Stable: slabKinds.hlsli defines them as SLAB_CLOSURE_KIND_*, SLAB_COVER_KIND_* and
// the extension kinds' ids, and deferred storage writes them.

#include <array>
#include <cstdint>

namespace slab {

	// Ids 0-15 are the built-in kinds (SlabKinds.cpp); 16-31 are kinds a module registers (RegisterClosureKind,
	// RegisterExtensionKind; a registered closure kind's cover role registers its cover kind), which deferred storage names in
	// 5-bit kind fields (SlabRecord.h, layout 9).
	inline constexpr uint32_t kFirstRegisteredKindId = 16;
	inline constexpr uint32_t kLastRegisteredKindId = 31;

	enum class ClosureKind : uint32_t { Slab = 0, Fuzz = 1 };
	// A cover is the role a closure kind plays when it lies in a Layer's top (ClosureKindModel::MakeCover): the Slab kind's is
	// Dielectric (a medium closure; an opaque one is a Dielectric cover transmitting nothing), the Fuzz kind's Fuzz.
	enum class CoverKind : uint32_t { Dielectric = 0, Fuzz = 1 };
	// Per-closure extensions (Materials_Overhaul_Plan.md §11.4, Q3 (c)): a typed modulation of one closure's lobe. Glint is
	// the built-in Distribution extension.
	enum class ExtensionKind : uint32_t { Glint = 0 };
	// What an extension modulates: the specular D (mean-1 factor), the Fresnel term, or the tangent frame (OP9.5b: each has a
	// lighting dispatch, SlabKinds.h ExtensionKindModel). Interior (OP10.4) modulates nothing a light sees: it describes the medium
	// beneath its closure (absorption, scattering, phase anisotropy, thin-walled), which transmission enters (SlabKinds.h
	// SurfaceInterior); lighting skips it, and only the path tracer and the interior passes read it.
	enum class ExtensionInterface : uint8_t { Distribution = 0, Fresnel = 1, Frame = 2, Interior = 3 };

	// The materials module's own registered extension kinds (OP9.5b), registered by a host that wants them
	// (RegisterGltfExtensionKinds, SlabKinds.h): THIN_FILM, a Fresnel extension (KHR_materials_iridescence), and ANISOTROPY,
	// a Frame extension (KHR_materials_anisotropy). Their ids are reserved in the registered range: other modules' kinds take
	// other ids.
	inline constexpr uint32_t kThinFilmExtensionId = 26;
	inline constexpr uint32_t kAnisotropyExtensionId = 27;
	// F82 (OP10.2): OpenPBR's F82-tint Fresnel with Hoffman 2023's F90 and exponent (a metal's specular_color; MaterialX
	// generalized_schlick's color82 and exponent). Registered with the two above (materials::RegisterBuiltInExtensionKinds).
	inline constexpr uint32_t kF82ExtensionId = 28;
	// INTERIOR (OP10.4): the interior extension, the medium beneath a closure (ExtensionInterface::Interior). Registered with the
	// three above.
	inline constexpr uint32_t kInteriorExtensionId = 29;
	// DIFFUSE_TRANSMISSION (OP10.5): a thin-walled interior that scatters diffusely, the Slab closure's diffuse transmission (an
	// Interior extension). Registered with the four above.
	inline constexpr uint32_t kDiffuseTransmissionExtensionId = 30;
	// SUBSURFACE (OP10.6): a volumetric subsurface beneath a Slab closure, OpenPBR's subsurface_* converted to the INTERIOR record's
	// coefficients (SlabSubsurface.h) with its weight (an Interior extension). Registered with the five above. Extension ids are
	// their own space: 31 is a test closure kind's id too (TEST_VEIL), not an extension's.
	inline constexpr uint32_t kSubsurfaceExtensionId = 31;

	// SPECULAR_TRANSMISSION (OP10.9): dielectric transmission through a Slab closure's specular interface (an Interior extension):
	// weight, tint and dispersion; thick when the closure also has a volume (an INTERIOR that is not thin-walled), else thin-walled.
	// Registered with the six above. Ids 18 and 19 stay free (16 and 20-25 are example and test kinds).
	inline constexpr uint32_t kSpecularTransmissionExtensionId = 17;

	// THIN_MEDIUM (D139, pre-OP11): the materials module's thin scattering medium, a registered closure kind with its own cover role
	// (SlabThinMedium.h ThinMediumKind), both of this id. Closure ids are their own space: 16-18 are example and test closure kinds,
	// 25 and 31 test kinds. Registered by a host that wants it (materials::RegisterThinMediumKind).
	inline constexpr uint32_t kThinMediumClosureKindId = 19;

	// An extension's parameters as its node passes them to Encode: at most this many floats (two float4 per extension in a material
	// program, MATERIALS_EXTENSION_PARAMETER_VECTORS), whatever its stored size (Units()).
	inline constexpr uint32_t kExtensionParameterFloats = 8;

	// A registered kind's or extension's stored words: a closure kind's record (RecordWords() of them, 4 or 8) or an
	// extension's payload (Units() x 4 of them). Words past the declared size are zero.
	using KindWords = std::array<uint32_t, 8>;

	// A closure carries at most this many extensions (storage layout 9's extension table, the fit's byte model).
	inline constexpr uint32_t kMaxExtensionsPerClosure = 2;

	// A closure's extension kinds in order: the shape annotation the normal form, the fit and storage's size read.
	struct ExtensionKindList {
		std::array<ExtensionKind, kMaxExtensionsPerClosure> kinds{};
		uint32_t count = 0;

		bool Empty() const { return count == 0; }
		uint32_t Size() const { return count; }
		ExtensionKind operator[](uint32_t i) const { return kinds[i]; }
		const ExtensionKind* begin() const { return kinds.data(); }
		const ExtensionKind* end() const { return kinds.data() + count; }
		bool Has(ExtensionKind kind) const {
			for (uint32_t i = 0; i < count; ++i) {
				if (kinds[i] == kind) return true;
			}
			return false;
		}
		// Appends a kind the list does not hold; false when it holds it already or is full.
		bool Add(ExtensionKind kind) {
			if (Has(kind) || count >= kMaxExtensionsPerClosure) return false;
			kinds[count++] = kind;
			return true;
		}
		void PopBack() {
			if (count > 0) kinds[--count] = ExtensionKind{};
		}
		// Removes the kind at index i (later ones move down); nothing past the count.
		void RemoveAt(uint32_t i) {
			if (i >= count) return;
			for (uint32_t k = i; k + 1 < count; ++k) kinds[k] = kinds[k + 1];
			kinds[--count] = ExtensionKind{};
		}
		// The index of a kind, or count when absent.
		uint32_t IndexOf(ExtensionKind kind) const {
			for (uint32_t i = 0; i < count; ++i) {
				if (kinds[i] == kind) return i;
			}
			return count;
		}
		void Clear() { *this = {}; }
		bool operator==(const ExtensionKindList& o) const {
			if (count != o.count) return false;
			for (uint32_t i = 0; i < count; ++i) {
				if (kinds[i] != o.kinds[i]) return false;
			}
			return true;
		}
	};

	// The first list's kinds, then the second's it lacks, up to kMaxExtensionsPerClosure (the fit's merge of two closures'
	// shapes). A fit plan never merges past it: it drops the second's kinds that would not fit first (DropExtension, SlabFit.h),
	// so the merged shape and the merged values name the same survivors.
	inline ExtensionKindList UnionExtensionKinds(const ExtensionKindList& a, const ExtensionKindList& b) {
		ExtensionKindList out = a;
		for (ExtensionKind kind : b) out.Add(kind);
		return out;
	}

} // namespace slab
