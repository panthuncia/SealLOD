#include "Integrations/BrModuleShaderRoots.h"

#include <ORGClusterLOD/Runtime/CLodHost.h>
#include <ORGCORTAO/Cortao.h>
#include <ORGDepthPyramid/DepthPyramid.h>
#include <ORGMaterials/Materials.h>
#include <ORGMaterials/ShaderRoots.h>
#include <ORGTransparency/OitAvboitExtension.h>
#include <ORGStochasticDI/StochasticLighting.h>
#include <ORGTerrainRVT/Terrain.h>
#include <ORGVirtualShadowMaps/VsmNames.h>

#include <ORGModuleServices/Programs/ShaderIncludePrefixes.h>

#include "BasicRenderer/Extensions/ShaderCompilationTypes.h"
#include "Integrations/Materials/BrMaterialsExecutor.h"
#include "Pipeline/ShaderCompilation/RendererShaderStore.h"

#include <spdlog/spdlog.h>

#include <string>

namespace br::render {

	std::filesystem::path BrModuleShaderDirectory(std::string_view shaderPrefix) {
		while (!shaderPrefix.empty() && shaderPrefix.back() == '/') shaderPrefix.remove_suffix(1);
		return br::shaderstore::SourceRoot() / std::filesystem::path(std::string(shaderPrefix));
	}

	namespace {

		bool HasShaderIncludePrefix(std::string_view prefix) {
			for (const auto& entry : org::services::ShaderIncludePrefixes()) {
				if (entry.prefix == prefix) return true;
			}
			return false;
		}

		void RegisterIfFree(std::string_view prefix, const std::filesystem::path& directory) {
			if (!HasShaderIncludePrefix(prefix)) br::RegisterShaderIncludePrefix(prefix, directory);
		}

	} // namespace

} // namespace br::render

namespace br {

	void RegisterRendererShaderIncludePrefixes() {
		using br::render::BrModuleShaderDirectory;
		using br::render::HasShaderIncludePrefix;
		using br::render::RegisterIfFree;
		// The shader roots of the modules the renderer links, at the folders it stages them in. Each module registers its own
		// root again when it is set up, from the shader directory its options carry (the same folder, so nothing changes); a host
		// without this list relies on that. The renderer registers them all here, before anything compiles, because a shader's
		// key in the store covers the whole prefix table: a prefix added later would re-key what compiles after it, and the
		// offline replay of the compile manifest would miss. The renderer's own shaders include CLod's, the VSM's, the
		// transparency module's and the terrain module's headers through their prefixes too.
		for (const std::string_view prefix : { org::clod::kShaderPrefix, org::vsm::kShaderPrefix, org::oit::kShaderPrefix, org::terrain::kShaderPrefix,
				 org::stochasticdi::kShaderPrefix, org::cortao::kShaderPrefix, org::depthpyramid::kShaderPrefix }) {
			RegisterIfFree(prefix, BrModuleShaderDirectory(prefix));
		}
		// The renderer's implementations of the modules' HLSL interfaces, one folder per module under shaders/host/. The modules'
		// shaders include them through the module's host prefix (kHostShaderPrefix).
		const std::filesystem::path host = br::shaderstore::SourceRoot() / L"shaders" / L"host";
		RegisterIfFree(org::clod::kHostShaderPrefix, host / L"clod");
		RegisterIfFree(org::vsm::kHostShaderPrefix, host / L"vsm");
		RegisterIfFree(org::oit::kHostShaderPrefix, host / L"oit");
		RegisterIfFree(org::terrain::kHostShaderPrefix, host / L"terrain");
		RegisterIfFree(org::stochasticdi::kHostShaderPrefix, host / L"stochastic");
		RegisterIfFree(::org::materials::kHostShaderPrefix, host / L"materials");
		// The module ABI headers, which the renderer stages beside the VSM's shaders: the complete set. Modules that stage their
		// own copy register the prefix only when nobody has.
		RegisterIfFree("ORGModuleServices/", BrModuleShaderDirectory(org::vsm::kShaderPrefix) / L"ORGModuleServices");
		// The materials module's parallel loops run on the renderer's oneTBB from here on. Its lookup tables use them once
		// per process: when the module object is made (CreateBrMaterialsModule, at startup, on this thread), or before that when a
		// program with a THIN_MEDIUM closure is fitted. No frame waits on one.
		br::render::InstallBrMaterialsExecutor();
		// The materials module's roots, by its one call (ORGMaterials/ShaderRoots.h): its shaders, the compiled programs under
		// generated/MaterialsPrograms (Materials_Program_Bins.md; written when a program is bound) and the slab kinds' dispatch
		// (P5b.5), which closes kind registration here, before anything compiles, so every slab consumer sees one set of kinds.
		const ::org::materials::ShaderRootsResult roots = ::org::materials::RegisterShaderRoots(
			{ .stagedRoot = br::shaderstore::SourceRoot(), .generatedRoot = br::shaderstore::SourceRoot() / L"generated" });
		if (!roots.kindsWritten) {
			spdlog::error("slab kinds: cannot write the registered kinds' dispatch to '{}'; registered kinds will not compile",
				roots.kindsDirectory.string());
		} else if (roots.registeredClosureKinds != 0) {
			spdlog::info("slab kinds: {} registered closure kind(s), dispatch in '{}'", roots.registeredClosureKinds, roots.kindsDirectory.string());
		}
	}

} // namespace br
