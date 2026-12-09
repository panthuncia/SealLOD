#include "Integrations/BrModuleShaderRoots.h"

#include <CLod/Runtime/CLodHost.h>
#include <CORTAO/Cortao.h>
#include <DepthPyramid/DepthPyramid.h>
#include <Materials/MaterialKinds.h>
#include <Materials/MaterialProgramSources.h>
#include <Materials/Materials.h>
#include <OIT/OitAvboitExtension.h>
#include <StochasticLighting/StochasticLighting.h>
#include <Terrain/Terrain.h>
#include <VSM/VsmNames.h>

#include <ORGModuleServices/Programs/ShaderIncludePrefixes.h>

#include "BasicRenderer/Extensions/ShaderCompilationTypes.h"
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
		for (const std::string_view prefix : { clod::kShaderPrefix, vsm::kShaderPrefix, oit::kShaderPrefix, terrain::kShaderPrefix,
				 stochastic::kShaderPrefix, cortao::kShaderPrefix, depthpyramid::kShaderPrefix, ::materials::kShaderPrefix }) {
			RegisterIfFree(prefix, BrModuleShaderDirectory(prefix));
		}
		// The renderer's implementations of the modules' HLSL interfaces, one folder per module under shaders/host/. The modules'
		// shaders include them through the module's host prefix (kHostShaderPrefix).
		const std::filesystem::path host = br::shaderstore::SourceRoot() / L"shaders" / L"host";
		RegisterIfFree(clod::kHostShaderPrefix, host / L"clod");
		RegisterIfFree(vsm::kHostShaderPrefix, host / L"vsm");
		RegisterIfFree(oit::kHostShaderPrefix, host / L"oit");
		RegisterIfFree(terrain::kHostShaderPrefix, host / L"terrain");
		RegisterIfFree(stochastic::kHostShaderPrefix, host / L"stochastic");
		RegisterIfFree(::materials::kHostShaderPrefix, host / L"materials");
		// The module ABI headers, which the renderer stages beside the VSM's shaders: the complete set. Modules that stage their
		// own copy register the prefix only when nobody has.
		RegisterIfFree("ORGModuleServices/", BrModuleShaderDirectory(vsm::kShaderPrefix) / L"ORGModuleServices");
		// Compiled material programs (Materials_Program_Bins.md): generated files under generated/MaterialsPrograms, written when a
		// program is bound (BrMaterialProgramTable). The folder is registered up front, empty or not, so the prefix table is fixed.
		if (!HasShaderIncludePrefix(::materials::kProgramsShaderPrefix)) {
			const std::filesystem::path programs = br::shaderstore::SourceRoot() / L"generated" / L"MaterialsPrograms";
			std::error_code error;
			std::filesystem::create_directories(programs, error);
			br::RegisterShaderIncludePrefix(::materials::kProgramsShaderPrefix, programs);
		}
		// The registered slab kinds (P5b.5, Materials/MaterialKinds.h): registration closes here, before anything compiles, so
		// every slab consumer sees one set of kinds. With none registered, MaterialsKinds/ is the module's staged stub; with some,
		// the dispatch generated for them, written under generated/, and each kind's own shader root.
		if (!HasShaderIncludePrefix(::materials::kKindsShaderPrefix)) {
			slab::CloseKindRegistration();
			std::filesystem::path kindsDirectory = BrModuleShaderDirectory(::materials::kKindsShaderPrefix);
			if (slab::HasRegisteredKinds()) {
				kindsDirectory = br::shaderstore::SourceRoot() / L"generated" / L"MaterialsKinds";
				if (!::materials::WriteRegisteredKindsHlsl(kindsDirectory)) {
					spdlog::error("slab kinds: cannot write the registered kinds' dispatch to '{}'; registered kinds will not compile",
						kindsDirectory.string());
				}
				for (const ::materials::KindShaderRoot& root : ::materials::RegisteredKindShaderRoots()) {
					RegisterIfFree(root.prefix, root.directory);
				}
				size_t closureKinds = 0;
				for (const slab::ClosureKindModel* kind : slab::ClosureKinds()) {
					closureKinds += slab::IsRegisteredKindId(uint32_t(kind->Id())) ? 1u : 0u;
				}
				spdlog::info("slab kinds: {} registered closure kind(s), dispatch in '{}'", closureKinds, kindsDirectory.string());
			}
			br::RegisterShaderIncludePrefix(::materials::kKindsShaderPrefix, kindsDirectory);
		}
	}

} // namespace br
