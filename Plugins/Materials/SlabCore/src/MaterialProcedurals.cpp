#include "SlabCore/MaterialProcedurals.h"

#include <optional>
#include <stdexcept>

#include "SlabCore/MaterialNodeDefs.h"

namespace slab::mg {

	uint32_t ProceduralGraph::OutputIndex(std::string_view output) const {
		if (outputs.empty()) {
			return kInvalid;
		}
		if (output.empty()) {
			return 0;
		}
		for (uint32_t i = 0; i < outputs.size(); ++i) {
			if (outputs[i].name == output) {
				return i;
			}
		}
		return kInvalid;
	}

	NodeDefId ResolveProceduralNode(const ProceduralNode& node) {
		if (!node.nodedef.empty()) {
			return FindNodeDef(node.nodedef);
		}
		std::vector<BaseType> outputTypes;
		if (node.type == "multioutput") {
			for (const auto& [name, type] : node.outputs) {
				outputTypes.push_back(ParseType(type));
			}
		} else {
			outputTypes.push_back(ParseType(node.type));
		}
		std::vector<InputTypeQuery> inputs;
		for (const ProceduralInput& in : node.inputs) {
			inputs.push_back({ in.name, ParseType(in.type) });
		}
		return ResolveNodeDef(node.nodetype, outputTypes, inputs);
	}

	namespace {

		[[noreturn]] void Fail(const ProceduralGraph& g, const std::string& where, const std::string& message) {
			throw std::invalid_argument("KHR_texture_procedurals graph '" + g.name + "' " + where + ": " + message);
		}

		// A literal of `type` from a procedural value: numbers per component (a scalar takes one), or text for a string.
		Value LiteralOf(const ProceduralGraph& g, const std::string& where, BaseType type, const ProceduralInput& in) {
			if (type == BaseType::String) {
				return Value::String(in.text);
			}
			if (type == BaseType::Integer || type == BaseType::Boolean) {
				if (in.value.size() != 1) {
					Fail(g, where, "a " + std::string(TypeName(type)) + " takes one value, not " + std::to_string(in.value.size()));
				}
				return type == BaseType::Integer ? Value::Integer(static_cast<int32_t>(in.value[0])) : Value::Boolean(in.value[0] != 0.0);
			}
			const uint32_t n = FloatComponents(type);
			if (n == 0) {
				Fail(g, where, std::string("values of type ") + TypeName(type) + " are not supported");
			}
			if (in.value.size() != n) {
				Fail(g, where, "a " + std::string(TypeName(type)) + " takes " + std::to_string(n) + " values, not " + std::to_string(in.value.size()));
			}
			Value v = Value::Of(type);
			for (uint32_t c = 0; c < n; ++c) {
				v.f[c] = in.value[c];
			}
			return v;
		}

		class Walker {
		public:
			Walker(MaterialGraphBuilder* b, const ProceduralGraph& g, const std::string& prefix) : m_b(b), m_g(g), m_prefix(prefix) {
				m_state.assign(g.nodes.size(), State::Unbuilt);
				m_ids.assign(g.nodes.size(), 0);
				m_defs.assign(g.nodes.size(), kInvalid);
			}

			ProceduralPort Output(std::string_view name) {
				const uint32_t k = m_g.OutputIndex(name);
				if (k == kInvalid) {
					Fail(m_g, "output '" + std::string(name) + "'", m_g.outputs.empty() ? "the graph has no outputs" : "no such output");
				}
				const ProceduralOutput& out = m_g.outputs[k];
				const std::string where = "output '" + out.name + "'";
				if (out.node >= 0) {
					const ProceduralPort p = NodeOutput(out.node, out.output, where);
					if (!out.type.empty() && ParseType(out.type) != p.type) {
						Fail(m_g, where, "declared " + out.type + ", its node gives " + TypeName(p.type));
					}
					return p;
				}
				if (!out.interfaceName.empty()) {
					const ProceduralInput& in = Interface(out.interfaceName, where);
					const BaseType type = ParseType(in.type);
					return { m_b->Constant(LiteralOf(m_g, where, type, in), m_prefix + out.name), type };
				}
				Fail(m_g, where, "connects to nothing");
			}

		private:
			enum class State : uint8_t { Unbuilt, Building, Built };

			const ProceduralInput& Interface(const std::string& name, const std::string& where) {
				for (const ProceduralInput& in : m_g.inputs) {
					if (in.name == name) {
						if (!in.hasValue) {
							Fail(m_g, where, "interface input '" + name + "' has no value");
						}
						return in;
					}
				}
				Fail(m_g, where, "no interface input '" + name + "'");
			}

