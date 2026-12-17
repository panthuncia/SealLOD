#pragma once

// The MaterialX loader (target ORGMaterialsMtlx; docs/material/Materials_Graph_IR.md §10, Materials_Language_Reference.md §1):
// reads a MaterialX document over MaterialX's stdlib, pbrlib and bxdf and brlib, and builds one slab::mg::MaterialGraph per
// material. It links MaterialX. OP9 Q1 (2026-12-15, amending OD14): the materials module may load documents at run time through
// it, so a host renderer may link it (BasicRenderer does, for the terrain module's documents); no other module links MaterialX.
//
// What the loader does, in the order a node meets it:
//   - The document upgrades on read (MaterialX's upgradeVersion), so a 1.38 document loads as its 1.39 form.
//   - A node resolves to the node definition MaterialX picks (its version, else the default version). A definition with a row
//     in the IR's node table (MaterialNodeDefs.h) becomes that node. One implemented by a node graph is expanded in place
//     (MaterialX's flattening, done here with each instance's own interface and tokens). A document-defined definition whose
//     output is brsurface is a registered closure kind: its schema goes to RegisterKindSchema. One with a brhlsl
//     implementation is a custom node (CustomNodeDef, with brpure, brderivative, brrequires and brstages).
//   - The standard surface shaders (open_pbr_surface, standard_surface, gltf_pbr, UsdPreviewSurface) are recognised at the
//     shader node, by definition and version, and call brlib's surface functions (brlib_ng.mtlx: br_open_pbr_*,
//     br_standard_surface_*, br_gltf_*, br_usd_preview_surface_*; OP9.5, OP9.6), through SlabCore's MaterialSurfaceShaders.h,
//     which the network walker for USD (MaterialProcedurals.h BuildSurfaceNetwork) shares.
//   - Constants: colours convert to the working space (lin_rec709) from their active colour space; values with a unit convert
//     to the unit the definition declares, else to the scene unit (meter; degree for angles). A texture or geometric property
//     with a unit gets a multiply after its fetch. An unknown colour space is an error.
//   - Filenames: fileprefix and interface tokens resolve at load; {name} host attributes from LoadOptions::hostAttributes.
//     UDIMs, image sequences, a non-empty layer and unknown host attributes leave the image unresolvable: the node becomes its
//     `default` input, with a warning (MaterialX's rule).
//   - The result is validated (ValidateGraph). A material with an error renders as its proxy.

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Materials/ProviderLibrary.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/SlabKindIds.h"

namespace materials::mtlx {

	// MaterialX's data libraries (targets, stdlib, pbrlib, bxdf) and brlib, read once. A load attaches them to its document as
	// its data library, so library elements keep their own scope (colour space, file prefix) and are not copied.
	class Libraries {
	public:
		// mtlxLibraries: MaterialX's libraries/ folder. brlib: Plugins/Materials/libraries/brlib. moduleLibraries: documents a
		// module ships as libraries, which every loaded document may use (the terrain module's provider library and its land
		// library, OP9.4): node definitions with node graph implementations, which expand as brlib's do, and with brhlsl
		// implementations, which bind to the registered function provider of the definition's name (the host registers the same
		// document as a provider library, ProviderLibrary.h), not to the implementation's file. Throws std::runtime_error when a
		// folder or file does not load.
		static std::shared_ptr<const Libraries> Load(const std::filesystem::path& mtlxLibraries, const std::filesystem::path& brlib,
			std::span<const std::filesystem::path> moduleLibraries = {});
		// The folder materials_stage_module_shaders stages MaterialX's data libraries and brlib into, under the module's shader
		// folder: <shader folder>/mtlx/libraries and <shader folder>/mtlx/brlib (a host that loads documents at run time, Q1).
		static std::filesystem::path StagedLibraries(const std::filesystem::path& shaderFolder) { return shaderFolder / "mtlx" / "libraries"; }
		static std::filesystem::path StagedBrlib(const std::filesystem::path& shaderFolder) { return shaderFolder / "mtlx" / "brlib"; }
		~Libraries();
		size_t NodeDefCount() const;

		struct Impl;
		const Impl& Get() const { return *m_impl; }

	private:
		explicit Libraries(std::unique_ptr<Impl> impl);
		std::unique_ptr<Impl> m_impl;
	};

