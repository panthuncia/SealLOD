#pragma once
// A compiled material program bound to materials by name (Renderer::BindMaterialProgram; docs/material/Materials_Program_Bins.md).
// The caller compiles the program (SlabCore MaterialCompiler), makes one instance of it and generates its HLSL; the renderer
// writes the file, builds the program's bin and lists the named materials' pixels under it.

#include <memory>
#include <string>

#include <SlabCore/MaterialCoverage.h>
#include <SlabCore/MaterialHlsl.h>
#include <SlabCore/MaterialProgram.h>

namespace br::render {

	// A compiled program and one instance of it, for the materials named `material`. A program with class 2 coverage
	// (Materials_Overhaul_Plan.md §5.4) carries its coverage baked into a mask by the caller (slab::mg::BakeCoverageMask, with the
	// texels the caller knows), before the bind: the renderer uploads it and the materials' alpha tests read it as class 1. Without
	// one, class 2 runs as its class 1 projection and the renderer logs an error.
	struct MaterialProgramBinding {
		std::string material;
		std::shared_ptr<const slab::mg::Program> program;
		slab::mg::Instance instance;
		slab::mg::GeneratedProgram source;
		std::shared_ptr<const slab::mg::CoverageMask> coverageMask;
		// The largest distance, in object units, the program's displacement moves a point (before the renderer's scale; OP6.4).
		// Reyes takes a displacing row's clusters, and bounds and splits its patches, by it; 0: not displaced. The program has no
		// bound of its own (Materials_Cutover.md W18): the caller knows its arguments (the library: DisplacementBound).
		float displacementBound = 0.0f;
	};

} // namespace br::render
