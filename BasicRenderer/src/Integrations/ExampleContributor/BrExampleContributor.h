#pragma once

// BasicRenderer's binding of the example surface contributor (Plugins/ExampleContributor, OP8.4): the module's shader prefix,
// the renderer's implementation of its view interface (shaders/host/example_contributor/, "ExampleContributorHost/"), its two
// program variants compiled through the materials module's contributor API with the renderer's host injected
// (org::materials::RegisterContributorProgram; GetContributorProgramHost), and the pass placed after the frame's material evaluation.
// Like the example providers' binding, its own library: only a host that links it (the demo) pulls in the module.
//
// The variants (kPlainVariant, kCoatVariant): orgm_openpbr_surface over the vertex colour (the sphere's tint), roughness 0.5; the
// coat variant adds a clear coat (weight 1, roughness 0.1, IOR 1.6) over a base of roughness 0.6, so its pixels are complex (two
// closures under a dielectric cover) and store records. The plain one is one slab.

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace org::modules {
	class IModuleHost;
	struct ComputePipelineDesc;
}
namespace br::pipeline { class PipelineRecipe; }

namespace br::example_contributor {

	inline constexpr std::string_view kExtensionId = "ExampleContributor";
	inline constexpr int kPlainVariant = 0;
	inline constexpr int kCoatVariant = 1;

	// Registers the module's include prefix at `shaderDirectory` (its staged folder), the renderer's view interface implementation
	// (`hostShaderDirectory`: shaders/host/example_contributor/, as "ExampleContributorHost/") and the interface with the host's
	// shader interface service. Before anything compiles: the shader store keys every shader by the whole prefix table.
	void RegisterBrExampleContributorShaders(org::modules::IModuleHost& host, const std::filesystem::path& shaderDirectory,
		const std::filesystem::path& hostShaderDirectory);

	// Compiles the variants' programs and adds the pass (kExtensionId, the visibility epoch, after the material evaluation). Not
	// kept when path traced: the path tracer does not see the spheres. False (nothing added) when a program does not compile.
	bool AddBrExampleContributorExtension(br::pipeline::PipelineRecipe& recipe, org::modules::IModuleHost* host, std::string* error = nullptr);

	// The variants' pipelines as a launch with the extension declares them, their programs compiled and their files written, for the
	// demo's preprocess. After RegisterBrExampleContributorShaders. Empty (logged, and in `error`) when a program does not compile.
	std::vector<org::modules::ComputePipelineDesc> BrExampleContributorPipelineDescs(org::modules::IModuleHost& host, std::string* error = nullptr);

	// What the variants compiled to (for the demo's example.contributor reply).
	struct VariantInfo {
		std::string name;
		unsigned long long key = 0;
		unsigned recordWords = 0;
		unsigned closures = 0;
	};
	std::vector<VariantInfo> BrExampleContributorVariants();

} // namespace br::example_contributor
