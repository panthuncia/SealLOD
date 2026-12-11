#pragma once

// Deferred storage of a slab surface (docs/material/Slab_Implementation_Plan.md P3.5): the CPU twin of slabStorage.hlsli,
// so packing can be tested against the GPU and decoded from captures.
//
// Every pixel a surface writer writes gets a 32-bit header in Builtin::Surface::SlabHeader (R32_UInt): material evaluation,
// whose fallbacks write a Single slab, and contributors (materials.surface.write). The visibility clear writes 0, which since
// layout 5 (P5b.3) means background only: no covered pixel keeps it.
//
//   bits  0-3   layout version (kSlabStorageLayoutVersion; 0 = no slab header)
//   bits  4-6   closure count (1 to 4)
//   bits  7-9   program template: written 0 (the fixed program templates went in Materials_Cutover.md stage 14e)
//   bits 10-11  tier index (0: 1 closure, 1: 2 closures, 2: 4 closures)
//   bits 12-14  shading bases
//   bit  15     closures have different shading normals
//   bit  16     colored transmission (a cover's T(1) is not grey)
//   bit  17     fuzz: a fuzz layer tops the surface, stored in Builtin::Surface::SlabFuzz (layout 3)
//   bit  18     glint: closure 0's specular carries the Glint distribution variant, its context in Builtin::Surface::SlabGlint
//               (layout 4; SlabGlint.h EncodeGlint)
//   bit  19     domain: a contributor with its own BSDF wrote the pixel and lights it itself (layout 5). Closure count 0;
//               the V1 targets hold its guide projection for the readers that only need one (denoisers, upscaler, AO), and
//               generic lighting (deferred, stochastic, specular IBL) skips it, adding only the stored emission
//   bits 20-24  extension kind (layout 6, P5b.5): 0 none, else the registered closure kind (ids 16-31, SlabKinds.h) closure 0
//               is: built as a Slab closure from the V1 surface, then turned into that kind (ClosureKindModel::FromBase) with
//               its 16-byte record in materials.surface.slab-ext (R32G32B32A32_UInt), which only such pixels write and read.
//               The pixel is complex (SlabHeaderIsComplex): the one-closure deferred class does not shade it
//   bit  31     written this frame
//
// Closure 0 is the V1 surface with its usual meaning (BaseColorOpacity, NormalRoughness, SpecularAo, Emissive). Closure 1,
// when the header counts it beside the base and any fuzz sheen (SlabHeaderHasCoat), is a cover (the top of a Layer, plan
// §4.3) in Payload0/1 (decision D5: the payload planes, no new capacity). Layout 2 (decision D6): a covered pixel's V1 NormalRoughness is the top visible interface, the cover's
// normal and perceptual roughness, so V1 readers (SSR, denoisers, AO, upscaler guides) see the surface the eye does; the
// base's normal and roughness move to Payload1. The payloads are eight halves:
//
//   Payload0 = (T(1).r, T(1).g, T(1).b, coverage)          T(1): normal-incidence transmittance through the layer
//   Payload1 = (F0, base perceptual roughness, n.x, n.y)    F0 of the cover's interface; n: octahedral base normal
//
// Payload0 keeps the meaning the legacy coat payload had (coat color, coat weight). Half precision bounds the round trip.
//
// Layout 3 (P5b.1) adds the fuzz layer, the outermost cover when present (over the coat when there is one): the Fuzz cover
// kind over everything and the Fuzz closure kind (its sheen) on top, both from one record in the BR-private SlabFuzz target
// (R32G32_UInt), which only pixels whose header has the fuzz bit write and only they read:
//   x = sqrt(color) as three 10-bit unorms (r bits 0-9, g 10-19, b 20-29)
//   y = weight (bits 0-9) and fuzz roughness (bits 10-19) as 10-bit unorms
// The fuzz lies on the top interface beneath it: the cover's normal on a covered pixel, else the base's. The closure count
// counts the base, the coat's reflection and the fuzz's sheen.
// Rounded to nearest (this file, and what SlabCoreTests holds it to): values in [0, 1] within 2^-11 relative, the normal
// within 1e-3 rad. Layout 4 (P5b.2) adds the glint bit; the context it marks is BasicRenderer-private too (16 bytes, written
// and read only where the bit is set; SlabGlint.h has its fields).
// Truncated (WARP's f32tof16; SlabGpuTests): one half ULP more, the normal within 2.5e-3 rad (0.14 deg).

