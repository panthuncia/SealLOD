#pragma once

// The coverage a material's alpha tests compute (docs/material/Materials_Cutover.md stage 10; Materials_Overhaul_Plan.md OP6.2):
//
//   alpha(uv) = factor * read0(T(uv)).channel0 * read1(T(uv)).channel1,   tested against cutoff,
//
// with uv the triangle's UV set uvSet and T an affine map, in D3D space: u' = t0 u + t1 v + t2, v' = t3 u + t4 v + t5. It is
// the material table's coverage row (PerMaterialCoverageCB) before the textures become descriptors, and what the offline
// opacity micromap bake classifies against: its identity (CLodOpacityMicromapCache.h) is the row's.

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class Material;
struct MaterialDescription;
class TextureAsset;

namespace br::render {

	struct MaterialCoverageRead {
		std::shared_ptr<TextureAsset> texture;
		uint32_t channel = 3u;
	};

	struct MaterialCoverage {
		bool alphaTest = false; // the raster flag: the material is alpha tested
		bool program = false;   // from the material's content program; else from its description
		// The program's coverage class (Materials_Overhaul_Plan.md §5.4): 0 opaque, 1 canonical, 2 bakeable, 3 programmable. A
		// description's row is class 1, or 0 when it tests nothing.
		uint32_t coverageClass = 0u;
		bool exact = true; // the row reproduces the program's coverage (classes 0 and 1); else it is the class 1 projection
		float factor = 1.0f;
		float cutoff = 0.5f;
		uint32_t uvSet = 0u;
		std::array<float, 6> transform{ 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f };
		std::vector<MaterialCoverageRead> reads; // at most two
	};

	// The coverage's opacity micromap identity: 0 when it is not alpha tested, when it is programmable (class 3: every candidate hit
	// runs the program, OP6.3c, so no micromap may answer for it), or when a read has no processed texture (the bake reads
	// processed caches only).
	uint32_t MaterialCoverageOmmIdentity(const MaterialCoverage& coverage);

	// The coverage the renderer alpha-tests a material with: its content program's coverage row when its description converts
	// and compiles (MaterialManager binds that program), else its description's. Converting and compiling takes about a
	// millisecond; the preprocessor's micromap bake calls it once per alpha-tested material. Thread safe.
	MaterialCoverage ContentMaterialCoverage(const Material& material);

	// The description's coverage alone: base colour alpha times opacity alpha, on the description's UV set
	// (DescriptionCoverageUvSet), at the material's UV transform.
	MaterialCoverage DescriptionMaterialCoverage(const Material& material);
	// The UV set a description's coverage reads: its base colour texture's when the material reads one, else its
	// opacity texture's; 0 without a description. Both are read on this one set.
	std::uint32_t DescriptionCoverageUvSet(const MaterialDescription* description, std::uint32_t materialFlags);
	// The channel of its opacity texture a description's coverage reads: the slot's own, else red (an opacity map is
	// compressed to that one channel; its other channels read 0 and its alpha 1).
	std::uint32_t DescriptionCoverageOpacityChannel(const MaterialDescription* description);

} // namespace br::render
