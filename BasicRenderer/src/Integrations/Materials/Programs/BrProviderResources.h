#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Render/ShaderAPI.h"
#include <ORGModuleServices/Modules/ShaderInterfaceService.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>

namespace org { class RenderPassBuilder; using PassBuilder = RenderPassBuilder; }
namespace org::materials::graph { class ProviderRegistry; }

// Provider resource sets (Materials_Overhaul_Plan.md §11.4, OP8.2). A provider names the
// resource sets its HLSL reads (a provider library's orgmresources, org::materials::graph::ProviderRegistration::resources); a program records
// the sets of the providers it binds (GeneratedProgram::resources), and the program sources' store keeps their union over the
// programs it holds (ProgramSourceStore::Resources: bound this run, or archived by the preprocess). BasicRenderer maps each set to
// the resources it stands for (RegisterBrProviderResourceInterface; the terrain module's terrain.sampling is
// org::terrain::SamplingInterfaceResources), and the passes that run programs declare the union's resources: material evaluation, hit
// evaluation, the compose pass (with its overlay sources' sets), the path tracer and CLod's displacing passes (the
// clod.material.displacement interface). The path tracer's library also names them (a generated slot file,
// MATERIALS_PROVIDER_RESOURCE_SLOTS), as its programs' closest hits take its slot list.
//
// The declared set is the requested one: the union when it was last asked for (RequestBrProviderResources). When the union
// grows (a program reading a new set is bound) the renderer asks for it and rebuilds the graph; until a build declaring it is
// attached (NoteBrProviderResourcesAttached) a program reading the new set is held (BrProviderResourcesLive): its bins, ray hit
// variant, geometry variants, buckets and path tracer closest hit wait, and the displacement dispatch stays on the last one the
// attached passes declare. A warm launch starts from the preprocess's set, so it declares everything once and holds nothing.
namespace br::render {

	// Provider libraries (ORGMaterials/ProviderLibrary.h, "Reading"; OP9.7b): in a build with MaterialX (BASICRENDERER_HAS_MTLX),
	// installs the MaterialX loader's document reader, so libraries load from their documents; without it they load from their
	// serialized forms. Idempotent; every BasicRenderer path that loads a library calls it first.
	void EnsureBrProviderLibraryReader();

	// Maps a resource set name to its resources. Process-wide; a host registers its sets before programs compile.
	void RegisterBrProviderResourceInterface(std::string name, std::vector<org::modules::ShaderInterfaceResource> resources);

	struct BrProviderResourceSet {
		uint64_t revision = 0;                                      // the store's set revision it was taken at
		std::vector<std::string> names;                             // the set names, sorted
		org::modules::ShaderInterface resources;                   // their resources, each once (id "br.provider-resources")
		std::vector<std::string> unmapped;                          // names no RegisterBrProviderResourceInterface gave
		std::vector<org::modules::PipelineShaderDefine> slotDefines; // MATERIALS_PROVIDER_RESOURCE_SLOTS (the path tracer's library)
	};
	// The requested set: what passes declare now. The first call takes the store's union (the preprocess's set on a warm launch).
	std::shared_ptr<const BrProviderResourceSet> BrProviderResources();
	// The store's union when it is newer than the requested set, else 0.
	uint64_t BrProviderResourcesPending();
	// Takes the store's union as the requested set (the renderer, before it rebuilds the graph for it).
	std::shared_ptr<const BrProviderResourceSet> RequestBrProviderResources();
	// The renderer, when a frame build attaches: the requested set's revision when that build started.
	void NoteBrProviderResourcesAttached(uint64_t revision);
	uint64_t BrProviderResourcesAttached();
	// Whether passes declaring `sets` are attached: every set mapped and in the store's union at a revision the attached graph
	// declares. No sets: true.
	bool BrProviderResourcesLive(std::span<const std::string> sets);

	// Declares the requested set's resources on a pass, with `extraSets` (an overlay source's, on the compose pass). Optional
	// resources (the terrain RVT's) only when the graph has them.
	void DeclareBrProviderResources(org::PassBuilder& builder, std::span<const std::string> extraSets = {});
	// A set's resources, for a shader interface that lists them (CLod's displacement interface).
	std::vector<org::modules::ShaderInterfaceResource> BrProviderResourceList(const BrProviderResourceSet& set);

	// The slot file's define for a list of set names (empty for none): the path tracer's library includes it, and the
	// preprocess compiles that library for each provider registry a launch may have (ShaderArtifactCompilation.cpp).
	std::vector<org::modules::PipelineShaderDefine> BrProviderResourceSlotDefines(std::span<const std::string> sets);
	// The sets the path tracer's library names under `registry`: every registered interface the registry names, sorted,
	// not the requested union, so a program bound mid-run changes no closest hit's slot list (BrProviderResourceSet::slotDefines).
	std::vector<std::string> BrProviderResourceSlotSets(const org::materials::graph::ProviderRegistry& registry);
	// The path tracer's root-constant slots its own library leaves for provider resources: the limit (org::shaderapi) less the 36
	// names pathTrace.lib.hlsl reads that are no provider set's (the library uses 36 + the distinct provider resources it names:
	// demo.splats, example.wetness and terrain's two sets have 29; the preprocess logs the count, "uses N of 96 descriptor
	// slots"). Registering interfaces whose distinct resources
	// pass it is an error naming each interface and its count; the library's compile also fails, naming the count. Update it when
	// the library's own names change.
	inline constexpr std::size_t kBrProviderResourceSlotBudget = org::shaderapi::kNumResourceDescriptorIndicesRootConstants - 36;
	// Whether a registration of `registry` reads the resource set `set` (ProviderRegistration::resources). A launch seeds from
	// the program-set archive only the sets its registered providers name (OP9.7); the preprocess compiles the path tracer's
	// closest hits for each registry's sets alike.
	bool ProviderRegistryNamesResourceSet(const org::materials::graph::ProviderRegistry& registry, std::string_view set);

} // namespace br::render
