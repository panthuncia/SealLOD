#pragma once
// A compiled material program bound to materials by name (Renderer::BindMaterialProgram; docs/material/Materials_Program_Bins.md).
// The caller compiles the program (SlabCore MaterialCompiler), makes one instance of it and generates its HLSL; the renderer
// writes the file, builds the program's bin and lists the named materials' pixels under it.

#include <cstdint>
#include <memory>
#include <string>

#include <ORGMaterials/Graph/MaterialCompiler.h>
#include <ORGMaterials/Graph/MaterialCoverage.h>
#include <ORGMaterials/Graph/MaterialHlsl.h>
#include <ORGMaterials/Graph/MaterialProgram.h>
#include <ORGMaterials/Graph/MaterialRow.h>

namespace br::render {

	// A compiled program and one instance of it, for the materials named `material`. A program with class 1 or 2 coverage
	// (Materials_Overhaul_Plan.md §5.4) carries its coverage baked into a mask by the caller (org::materials::graph::BakeCoverageMask, with the
	// texels the caller knows), before the bind: the renderer uploads it and the materials' alpha tests read it as class 1. Without
	// one, the alpha tests keep the material's own coverage and the renderer logs an error.
	struct MaterialProgramBinding {
		std::string material;
		std::shared_ptr<const org::materials::graph::Program> program;
		org::materials::graph::Instance instance;
		org::materials::graph::GeneratedProgram source;
		std::shared_ptr<const org::materials::graph::CoverageMask> coverageMask;
		// The program's evaluation has a host node with debug outputs (terrain's views and RVT telemetry): its bins take the
		// evaluation's debug dimensions (MaterialBinKeys.h kMaterialProgramHostDebugViews, kMaterialProgramHostRvtTelemetry).
		bool hostEvaluationDebug = false;
		// The graph the program compiled from and the name of the options it compiled with (OP9.7: "content" for
		// ContentProgramOptions, "plain" for MaterialProgramPlainOptions): a program the renderer registers is recorded with them as
		// known usage in the program-set archive (ORGMaterials/ProgramSetArchive.h), so the next preprocess compiles it again with no
		// content. Null: not recorded. Read when the bind registers the program (a caller binding synchronously may pass a
		// non-owning pointer).
		std::shared_ptr<const org::materials::graph::MaterialGraph> sourceGraph;
		std::string compileOptions = "content";
		// What rays let through the material (DeriveRayThrough of the graph): shadow rays and the path tracer agree on it.
		org::materials::graph::MaterialRayThrough rayThrough;
	};

	// The generator options the renderer generates every program with (`source` above must be generated with them, else its file is
	// not the one a preprocess compiled): runtime gates, off under BR_TEST_NO_RUNTIME_GATES=1 (read once).
	const org::materials::graph::HlslOptions& MaterialProgramHlslOptions();

	// The options named "plain": default CompileOptions with the baked slab tables, at the renderer's quality tier.
	const org::materials::graph::CompileOptions& MaterialProgramPlainOptions();

} // namespace br::render