			ProceduralPort NodeOutput(int32_t index, const std::string& output, const std::string& where) {
				if (index < 0 || static_cast<size_t>(index) >= m_g.nodes.size()) {
					Fail(m_g, where, "node index " + std::to_string(index) + " is out of range (" + std::to_string(m_g.nodes.size()) + " nodes)");
				}
				Build(static_cast<uint32_t>(index));
				const NodeDef& def = GetNodeDef(m_defs[index]);
				uint32_t k = 0;
				if (!output.empty()) {
					k = def.OutputIndex(output);
					if (k == kInvalid) {
						Fail(m_g, where, "node '" + m_g.nodes[index].name + "' (" + def.name + ") has no output '" + output + "'");
					}
				}
				return { MaterialGraphBuilder::Out(m_ids[index], k), def.outputs[k].type };
			}

			void Build(uint32_t index) {
				if (m_state[index] == State::Built) {
					return;
				}
				const ProceduralNode& node = m_g.nodes[index];
				const std::string where = "node " + std::to_string(index) + " '" + node.name + "'";
				if (m_state[index] == State::Building) {
					Fail(m_g, where, "a cycle through this node");
				}
				m_state[index] = State::Building;
				const NodeDefId id = ResolveProceduralNode(node);
				if (id == kInvalid) {
					Fail(m_g, where,
						node.nodedef.empty() ? "no definition of " + node.nodetype + " of type " + node.type + " with these inputs" : "no definition " + node.nodedef);
				}
				const NodeDef& def = GetNodeDef(id);
				if (def.cls != NodeDefClass::Primitive && def.cls != NodeDefClass::Provider) {
					Fail(m_g, where,
						def.name + " is not a value or geometric node; image nodes and brlib's nodes are not mapped from glTF (Materials_Cutover.md W130)");
				}
				std::vector<Arg> args;
				for (const ProceduralInput& in : node.inputs) {
					const uint32_t k = def.InputIndex(in.name);
					if (k == kInvalid) {
						Fail(m_g, where, def.name + " has no input '" + in.name + "'");
					}
					const BaseType type = def.inputs[k].type;
					const std::string at = where + " input '" + in.name + "'";
					if (!in.type.empty() && ParseType(in.type) != type) {
						Fail(m_g, at, "declared " + in.type + "; " + def.name + " takes " + TypeName(type));
					}
					const std::string_view name = def.inputs[k].name; // the table's storage outlives the call
					if (in.node >= 0) {
						const ProceduralPort p = NodeOutput(in.node, in.output, at);
						if (p.type != type) {
							Fail(m_g, at, std::string("connects a ") + TypeName(p.type) + " to a " + TypeName(type));
						}
						args.emplace_back(name, p.port);
					} else if (!in.interfaceName.empty()) {
						const ProceduralInput& bound = Interface(in.interfaceName, at);
						if (ParseType(bound.type) != type) {
							Fail(m_g, at, "interface input '" + bound.name + "' is a " + bound.type + "; " + def.name + " takes " + TypeName(type));
						}
						args.emplace_back(name, LiteralOf(m_g, at, type, bound));
					} else if (in.hasValue) {
						if (def.inputs[k].uniform && IsTextureHandle(type)) {
							Fail(m_g, at, "texture inputs are not mapped (W130)");
						}
						args.emplace_back(name, LiteralOf(m_g, at, type, in));
					}
					// Unset: the definition's default, as the MaterialX loader leaves it.
				}
				if (m_b) {
					try {
						m_ids[index] = m_b->NodeByDef(id, args, m_prefix + (node.name.empty() ? def.node + std::to_string(index) : node.name));
					} catch (const std::exception& e) {
						Fail(m_g, where, e.what());
					}
				}
				m_defs[index] = id;
				m_state[index] = State::Built;
			}

			MaterialGraphBuilder* m_b;
			const ProceduralGraph& m_g;
			std::string m_prefix;
			std::vector<State> m_state;
			std::vector<NodeId> m_ids;
			std::vector<NodeDefId> m_defs;
		};

	} // namespace

	ProceduralPort BuildProceduralOutput(MaterialGraphBuilder& b, const ProceduralGraph& graph, std::string_view output, const std::string& prefix) {
		return Walker(&b, graph, prefix).Output(output);
	}

	std::string CheckProceduralOutput(const ProceduralGraph& graph, std::string_view output) {
		try {
			MaterialGraphBuilder scratch("procedural check");
			Walker(&scratch, graph, {}).Output(output);
		} catch (const std::exception& e) {
			return e.what();
		}
		return {};
	}

} // namespace slab::mg
