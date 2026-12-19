#pragma once

// Storage layout 9 (docs/material/Materials_Storage_Layout.md, the normative text; Materials_Overhaul_Plan.md §6.2, §16
// items 7 and 17): the CPU encoder and decoder of a normal-form surface (SlabNormalForm.h) as deferred storage holds it.
//
// A covered pixel has three parts:
//   - the guide targets (V1, unchanged formats): BaseColorOpacity, NormalRoughness, SpecularAo, Emissive. They are the
//     module's projection of the surface. A simple pixel's one Slab closure is recovered from them alone.
//   - the header (R32_UInt): counts, kinds present, flags, layout version.
//   - a record in the per-frame pool, complex pixels only, found through the 4-byte offset target. Word k of the record is
//     at pool word offset + 32 k (records are stored in blocks of 32, word-major).
//
// The record is: the structure (n words for n closures: a shape word, then one word of presence fractions per split), each
// closure's payload at its kind's size (Slab 16 B, Fuzz 8 B, a registered kind 16 B + its 16 or 32-byte record), the extra
// bases (4 B each), then the closures' extensions: without the extension table one glint (16 B) per flagged closure, as
// layout 7 stored them; with it, one table word and each extension's payload at its kind's size (16 or 32 B). Covers have no
// payload: a cover is its closure's interface (Materials_Normal_Form.md §2).
//
// The doc has the bit positions, the encodings and their precision bounds. SlabRecordTests checks every bound and that a
// decoded record lights within tolerance of the form it came from.

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "SlabCore/SlabGlint.h"
#include "SlabCore/SlabMath.h"
#include "SlabCore/SlabNormalForm.h"

namespace slab {

	inline constexpr uint32_t kRecordLayoutVersion = 11;
	inline constexpr uint32_t kRecordMaxClosures = 4;   // one shape word holds at most 4 closures
	inline constexpr uint32_t kRecordMaxExtraBases = 3; // basis 0 is the guide normal; 1-3 are stored in the record
	inline constexpr uint32_t kRecordBlockRecords = 32; // records per block; bin bases are aligned to it

	// Payload sizes in words, per closure kind, and of the other record parts.
	inline constexpr uint32_t kRecordSlabWords = 4;
	inline constexpr uint32_t kRecordFuzzWords = 2;
	inline constexpr uint32_t kRecordBasisWords = 1;
	inline constexpr uint32_t kRecordGlintWords = 4;
	inline constexpr uint32_t kRecordExtensionTableWords = 1;
	inline constexpr uint32_t kRecordMaxExtensions = 4; // the table holds at most 4 entries; without it, one glint per closure

	// A closure kind's payload in words: Slab 4, Fuzz 2, a registered kind 4 + its RecordWords() (the registry's). Throws
	// std::invalid_argument for a kind storage has no payload for (an unregistered id).
	uint32_t RecordClosureWords(ClosureKind kind);
	// An extension's payload in words: 4 x its Units() (the registry's).
	uint32_t RecordExtensionWords(ExtensionKind kind);

	// --- Header ---------------------------------------------------------------------------------------------------------

	struct RecordHeader {
		uint32_t layoutVersion = kRecordLayoutVersion;
		uint32_t closureCount = 0;
		uint32_t coverCount = 0; // closures that lie in some Layer's top
		uint32_t extraBases = 0; // bases beyond basis 0 (the guide normal)
		bool simple = false;     // one Slab closure in the guide targets, no record (layout 11: SUBSURFACE's one unit)
		bool domain = false;     // a contributor's own BSDF (layout 5's meaning)
		bool overlay = false;    // composed at run time (MixOver / LayerOver); the record has the budget cap's size
		bool stateSum = false;   // some top on a chain is partially present: N4's joint state sum, not the product form
		bool slabClosure = false;
		bool fuzzClosure = false;
		bool registeredClosure = false;
		bool extensions = false;      // some closure carries an extension (bit 19; layout 7's glint bit)
		bool extensionTable = false;  // the extensions are listed in a table word (bit 23): one is not a glint, or a closure has two
		bool interior = false;        // some closure carries an Interior extension (bit 24, layout 9: the interior passes' pixels)
		bool subsurface = false;      // some closure carries a SUBSURFACE extension (bit 25, layout 10, OP10.6: the subsurface passes' pixels)
		bool dielectricCover = false; // a medium closure in a top
		bool fuzzCover = false;       // a Fuzz closure in a top
		bool opaqueCover = false;     // an opaque closure in a top
		bool written = true;
	};

	uint32_t EncodeRecordHeader(const RecordHeader& header);
	RecordHeader DecodeRecordHeader(uint32_t bits);

	// The lighting classes of plan §6.3, from the header alone. 0 is background (the visibility clear).
	enum class LightingClass : uint8_t { Background, Domain, Simple, Small, General };
	LightingClass ClassifyHeader(uint32_t bits);

	// --- Guide targets ----------------------------------------------------------------------------------------------------

