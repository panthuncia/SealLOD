#pragma once

// A material's row traits (Materials_Overhaul_Plan.md §11.6 CS1b; Materials_Cutover.md W121, W141): what a host's material row
// states beside the material's program, derived from the graph the program compiles from and from the program, so that the row
// and the program cannot disagree. Host-neutral: a host packs them into its own row format (BasicRenderer:
// Material::CreateFromGraphSource) and keeps its own policies on top (which raster buckets, which passes).
//
// Two levels:
//   - the graph's (DeriveMaterialRowTraits), known before the program compiles: the alpha mode (blended passes, alpha-tested
//     raster), two-sidedness, whether the material displaces, and every image it samples (the texture streaming set);
//   - the program's coverage row (MaterialCoverage.h DeriveCoverageRow): the alpha test's reads (the textures and channels the
//     raster, ray and micromap tests sample), and whether an opacity micromap bake may answer for it
//     (CoverageRowMicromapEligible).
// The program carries the graph's alpha mode and two-sidedness (Program::alphaMode, twoSided), so a row made from the graph agrees
// with the program it binds.

#include <string>
#include <vector>

#include "SlabCore/MaterialCoverage.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialProgram.h"

namespace slab::mg {

	// An image a graph samples: a Filename literal read by a node (the root body's and every function body's), with that node's
	// colour space: the decode when the literal is an image node's own file (a document's, a network's), the working colour space
	// when a call passes the file to a function's image (a library function's, br_gltf_material's).
	struct MaterialRowImage {
		std::string file;
		ColorSpace colorSpace = ColorSpace::Data;
		bool operator==(const MaterialRowImage&) const = default;
	};

	struct MaterialRowTraits {
		AlphaMode alphaMode = AlphaMode::Opaque; // MaterialOutputs::alphaMode
		bool twoSided = false;                   // MaterialOutputs::twoSided
		bool displacement = false;               // the graph has a displacement output
		// Each image once per colour space, in the order the graph first reads it (the root body, then the functions in order).
		std::vector<MaterialRowImage> images;
		// The named streams the graph's geompropvalue nodes read (their geomprop literals), once each, in the same order (CS2,
		// W143: what a host extracts from the mesh for a document it did not walk).
		std::vector<std::string> streams;
	};

	// The row traits of `graph` (no compile; the graph is not validated).
	MaterialRowTraits DeriveMaterialRowTraits(const MaterialGraph& graph);

	// Whether an opacity micromap bake may answer for a program's coverage row: the program is alpha tested (Mask), its coverage
	// is not programmable (class 3 runs the program at every candidate hit, OP6.3c), and the row has at most kMaxCoverageReads
	// reads. A constant mask (class Opaque, untested row) is eligible: it bakes all opaque, keeping the any-hit off. A host
	// adds its own conditions (BasicRenderer: each read's texture is a processed texture the bake can read).
	bool CoverageRowMicromapEligible(const Program& program, const CoverageRow& row);

} // namespace slab::mg
