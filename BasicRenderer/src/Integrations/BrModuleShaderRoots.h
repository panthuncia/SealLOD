#pragma once

#include <filesystem>
#include <string_view>

// Where BasicRenderer stages the shaders of the modules it links. br::RegisterRendererShaderIncludePrefixes
// (ShaderCompilationTypes.h), defined beside it, registers their shader roots and the renderer's implementations of their HLSL
// interfaces.
namespace br::render {

	// The folder BasicRenderer stages a module's shaders in, for the module's shader prefix ("CortaoShaders/"): beside shaders/
	// under the shader source root (CMakeLists.txt, <module>_stage_module_shaders). What the module's options take as their
	// shader directory.
	std::filesystem::path BrModuleShaderDirectory(std::string_view shaderPrefix);

} // namespace br::render