	// One pixel's guide texels as the targets hold them.
	struct GuideTexels {
		std::array<uint8_t, 4> baseColorOpacity{};  // R8G8B8A8_UNorm: diffuse albedo, coverage
		std::array<uint16_t, 4> normalRoughness{};  // R16G16B16A16_Float: basis 0 (unit, world), perceptual roughness
		std::array<uint8_t, 4> specularAo{};        // R8G8B8A8_UNorm: sqrt(F0), occlusion
		std::array<uint16_t, 4> emissive{};         // R16G16B16A16_Float: emission, EON diffuse roughness (layout 7)
	};

	// F90 of a simple pixel: saturate(50 F0) per channel (slabLighting.hlsli SlabF90FromF0).
	Vec3 F90FromF0(Vec3 f0);

	// --- The stored surface -------------------------------------------------------------------------------------------------

	// One closure extension as storage holds it: its kind, its stored words (ExtensionKindModel::Encode's, the strength bits
	// clear; RecordExtensionWords of them used) and its strength (Materials_Fit.md §2: S' = 1 + s (S - 1), 6-bit unorm).
	struct RecordExtension {
		ExtensionKind kind = ExtensionKind::Glint;
		KindWords words{};
		double strength = 1.0;
	};
	// The Glint extension of a context (EncodeGlint's words), and back.
	RecordExtension MakeGlintRecordExtension(const GlintContext& context, double strength = 1.0);
	GlintContext GlintContextOf(const RecordExtension& extension);

	// What the normal form does not carry yet and storage does: a closure's shading normal and its extensions' payloads.
	struct RecordClosureExtras {
		Vec3 normal{ 0.0, 0.0, 1.0 }; // unit, world space
		std::vector<RecordExtension> extensions; // at most kMaxExtensionsPerClosure, distinct kinds

		// The closure's glint, or nullptr.
		const RecordExtension* Glint() const {
			for (const RecordExtension& e : extensions) {
				if (e.kind == ExtensionKind::Glint) return &e;
			}
			return nullptr;
		}
		bool HasGlint() const { return Glint() != nullptr; }
	};

	// The encoder's input and the decoder's output. The closures' own emission is not stored: emission is folded into the
	// root before storage (normal form N8), `emission`. Weights are stored relative to the root's presence (deferred pixels
	// are opaque: the coverage output decided the pixel), so a decoded form's root has weight 1.
	struct RecordSurface {
		NormalForm form;
		std::vector<RecordClosureExtras> extras; // one per closure, or empty: every normal +z, no extension
		Vec3 emission;
		double coverage = 1.0; // BaseColorOpacity.a
		bool overlay = false;
	};

	struct EncodedSurface {
		uint32_t header = 0;
		GuideTexels guide;
		std::vector<uint32_t> record; // word k is record word k; empty for a simple pixel
	};

	// Whether a surface is simple: one Slab closure, no extension, F90 = F90FromF0(F0) within 1e-6.
	bool IsSimpleSurface(const RecordSurface& surface);

	// Throws std::invalid_argument past kRecordMaxClosures closures, kRecordMaxExtraBases extra bases, kMaxExtensionsPerClosure
	// extensions on a closure or kRecordMaxExtensions in all (the fit runs first), for an extension on a closure
	// with no specular lobe (Fuzz), and for two extensions of one kind on a closure.
	EncodedSurface EncodeSurface(const RecordSurface& surface);
	// The decoded form is in canonical order: closures and splits in preorder of the surface tree. The record may be longer
	// than what the header and shape read (a program's slot, or an overlay's cap).
	RecordSurface DecodeSurface(uint32_t header, const GuideTexels& guide, std::span<const uint32_t> record);
	// The record's words as the header and the record's own fields read them (shape, kinds, extension bits, the table).
	uint32_t RecordWordCount(uint32_t header, std::span<const uint32_t> record);

	// A form reordered to canonical preorder, its weights divided by the root's (what DecodeSurface returns without the
	// quantization). Extras follow their closures.
	RecordSurface CanonicalSurface(const RecordSurface& surface);

	// --- The record pool (OD4) ----------------------------------------------------------------------------------------------

	// The offset target's value for record `indexInBin` of a bin whose records are `recordWords` long and start at pool word
	// `binBaseWord` (a multiple of 32: bin bases are aligned to 32 records). Word k of the record is at offset + 32 k.
	inline uint32_t RecordOffset(uint32_t binBaseWord, uint32_t indexInBin, uint32_t recordWords) {
		return binBaseWord + (indexInBin & ~(kRecordBlockRecords - 1u)) * recordWords + (indexInBin & (kRecordBlockRecords - 1u));
	}
	inline uint32_t RecordWordAddress(uint32_t offset, uint32_t word) { return offset + kRecordBlockRecords * word; }
	// The words a bin of `count` records of `recordWords` takes: whole blocks.
	inline uint32_t BinWords(uint32_t count, uint32_t recordWords) {
		return ((count + kRecordBlockRecords - 1u) / kRecordBlockRecords) * kRecordBlockRecords * recordWords;
	}

} // namespace slab
