#pragma once

// BasicRenderer's binding of the example material providers (Plugins/ExampleMaterialProviders, OP8.3): the module's shader
// prefix, its provider library in the materials registry (with the ripple's CPU twin attached), the resource set
// example.wetness mapped to the module's exports, and the wetness pass placed before CLod streaming's frame head (so every pass
// that runs programs, raster or path traced, reads this frame's view). Like the hair integration, its own library: only a host that links
// it (the demo) pulls in the module.

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace org::modules { class IModuleHost; }
namespace br::pipeline { class PipelineRecipe; }

namespace br::example_providers {

	// Registers the module's include prefix at `shaderDirectory` (its staged folder). Before anything compiles: the shader store
	// keys every shader by the whole prefix table.
	void RegisterBrExampleProvidersShaderRoot(const std::filesystem::path& shaderDirectory);

	// Registers the module's providers: the resource set's resources, then the library from `shaderDirectory` (its providers
	// in the materials registry, whose listeners recompile the programs that named them unbound). Once; true when registered.
	bool RegisterBrExampleProviders(const std::filesystem::path& shaderDirectory, std::string* error = nullptr);
	bool BrExampleProvidersRegistered();

	inline constexpr std::string_view kPassExtensionId = "ExampleProviders";
	inline constexpr std::string_view kExportsExtensionId = "ExampleProviders.Exports";

	// Adds the module's extensions to a recipe: the wetness pass (kPassExtensionId, the visibility epoch, before CLod streaming's
	// frame head) and the exports' provider (kExportsExtensionId, every frame graph: the path tracer reads the view in the
	// shading epoch). Both stay in path-traced recipes.
	void AddBrExampleProvidersExtensions(br::pipeline::PipelineRecipe& recipe, org::modules::IModuleHost* host,
		const std::filesystem::path& shaderDirectory);

} // namespace br::example_providers
