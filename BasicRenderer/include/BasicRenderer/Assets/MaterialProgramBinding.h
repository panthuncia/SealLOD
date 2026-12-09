#pragma once
// A compiled material program bound to materials by name (Renderer::BindMaterialProgram; docs/material/Materials_Program_Bins.md).
// The caller compiles the program (SlabCore MaterialCompiler), makes one instance of it and generates its HLSL; the renderer
// writes the file, builds the program's bin and lists the named materials' pixels under it.

#include <memory>
#include <string>

#include <SlabCore/MaterialHlsl.h>
#include <SlabCore/MaterialProgram.h>

namespace br::render {

	// A compiled program and one instance of it, for the materials named `material`.
	struct MaterialProgramBinding {
		std::string material;
		std::shared_ptr<const slab::mg::Program> program;
		slab::mg::Instance instance;
		slab::mg::GeneratedProgram source;
	};

} // namespace br::render
