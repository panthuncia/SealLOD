#pragma once

// KHR_texture_procedurals (Materials_Overhaul_Plan.md §11.5 OP9.5): a MaterialX node graph written in glTF's JSON, as data. A
// procedural graph is a flat list of nodes, each named by its MaterialX node (`nodetype`) and output type, or by its node
// definition (`nodedef`); inputs are values, connections to another node's output, or the graph's interface inputs. The
// walker below turns one of the graph's outputs into nodes of a MaterialGraphBuilder through the node table
// (MaterialNodeDefs.h): a node with a `nodedef` is that row (FindNodeDef), any other is resolved from its node, output type and
// input types as MaterialX's getNodeDef resolves it (ResolveNodeDef). No MaterialX is needed at run time (owner Q1): the
// importer reads the JSON into these structs (BasicRenderer's SceneCache.h ReadGltfProcedural), and the walker needs the table
// alone.
//
// What it maps: the stdlib value nodes (NodeDefClass Primitive), the geometric and application nodes (Provider: texcoord,
// position, normal, geomcolor, time, ...), the image nodes, and the value functions of the library table
// (MaterialLibraryFunctions.h; W130): MaterialX's stdlib nodes a node graph implements (place2d, tiledimage, checkerboard, ...) and
// brlib's, called as functions. A node that reads or returns a surface is refused with a message. An image's file is a filename value the
// importer resolved to its texture's name; glTF names a texture by index, and a file input whose texture is not resolved is
// refused. Values are linear: a colour constant is in the working space, as a MaterialX document without a colorspace attribute
// states it; a file's colour space is its `colorspace` (below). Inputs the graph leaves unset take the definition's default (or
// its defaultgeomprop), as the MaterialX loader leaves them.

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialLibraryFunctions.h"

namespace slab::mg {

	// An input of a procedural node, or one of the graph's interface inputs. Exactly one source is set: a value (`value` for
	// numeric types, one per component; `text` for strings), an upstream node (`node`, with `output` naming one of its outputs,
	// empty for its first), or an interface input of the graph (`interfaceName`; not for the interface's own inputs).
	struct ProceduralInput {
		std::string name;
		std::string type; // a MaterialX type name: float, integer, boolean, color3, vector2, ..., string
		bool hasValue = false;
		std::vector<double> value;
		std::string text;
		int32_t node = -1;
		std::string output;
		std::string interfaceName;
		std::string colorspace; // a file input's colour space (OP9.6, W130): empty is the working space
		bool operator==(const ProceduralInput&) const = default;
	};

	struct ProceduralNode {
		std::string name;
		std::string nodetype;  // the MaterialX node ("mix", "texcoord")
		std::string type;      // the output type, or "multioutput"
		std::string nodedef;   // optional: the node definition ("ND_mix_color3"), which then decides the row
		std::vector<ProceduralInput> inputs;
		std::vector<std::pair<std::string, std::string>> outputs; // name, type (as the extension lists them; optional here)
		bool operator==(const ProceduralNode&) const = default;
	};

	// One of the graph's outputs: a node's output (node, output), or an interface input passed through (interfaceName).
	struct ProceduralOutput {
		std::string name;
		std::string type;
		int32_t node = -1;
		std::string output;
		std::string interfaceName;
		bool operator==(const ProceduralOutput&) const = default;
	};

	struct ProceduralGraph {
		std::string name;
		std::string type; // the graph's output type, or "multioutput"
		std::vector<ProceduralInput> inputs; // the interface: values only
		std::vector<ProceduralOutput> outputs;
		std::vector<ProceduralNode> nodes;

		// The output's index by name (empty: the first), or kInvalid.
		uint32_t OutputIndex(std::string_view output) const;
		bool operator==(const ProceduralGraph&) const = default;
	};
	// What a procedural node maps to: a row of the node table (FindNodeDef of its nodedef, else ResolveNodeDef of its node, output
	// type and input types), else a function of the library table by the same rule (FindLibraryFunction, ResolveLibraryFunction).
	// Neither set: no definition.
	struct ProceduralTarget {
		NodeDefId def = kInvalid;
		const library::LibraryFunctionSignature* function = nullptr;
		explicit operator bool() const { return def != kInvalid || function != nullptr; }
	};
	ProceduralTarget ResolveProceduralNode(const ProceduralNode& node);

	// Passes every file input of the graph's nodes to `visit`, with the colour space its node reads the file in (a node with a
	// colour output: the input's `colorspace`, none the working space; any other node: data), for a host that names or loads the
	// graph's textures. The input is the node's own: a value it took from an interface input is copied to it first, so each read
	// can be given its own texture. Nodes with no definition, unset and linked inputs are passed over.
	void VisitProceduralFiles(ProceduralGraph& graph, const std::function<void(ProceduralInput& file, ColorSpace colorSpace)>& visit);

	// How a graph's values enter the graph built from it (W132). A value the graph states for a float, vector or colour input, or a
	// file, is data: with a sink, the port it returns for (name, value) is connected there, so a caller makes it a parameter of a
	// function body and two graphs that differ in values alone are one program. Integers, booleans, strings and uniform inputs are
	// structure, always literals. `name` is unique per stated value and does not depend on node names ("n3_in1" for node 3's
	// input in1, "i_scale" for the interface input scale): the same for every output built from the graph. Null: every value is a
	// literal.
	using ProceduralValueSink = std::function<Port(const std::string& name, const Value& value)>;

	// Builds output `output` of the graph (by name; empty: the first) into `b`, nodes before their consumers, each node once.
	// `prefix` names the nodes ("<prefix><node name>"). Returns the port and its type. Throws std::invalid_argument naming the
	// node for a node the table does not hold, a refused node class, a reference out of range, a cycle, a value of the wrong
	// size or type, or an unknown output.
	struct ProceduralPort {
		Port port;
		BaseType type = BaseType::Invalid;
	};
	ProceduralPort BuildProceduralOutput(MaterialGraphBuilder& b, const ProceduralGraph& graph, std::string_view output, const std::string& prefix = {},
		const ProceduralValueSink& values = {});

	// The same check without a graph to build into: empty when BuildProceduralOutput would succeed, else its message.
	std::string CheckProceduralOutput(const ProceduralGraph& graph, std::string_view output);

	// A material network (OP9.6, USD): the same structure, read from a UsdShade network of MaterialX nodes (info:id ND_*, the
	// UsdMtlx form) by BasicRenderer's USD importer, with one difference: one node is the
	// material's surface shader (a standard surface shader's definition: MaterialSurfaceShaders.h), built by the same mapping
	// as the loader's, its inputs from the network: a link, an interface input, a value, or else the definition's default.
	// standard_surface is not mapped in networks (W137). Throws std::invalid_argument as BuildProceduralOutput does.
	// `read` gets the names of the shader inputs the mapping read.
	void BuildSurfaceNetwork(MaterialGraphBuilder& b, const ProceduralGraph& network, uint32_t shaderNode, std::set<std::string>* read = nullptr);
	// The same check without a graph to build into: empty when BuildSurfaceNetwork would succeed, else its message.
	std::string CheckSurfaceNetwork(const ProceduralGraph& network, uint32_t shaderNode);

} // namespace slab::mg
