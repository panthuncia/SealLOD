#pragma once

// Converts a MaterialDescription to a material graph: one call of the material library's br_openpbr_surface
// (docs/material/Materials_Cutover.md stage 1, decision C1; SlabCore/MaterialLibrary.h). It reads the description the way
// LowerMaterialDescription does (MaterialDescriptionLowering.h), so the two agree on every closure parameter, weight and
// coverage, with the differences Materials_Cutover.md §5 lists (vertex colour, normal scale, occlusion strength, the base
// colour alpha channel).
//
// Features the library does not express yet are gaps: such a description keeps the old path until the stage that covers it
// (decision C4). Textures are named by file: the asset's path, else the description's source path, else the asset's address.

#include <cstdint>
#include <map>
#include <memory>
#include <string>

#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialLibrary.h"

struct MaterialDescription;
class TextureAsset;

namespace br::materials {

	namespace DescriptionGraphGap {
		enum : uint32_t {
			// 1u << 0 was Height (Reyes displacement): covered since stage 4c, as parallax since 4b.
			// 1u << 1 was ObjectTriplanar: covered since stage 4d (brlib br_object_triplanar).
			// 1u << 2 was ExtensionKind, 1u << 4 AdditionalTextures: approximations since stage 14a (below).
			Terrain = 1u << 3, // SARP terrain keeps its own evaluation (decision C5)
			// 1u << 5 was GlintFootprint: covered since stage 4g (br_slab glint_texcoord).
		};
	}

	// What a covered description binds without (stage 14a): the program is the description less the feature, counted and
	// logged. No content had either at 4f (0 rows), and the old path that kept them goes in 14b.
	namespace DescriptionGraphApproximation {
		enum : uint32_t {
			KindAsBase = 1u << 0,          // a registered closure kind its schema cannot state as the fixed path writes it (stage 4e):
			                               // the base renders as its Slab, as an unknown kind does
			AdditionalTexturesIgnored = 1u << 1, // extra texture roles the library has no slot for (no importer fills them)
		};
	}

	// BasicRenderer's host-named parallax inputs (ContentProgramProviders, materials_program_host.hlsli): the scale folds
	// parallax on/off, the object parallax height scale and the height fade at the sample's distance; the fade sets the march's
	// step cap, as the fixed path does.
	inline constexpr const char* kParallaxScaleInput = "br.parallax_scale";
	inline constexpr const char* kParallaxFadeInput = "br.parallax_fade";

	struct MaterialDescriptionGraph {
		slab::mg::MaterialGraph graph;
		slab::mg::library::OpenPBRSurfaceArguments arguments; // what the graph was built from
		uint32_t gaps = 0;                                     // DescriptionGraphGap bits
		uint32_t approximations = 0;                           // DescriptionGraphApproximation bits
		std::map<std::string, std::shared_ptr<TextureAsset>> textures; // the graph's file names; null for a source path only
		bool Covered() const { return gaps == 0; }
	};

	MaterialDescriptionGraph BuildMaterialDescriptionGraph(const MaterialDescription& description);

	// "height object_triplanar ..." for the set bits, in bit order.
	std::string DescribeDescriptionGraphGaps(uint32_t gaps);
	// The approximations' names: kind_as_base, additional_textures_ignored.
	std::string DescribeDescriptionGraphApproximations(uint32_t approximations);

} // namespace br::materials