	struct LoadOptions {
		// Host attributes: {name} in a filename (language reference §1.6).
		std::map<std::string, std::string, std::less<>> hostAttributes;
		// The closure kind id of a document-defined kind node (a nodedef whose output is brsurface). Unset: the kind registered
		// under the node's name without "br_", upper-case (br_external_diffuse: EXTERNAL_DIFFUSE; slab::FindClosureKind).
		std::function<std::optional<slab::ClosureKind>(std::string_view node)> kindId;
		// Also load every top-level node graph without a definition as a value graph (its outputs as ports): numeric fixtures and
		// MaterialX's test suite.
		bool valueGraphs = false;
	};

	struct LoadedMaterial {
		std::string name; // the material node's name
		slab::mg::MaterialGraph graph;
		std::vector<slab::mg::Diagnostic> diagnostics; // loading, then validation
		bool proxy = false;                            // an error: the material renders as its proxy
	};

	// A node graph's outputs as root-body ports of one graph (no surface).
	struct LoadedValueGraph {
		std::string name;
		slab::mg::MaterialGraph graph;
		std::vector<std::pair<std::string, slab::mg::Port>> outputs; // the outputs that loaded
		std::vector<std::string> skipped;                             // outputs that did not, with the reason in diagnostics
		std::vector<slab::mg::Diagnostic> diagnostics;
	};

	struct LoadResult {
		std::vector<LoadedMaterial> materials;    // br_material and surfacematerial nodes, in document order
		std::vector<LoadedValueGraph> valueGraphs; // LoadOptions::valueGraphs
		std::vector<slab::mg::Diagnostic> diagnostics; // the document: read errors, MaterialX's validate()
		bool HasErrors() const;
		const LoadedMaterial* Find(std::string_view material) const;
	};

	LoadResult LoadFile(const Libraries& libraries, const std::filesystem::path& document, const LoadOptions& options = {});
	LoadResult LoadString(const Libraries& libraries, std::string_view xml, const LoadOptions& options = {});

	// A library definition implemented by a node graph, as a graph function (docs/material/Materials_Cutover.md stage 4d): the
	// form in which a function written in MaterialX reaches code that does not link MaterialX. tools/MaterialsLibraryFunctions.cpp
	// writes these to SlabCore's MaterialLibraryFunctions.inc. The definition's inputs are the function's parameters (default,
	// uniform, defaultgeomprop); the graph is built as a document's instance of the definition expands, with every definition it
	// uses expanded in place.
	struct LoadedFunction {
		std::string definition; // ND_...
		std::string node;
		slab::mg::MaterialGraph graph; // graph.functions[function] is the function; the root body is empty
		uint32_t function = slab::mg::kInvalid;
		std::vector<slab::mg::Diagnostic> diagnostics; // loading, then validation
	};

	// Every definition in the libraries whose node graph implementation names a definition starting with `prefix` (brlib's
	// "ND_br_"), sorted by definition name.
	// `valuesOnly` leaves out definitions with a closure, shader or material among their inputs or outputs.
	std::vector<LoadedFunction> LoadLibraryFunctions(const Libraries& libraries, std::string_view prefix = "ND_br_", bool valuesOnly = false);

	// Provider libraries (ProviderLibrary.h, "Reading"; W88, OP9.7b): a library document's elements as MaterialX reads them (not
	// upgraded; XIncludes read), for the materials module to interpret or serialize. nullopt with `error` set when it does not read.
	std::optional<LibraryElement> ReadLibraryDocument(const std::filesystem::path& path, std::string& error);
	std::optional<LibraryElement> ReadLibraryDocumentString(std::string_view xml, std::string& error);
	// A library from a document's text (tests, and libraries a host writes inline): ReadLibraryDocumentString, then
	// BuildProviderLibrary; LoadFailed when it does not read. Needs ProviderLibrary.cpp (ORGMaterials) in the link.
	ProviderLibrary ParseProviderLibrary(std::string_view xml, std::string_view shaderRoot, std::string_view origin = {});
	// Makes materials::LoadProviderLibrary read documents through MaterialX (SetLibraryDocumentReader): a host that links this
	// loader calls it before it registers libraries. Needs ProviderLibrary.cpp (ORGMaterials) in the link.
	void InstallLibraryDocumentReader();

	// The scene units the loader converts to (language reference §1.4).
	inline constexpr std::string_view kSceneDistanceUnit = "meter";
	inline constexpr std::string_view kSceneAngleUnit = "degree";
	// The coat thickness and medium distance UsdPreviewSurface's coat uses (meters): a coat's colour is its transmittance at one
	// crossing. brlib's br_usd_preview_surface_clearcoat states the same value (OP9.6, W122).
	inline constexpr double kStandInCoatThickness = 1.0e-4;

} // namespace materials::mtlx
