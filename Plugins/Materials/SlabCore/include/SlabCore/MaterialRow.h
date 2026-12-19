#pragma once

// A material's row traits (Materials_Overhaul_Plan.md §11.6 CS1b): what a host's material row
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
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/SlabMath.h"

namespace slab::mg {

	// An image a graph samples: a Filename literal read by a node (the root body's and every function body's), with that node's
	// colour space: the decode of the image node that reads it, also when a call passes the file to a function's image (tiledimage,
	// br_gltf_material); one entry per colour space it is read in.
	struct MaterialRowImage {
		std::string file;
		ColorSpace colorSpace = ColorSpace::Data;
		bool operator==(const MaterialRowImage&) const = default;
	};

	struct MaterialRowTraits {
		AlphaMode alphaMode = AlphaMode::Opaque; // MaterialOutputs::alphaMode
		bool twoSided = false;                   // MaterialOutputs::twoSided
		bool displacement = false;               // the graph has a displacement output
		bool transmits = false;                  // the graph has a specular transmission (GraphHasSpecularTransmission)
		// Each image once per colour space, in the order the graph first reads it (the root body, then the functions in order).
		std::vector<MaterialRowImage> images;
		// The named streams the graph's geompropvalue nodes read (their geomprop literals), once each, in the same order
		// (CS2: what a host extracts from the mesh for a document it did not walk).
		std::vector<std::string> streams;
	};

	// The row traits of `graph` (no compile; the graph is not validated).
	MaterialRowTraits DeriveMaterialRowTraits(const MaterialGraph& graph);

	// Whether `graph` has a specular transmission (an extension node of SPECULAR_TRANSMISSION, OP10.9, in any body).
	bool GraphHasSpecularTransmission(const MaterialGraph& graph);
	// The alpha mode a material renders with (Materials_Cutover.md D160): the graph's, except that an opaque graph with a specular
	// transmission (its weight not a literal 0) is blended, so raster draws it in the forward bucket, the only place the background shows through it. Its surface
	// keeps weight 1 (no coverage). The row (DeriveMaterialRowTraits) and the program (Program::alphaMode) both take this.
	AlphaMode RenderedAlphaMode(const MaterialGraph& graph);

	// What a ray crossing a transmitting material keeps, as constants for a host's ray tests (Materials_Cutover.md D168: shadow,
	// reflection and visibility rays that do not shade the surface). The material is evaluated once by the reference interpreter
	// at a neutral sample (every texture white), so a textured weight or tint counts as its factor; the first closure with a
	// specular transmission answers (a mix's other closures are not weighed).
	struct MaterialRayThrough {
		bool transmits = false;           // the graph has a specular transmission (GraphHasSpecularTransmission)
		Vec3 transmission{ 0.0, 0.0, 0.0 }; // per face crossed: weight x colour x (1 - F0); a thin surface (both interfaces) x (1 - F0) again
		bool thick = false;               // a volume (INTERIOR, not thin-walled): sigmaA absorbs between its faces
		Vec3 sigmaA{ 0.0, 0.0, 0.0 };     // 1/m
		bool evaluated = false;           // false: the reference could not evaluate it, and the defaults (clear, thin) stand
	};
	MaterialRayThrough DeriveRayThrough(const MaterialGraph& graph, const ProviderRegistry& registry);

	// Whether an opacity micromap bake may answer for a program's coverage row: the program is alpha tested (Mask), its coverage
	// is not programmable (class 3 runs the program at every candidate hit, OP6.3c), and the row has at most kMaxCoverageReads
	// reads. A constant mask (class Opaque, untested row) is eligible: it bakes all opaque, keeping the any-hit off. A host
	// adds its own conditions (BasicRenderer: each read's texture is a processed texture the bake can read).
	bool CoverageRowMicromapEligible(const Program& program, const CoverageRow& row);

} // namespace slab::mg
