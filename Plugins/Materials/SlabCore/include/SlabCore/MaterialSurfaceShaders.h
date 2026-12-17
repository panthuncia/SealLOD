#pragma once

// The standard surface shaders (open_pbr_surface, standard_surface, gltf_pbr, UsdPreviewSurface) as calls of brlib's surface
// functions (brlib_ng.mtlx; Materials_Overhaul_Plan.md §11.5 OP9.5, OP9.6). One mapping for every reader of a shader node: the
// MaterialX loader (ORGMaterialsMtlx, which resolves the node's inputs from its document) and the network walker
// (MaterialProcedurals.h BuildSurfaceNetwork: a UsdShade network of MaterialX nodes, which resolves them from the network), so
// a USD network and the equivalent .mtlx document build the same graph.
//
// The mapping: a base function and one function per layer the shader has (a coat, a sheen or fuzz), each called only when its
// weight is connected or a literal other than 0, so which closures exist is structure. Opacity becomes coverage (with
// UsdPreviewSurface's opacityThreshold, a mask). UsdPreviewSurface's specular workflow (useSpecularWorkflow, a literal) picks
// its base function; its tangent-space normal is decoded by a normalmap.

#include <cstdint>
#include <set>
#include <span>
#include <string>
#include <string_view>

#include "SlabCore/MaterialGraph.h"

namespace slab::mg {

	enum class SurfaceShader : uint8_t { None, OpenPbr, StandardSurface, GltfPbr, UsdPreviewSurface };

	// The shader a node definition names (MaterialX's, by definition and version), or None.
	SurfaceShader RecogniseSurfaceShader(std::string_view nodedef);
	// Whether a node category is one of the standard surface shaders (whatever its version).
	bool IsSurfaceShaderNode(std::string_view category);

	// A shader input as its reader resolved it: connected to a port, a literal (the node's value, else its definition's
	// default), or unset.
	struct SurfaceShaderInput {
		enum class Kind : uint8_t { Unset, Connected, Literal } kind = Kind::Unset;
		Port port;
		Value value;
	};

	// The reader's side: an input by name and type, and a port for one (a literal becomes a constant).
	class SurfaceShaderInputs {
	public:
		virtual ~SurfaceShaderInputs() = default;
		virtual SurfaceShaderInput Get(const std::string& name, BaseType type) = 0;
		virtual Port Materialize(const SurfaceShaderInput& input, BaseType type, const std::string& name) = 0;
	};

	// Builds the shader `kind` of node `node` into `b`: its surface and its outputs (coverage, alpha mode and cutoff,
	// occlusion, displacement). `read` gets the names of the inputs the mapping read.
	void BuildSurfaceShader(MaterialGraphBuilder& b, SurfaceShader kind, const std::string& node, SurfaceShaderInputs& inputs,
		std::set<std::string>* read = nullptr);

	// The inputs BuildSurfaceShader reads, with their MaterialX definitions' types and defaults (a value, or a default
	// geometric property such as Nworld), for readers without MaterialX (the network walker). Checked against MaterialX's
	// definitions by MaterialsMtlxLoadTests. `nodedef` picks a version where defaults differ: standard_surface's 1.0.0
	// (ND_standard_surface_surfaceshader_100) against 1.0.1 (CS2, W137).
	struct SurfaceShaderInputDef {
		std::string_view name;
		BaseType type;
		std::string_view value;       // MaterialX's value string ("0.8, 0.8, 0.8"), or empty
		std::string_view defaultGeomprop; // "Nworld", or empty
	};
	std::span<const SurfaceShaderInputDef> SurfaceShaderInputDefs(SurfaceShader kind, std::string_view nodedef = {});
	const SurfaceShaderInputDef* FindSurfaceShaderInput(SurfaceShader kind, std::string_view name, std::string_view nodedef = {});
	// The node definition of `kind` the tables follow ("ND_open_pbr_surface_surfaceshader").
	std::string_view SurfaceShaderNodeDef(SurfaceShader kind);

} // namespace slab::mg
