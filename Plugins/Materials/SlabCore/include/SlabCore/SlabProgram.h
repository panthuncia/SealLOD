#pragma once

// Program identity and analysis (docs/material/Slab_Implementation_Plan.md §4.2). A program is what a material's shader
// depends on: the surface topology, which inputs are textured and how they are addressed, and the visibility policy. A
// material instance supplies the constants and texture identities. Editing an instance never changes its program.

#include <cstdint>
#include <vector>

#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabValidate.h"

namespace slab {

	// Bump when the meaning of a program changes (new operator semantics), so shader caches keyed on program identity are
	// invalidated.
	inline constexpr uint32_t kSlabProgramCompilerVersion = 3;

	struct ProgramInfo {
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

	// What a valid graph reads: its topology hash, slab and node counts, texture samples, UV sets, normal maps, emission and
	// occlusion. (The fixed program templates it was once classified into went in Materials_Cutover.md stage 14e: programs
	// are compiled from material graphs.)
	ProgramInfo AnalyzeProgram(const SlabGraph& graph);

} // namespace slab
