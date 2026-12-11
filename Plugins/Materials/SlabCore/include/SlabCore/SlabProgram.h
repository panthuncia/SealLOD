#pragma once

// Program identity and analysis (docs/material/Slab_Implementation_Plan.md §4.2). A program is what a material's shader
// depends on: the surface topology, which inputs are textured and how they are addressed, and the visibility policy. A
// material instance supplies the constants and texture identities. Editing an instance never changes its program.

#include <cstdint>
#include <vector>

#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabValidate.h"

namespace slab {

	// Bump when the meaning of a program changes (new operator semantics, a new template), so shader caches keyed on
	// program identity are invalidated.
	inline constexpr uint32_t kSlabProgramCompilerVersion = 3;

	// The fixed GPU program shapes (plan decision D4, P2.6). W? is an optional Weight; every template may also have one
	// at its root. The numbering is shared with slabTemplateIds.hlsli (SLAB_TEMPLATE_*). A template is a shape: it does not
	// name the slabs' kinds (a Layer's top may be a coat or a fuzz).
	enum class ProgramTemplate : uint8_t {
		Unsupported = 0,
		Single = 1,         // Slab
		SingleCoverage = 2, // Weight(Slab, coverage)
		Mix2 = 3,           // Mix(W?(Slab), W?(Slab))
		Layer = 4,          // Layer(W?(Slab), W?(Slab)): a coat over a slab
		LayerMix2 = 5,      // Layer(W?(Slab), W?(Mix(W?(Slab), W?(Slab)))): a coat over a mix
		Layer2 = 6,         // Layer(W?(Slab), W?(Layer(W?(Slab), W?(Slab)))): a fuzz over a coat over a slab
	};
	inline constexpr uint32_t kProgramTemplateCount = 7;

	struct ProgramInfo {
		ProgramTemplate programTemplate = ProgramTemplate::Unsupported;
		uint64_t topologyHash = 0;
		uint32_t slabCount = 0;
		uint32_t surfaceNodeCount = 0;
		uint32_t textureSampleCount = 0; // distinct (texture, uv set, transform) samples the program reads
		uint32_t uvSetMask = 0;          // bit n: UV set n is read
		bool hasNormalMap = false;
		bool objectSpaceNormalMap = false;
		bool hasEmission = false;        // emission is not identically zero
		bool hasAmbientOcclusion = false;
	};

	// Hash of everything a program depends on and nothing an instance supplies: node and value structure, value ops,
	// component counts, texture channels, UV sets, whether a UV transform is present, texture usage and color space,
	// constants only as "constant", the alpha mode and two-sidedness. It includes kSlabProgramCompilerVersion.
	uint64_t TopologyHash(const SlabGraph& graph);

	// Hash of the instance data: constants, texture identities, UV transform values, the alpha cutoff.
	uint64_t InstanceHash(const SlabGraph& graph);

	// Classifies a valid graph into a template. A graph no template represents gets Unsupported and an
	// UnsupportedTopology diagnostic in `diagnostics`.
	ProgramInfo AnalyzeProgram(const SlabGraph& graph, std::vector<Diagnostic>* diagnostics = nullptr);

	const char* ProgramTemplateName(ProgramTemplate programTemplate);

} // namespace slab