#include <array>
#include <cstdint>

#include "SlabCore/SlabMath.h"

namespace slab {

	inline constexpr uint32_t kSlabStorageLayoutVersion = 6;

	struct SlabHeader {
		uint32_t layoutVersion = 0;
		uint32_t closureCount = 0;
		uint32_t programTemplate = 0;
		uint32_t tier = 0;
		uint32_t basisCount = 0;
		bool multipleNormals = false;
		bool coloredTransmission = false;
		bool fuzz = false;
		bool glint = false;
		bool written = false;
		bool domain = false; // after the others, so positional initializers of the fields before it keep their meaning
		uint32_t extensionKind = 0; // a registered closure kind's id (16-31), 0 for none (layout 6)
	};

	uint32_t EncodeSlabHeader(const SlabHeader& header);
	SlabHeader DecodeSlabHeader(uint32_t bits);

	// Whether a slab pixel stores a coat (its cover in the payloads): counted beyond the base and, when the fuzz bit is set, the
	// sheen. slabStorage.hlsli SlabHeaderHasCoat.
	inline bool SlabHeaderHasCoat(const SlabHeader& h) {
		return h.layoutVersion == kSlabStorageLayoutVersion && h.closureCount >= (h.fuzz ? 3u : 2u);
	}

	// Whether the deferred one-closure class cannot shade the pixel: more than one closure, a glint, or an extension kind.
	// slabStorage.hlsli SlabHeaderIsComplex.
	inline bool SlabHeaderIsComplex(const SlabHeader& h) {
		return h.layoutVersion == kSlabStorageLayoutVersion && (h.closureCount >= 2u || h.glint || h.extensionKind != 0u);
	}

	// Whether a contributor's domain BSDF owns the pixel (bit 19): generic lighting skips it. slabStorage.hlsli SlabHeaderIsDomain.
	inline bool SlabHeaderIsDomain(const SlabHeader& h) {
		return h.layoutVersion == kSlabStorageLayoutVersion && h.domain;
	}

	// A cover stored as closure 1: what the payloads hold. The cover's own normal and roughness are V1 NormalRoughness.
	struct StoredCover {
		Vec3 transmittance;   // T(1), in [0, 1]
		double coverage = 0.0;
		double f0 = 0.0;
		double baseRoughness = 0.0; // perceptual, closure 0's
		Vec3 baseNormal{ 0.0, 0.0, 1.0 }; // unit, world space, closure 0's
	};

	// The eight halves of Payload0 (0-3) and Payload1 (4-7).
	std::array<uint16_t, 8> EncodeCover(const StoredCover& cover);
	StoredCover DecodeCover(const std::array<uint16_t, 8>& halves);

	// The fuzz layer's record (layout 3): the Fuzz cover's and the Fuzz closure's parameters (SlabKinds.h FuzzParameters) and
	// the layer's weight. Round trip: weight and roughness within 2^-11, colour within 2^-11 in sqrt space.
	struct StoredFuzz {
		Vec3 color;
		double weight = 0.0;
		double roughness = 0.0;
	};
	std::array<uint32_t, 2> EncodeFuzz(const StoredFuzz& fuzz);
	StoredFuzz DecodeFuzz(const std::array<uint32_t, 2>& bits);

	// IEEE half conversions, round to nearest even (as a UAV store to a float16 target).
	uint16_t FloatToHalf(float value);
	float HalfToFloat(uint16_t half);

	// Octahedral encoding of a unit vector to [-1, 1]^2 and back (the same as slabStorage.hlsli).
	std::array<double, 2> OctEncode(Vec3 n);
	Vec3 OctDecode(std::array<double, 2> e);

} // namespace slab
