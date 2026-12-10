#include "SlabCore/MaterialLibraryFunctions.h"

#include <optional>
#include <stdexcept>
#include <utility>

#include "SlabCore/MaterialNodeDefs.h"

namespace slab::mg::library {

	namespace {

		// The table MaterialsLibraryFunctions.cpp writes. A node is a parameter (parameter >= 0) or a node definition by name; its
		// inputs are, in the definition's order, literals (node < 0: the type and MaterialX value text) or connections to an earlier
		// node's output. An image whose file is a filename parameter names it in colorFrom.
		struct TableParameter {
			const char* name;
			BaseType type;
			Space space;
			const char* value;
			bool uniform;
			const char* geomprop;
		};
		struct TableInput {
			const char* name;
			int32_t node;
			uint32_t output;
			BaseType type;
			const char* literal;
		};
		struct TableNode {
			int32_t parameter;
			const char* definition;
			const char* name;
			ColorSpace colorSpace;
			int32_t colorFrom;
			uint32_t firstInput;
			uint32_t inputCount;
		};
		struct TableOutput {
			const char* name;
			uint32_t node;
			uint32_t output;
		};
		struct TableFunction {
			const char* definition;
			const char* node;
			const TableParameter* parameters;
			uint32_t parameterCount;
			const TableNode* nodes;
			uint32_t nodeCount;
			const TableInput* inputs;
			const TableOutput* outputs;
			uint32_t outputCount;
		};

#include "MaterialLibraryFunctions.inc"

		Value Parse(BaseType type, const char* text, std::string_view where) {
			const std::optional<Value> v = ParseValue(type, text);
			if (!v) {
				throw std::invalid_argument(std::string(where) + ": the value '" + text + "' is not a " + TypeName(type));
			}
			return *v;
		}

		const TableFunction* Find(std::string_view definition) {
			for (uint32_t i = 0; i < kLibraryFunctionCount; ++i) {
				if (definition == kLibraryFunctionTable[i].definition) {
					return &kLibraryFunctionTable[i];
				}
			}
			return nullptr;
		}

	} // namespace

	std::vector<std::string> LibraryFunctionNames() {
		std::vector<std::string> names;
		for (uint32_t i = 0; i < kLibraryFunctionCount; ++i) {
			names.emplace_back(kLibraryFunctionTable[i].definition);
		}
		return names;
	}

	uint32_t LibraryFunction(MaterialGraphBuilder& builder, std::string_view definition, std::span<const FileColorSpace> colorSpaces) {
		const TableFunction* f = Find(definition);
		if (!f) {
			throw std::invalid_argument("no library function " + std::string(definition));
		}
		const auto spaceOf = [&](int32_t parameter) -> std::optional<ColorSpace> {
			if (parameter < 0) {
				return std::nullopt;
			}
			for (const FileColorSpace& c : colorSpaces) {
				if (c.parameter == f->parameters[parameter].name) {
					return c.colorSpace;
				}
			}
			return std::nullopt;
		};
		// The function's name: the definition, and the colour spaces its images take from the caller.
		std::string name(definition);
		for (uint32_t p = 0; p < f->parameterCount; ++p) {
			bool read = false;
			for (uint32_t n = 0; n < f->nodeCount; ++n) {
				read = read || f->nodes[n].colorFrom == static_cast<int32_t>(p);
			}
			if (const std::optional<ColorSpace> space = spaceOf(static_cast<int32_t>(p)); read && space) {
				name += std::string(" ") + f->parameters[p].name + ":" + ColorSpaceName(*space);
			}
		}
		const std::vector<GraphFunction>& existing = builder.Graph().functions;
		for (uint32_t i = 0; i < existing.size(); ++i) {
			if (existing[i].name == name) {
				return i;
			}
		}

		MaterialGraphBuilder body(name);
		std::vector<NodeId> ids(f->nodeCount, kInvalid);
		for (uint32_t n = 0; n < f->nodeCount; ++n) {
			const TableNode& node = f->nodes[n];
			if (node.parameter >= 0) {
				const TableParameter& p = f->parameters[node.parameter];
				ids[n] = body.Parameter(p.name, { p.type, p.space }, Parse(p.type, p.value, p.name), p.uniform, p.geomprop).node;
				continue;
			}
			const NodeDefId def = FindNodeDef(node.definition);
			if (def == kInvalid) {
				throw std::invalid_argument(name + ": no node definition " + node.definition + " (regenerate MaterialLibraryFunctions.inc)");
			}
			std::vector<Arg> args;
			args.reserve(node.inputCount);
			for (uint32_t k = 0; k < node.inputCount; ++k) {
				const TableInput& in = f->inputs[node.firstInput + k];
				if (in.node >= 0) {
					args.emplace_back(in.name, Port{ ids[static_cast<uint32_t>(in.node)], in.output });
				} else {
					args.emplace_back(in.name, Parse(in.type, in.literal, node.name));
				}
			}
			const std::optional<ColorSpace> inherited = spaceOf(node.colorFrom);
			ids[n] = body.NodeByDef(def, args, node.name, inherited ? *inherited : node.colorSpace);
		}
		std::vector<std::pair<std::string, Port>> outputs;
		for (uint32_t o = 0; o < f->outputCount; ++o) {
			outputs.emplace_back(f->outputs[o].name, Port{ ids[f->outputs[o].node], f->outputs[o].output });
		}
		return builder.AddFunction(std::move(name), f->node, std::move(body), std::move(outputs));
	}

} // namespace slab::mg::library
