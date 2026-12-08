#pragma once

// Lowers a MaterialDescription to a slab graph (docs/material/Slab_Implementation_Plan.md P1.3). Lowering is
// source-faithful: it reproduces what the source material means (metallic/roughness, Skyrim RGB F0, OpenPBR base and
// specular) and leaves shading to the slab model. It does not try to reproduce how the current renderer shades it.
//
// Every description lowers to a slab graph; there is no other backend (P5b.4). A coat lowers to a Layer over the base (its
// coat stored as closure 1), and fuzz to a Layer of a fuzz slab (SlabDesc::kind) over everything else, the coat included:
// Layer for one top, Layer2 for both. Glints are a distribution variant of the base's specular (HasGlint). Features the slab
// model does not render (subsurface, transmission, thin film, anisotropy) are recorded with an "ignored" reason, so they are
// visible in reports.

#include <cstdint>
#include <string>
#include <vector>

#include "SlabCore/SlabGraph.h"

struct MaterialDescription;

namespace br::materials {

	// Bit flags recorded on a lowering result. Source: where the parameters came from. Ignored: inputs the slab model does not
	// render yet. Approximation: a documented loss in the slab model. Has: features the program carries.
	namespace LoweringReason {
		enum : uint32_t {
			SourceLegacyMetallicRoughness = 1u << 0,
			SourceLegacySpecularF0 = 1u << 1, // RGB F0 differs from the 0.04 default (Skyrim specular, authored F0)
			SourceOpenPBR = 1u << 2,

			IgnoredSubsurface = 1u << 16,
			IgnoredTransmission = 1u << 17,
			IgnoredThinFilm = 1u << 18,
			IgnoredSpecularAnisotropy = 1u << 19,
			IgnoredCoatAnisotropy = 1u << 20,
			IgnoredCoatDarkening = 1u << 21, // no longer set: lighting honours coat_darkening (BF-31)

			ApproximateF82Tint = 1u << 24, // OpenPBR metal edge tint has no Schlick-F90 equivalent
			HasCoverage = 1u << 25,
			HasEmission = 1u << 26,
			HasGlint = 1u << 27, // the base's specular carries the Glint distribution variant (P5b.2)
			HasExtensionKind = 1u << 28,     // the base is a registered closure kind (P5b.5)
			UnknownExtensionKind = 1u << 29, // the description names a closure kind nobody registered: the base stays a Slab closure
		};
	}

	struct MaterialLoweringResult {
		slab::SlabGraph graph;
		uint32_t reasons = 0;
	};

	MaterialLoweringResult LowerMaterialDescription(const MaterialDescription& description);

	// "source_openpbr route_coat ..." for the set bits, in bit order.
	std::string DescribeLoweringReasons(uint32_t reasons);

	// Source identity, backend, reasons and the graph dump: the P0.7 inspection output.
	std::string DumpLowering(const MaterialLoweringResult& result);

} // namespace br::materials
