#include "SlabCore/MaterialProcedurals.h"

#include <optional>
#include <stdexcept>

#include "SlabCore/MaterialNodeDefs.h"
#include "SlabCore/MaterialSurfaceShaders.h"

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

		constexpr std::string_view kProceduralContext = "KHR_texture_procedurals graph";
		constexpr std::string_view kNetworkContext = "material network";

		[[noreturn]] void Fail(std::string_view context, const ProceduralGraph& g, const std::string& where, const std::string& message) {
			throw std::invalid_argument(std::string(context) + " '" + g.name + "' " + where + ": " + message);
		}

		// A literal of `type` from a procedural value: numbers per component (a scalar takes one), or text for a string.
		Value LiteralOf(std::string_view context, const ProceduralGraph& g, const std::string& where, BaseType type, const ProceduralInput& in) {
			if (type == BaseType::String) {
				return Value::String(in.text);
			}
			if (type == BaseType::Filename) {
				return Value::Filename(in.text);
			}
			if (type == BaseType::Integer || type == BaseType::Boolean) {
				if (in.value.size() != 1) {
					Fail(context, g, where, "a " + std::string(TypeName(type)) + " takes one value, not " + std::to_string(in.value.size()));
				}
				return type == BaseType::Integer ? Value::Integer(static_cast<int32_t>(in.value[0])) : Value::Boolean(in.value[0] != 0.0);
			}
			const uint32_t n = FloatComponents(type);
			if (n == 0) {
				Fail(context, g, where, std::string("values of type ") + TypeName(type) + " are not supported");
			}
			if (in.value.size() != n) {
				Fail(context, g, where, "a " + std::string(TypeName(type)) + " takes " + std::to_string(n) + " values, not " + std::to_string(in.value.size()));
			}
			Value v = Value::Of(type);
			for (uint32_t c = 0; c < n; ++c) {
				v.f[c] = in.value[c];
			}
			return v;
		}

		class Walker {
		public:
			Walker(MaterialGraphBuilder* b, const ProceduralGraph& g, const std::string& prefix, bool network = false)
				: m_b(b), m_g(g), m_prefix(prefix), m_network(network), m_context(network ? kNetworkContext : kProceduralContext) {
				m_state.assign(g.nodes.size(), State::Unbuilt);
				m_ids.assign(g.nodes.size(), 0);
				m_defs.assign(g.nodes.size(), kInvalid);
			}

			ProceduralPort Output(std::string_view name) {
				const uint32_t k = m_g.OutputIndex(name);
				if (k == kInvalid) {
					Fail(m_context, m_g, "output '" + std::string(name) + "'", m_g.outputs.empty() ? "the graph has no outputs" : "no such output");
				}
				const ProceduralOutput& out = m_g.outputs[k];
				const std::string where = "output '" + out.name + "'";
				if (out.node >= 0) {
					const ProceduralPort p = NodeOutput(out.node, out.output, where);
					if (!out.type.empty() && ParseType(out.type) != p.type) {
						Fail(m_context, m_g, where, "declared " + out.type + ", its node gives " + TypeName(p.type));
					}
					return p;
				}
				if (!out.interfaceName.empty()) {
					const ProceduralInput& in = Interface(out.interfaceName, where);
					const BaseType type = ParseType(in.type);
					return { m_b->Constant(LiteralOf(m_context, m_g, where, type, in), m_prefix + out.name), type };
				}
				Fail(m_context, m_g, where, "connects to nothing");
			}

			// The surface shader node `index` (BuildSurfaceNetwork).
			void Surface(uint32_t index, std::set<std::string>* read);

		private:
			enum class State : uint8_t { Unbuilt, Building, Built };
			friend struct NetworkShaderInputs;

			const ProceduralInput& Interface(const std::string& name, const std::string& where) {
				for (const ProceduralInput& in : m_g.inputs) {
					if (in.name == name) {
						if (!in.hasValue) {
							Fail(m_context, m_g, where, "interface input '" + name + "' has no value");
						}
						return in;
					}
				}
				Fail(m_context, m_g, where, "no interface input '" + name + "'");
			}

			ProceduralPort NodeOutput(int32_t index, const std::string& output, const std::string& where) {
				if (index < 0 || static_cast<size_t>(index) >= m_g.nodes.size()) {
					Fail(m_context, m_g, where, "node index " + std::to_string(index) + " is out of range (" + std::to_string(m_g.nodes.size()) + " nodes)");
				}
				Build(static_cast<uint32_t>(index));
				const NodeDef& def = GetNodeDef(m_defs[index]);
				uint32_t k = 0;
				if (!output.empty()) {
					k = def.OutputIndex(output);
					if (k == kInvalid) {
						Fail(m_context, m_g, where, "node '" + m_g.nodes[index].name + "' (" + def.name + ") has no output '" + output + "'");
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
					Fail(m_context, m_g, where, "a cycle through this node");
				}
				m_state[index] = State::Building;
				const NodeDefId id = ResolveProceduralNode(node);
				if (id == kInvalid) {
					Fail(m_context, m_g, where,
						node.nodedef.empty() ? "no definition of " + node.nodetype + " of type " + node.type + " with these inputs" : "no definition " + node.nodedef);
				}
				const NodeDef& def = GetNodeDef(id);
				const bool image = m_network && def.cls == NodeDefClass::Texture;
				if (def.cls != NodeDefClass::Primitive && def.cls != NodeDefClass::Provider && !image) {
					Fail(m_context, m_g, where,
						m_network ? def.name + " is not a value, geometric or image node; brlib's nodes are not mapped in material networks"
								  : def.name + " is not a value or geometric node; image nodes and brlib's nodes are not mapped from glTF (Materials_Cutover.md W130)");
				}
				// An image's colour space, as the MaterialX loader takes it: its file's for a colour output (none: the working
				// space), data otherwise.
				ColorSpace colorSpace = kWorkingColorSpace;
				if (def.op == Op::Geomcolor || def.op == Op::Geompropvalue || def.op == Op::Geompropvalueuniform) {
					colorSpace = ColorSpace::Data; // the stream's data as it is, as the loader reads a node without a colour space
				}
				std::vector<Arg> args;
				for (const ProceduralInput& in : node.inputs) {
					const uint32_t k = def.InputIndex(in.name);
					if (k == kInvalid) {
						Fail(m_context, m_g, where, def.name + " has no input '" + in.name + "'");
					}
					const BaseType type = def.inputs[k].type;
					const std::string at = where + " input '" + in.name + "'";
					if (!in.type.empty() && ParseType(in.type) != type) {
						Fail(m_context, m_g, at, "declared " + in.type + "; " + def.name + " takes " + TypeName(type));
					}
					const std::string_view name = def.inputs[k].name; // the table's storage outlives the call
					if (in.node >= 0) {
						const ProceduralPort p = NodeOutput(in.node, in.output, at);
						if (p.type != type) {
							Fail(m_context, m_g, at, std::string("connects a ") + TypeName(p.type) + " to a " + TypeName(type));
						}
						args.emplace_back(name, p.port);
					} else if (!in.interfaceName.empty()) {
						const ProceduralInput& bound = Interface(in.interfaceName, at);
						if (ParseType(bound.type) != type) {
							Fail(m_context, m_g, at, "interface input '" + bound.name + "' is a " + bound.type + "; " + def.name + " takes " + TypeName(type));
						}
						args.emplace_back(name, LiteralOf(m_context, m_g, at, type, bound));
					} else if (in.hasValue) {
						if (image && type == BaseType::Filename) {
							const BaseType out = def.outputs.empty() ? BaseType::Invalid : def.outputs[0].type;
							if (out != BaseType::Color3 && out != BaseType::Color4) {
								colorSpace = ColorSpace::Data;
							} else if (!in.colorspace.empty()) {
								const std::optional<ColorSpace> cs = ParseColorSpace(in.colorspace);
								if (!cs) {
									Fail(m_context, m_g, at, "unknown colour space '" + in.colorspace + "'");
								}
								colorSpace = *cs;
							}
						} else if (def.inputs[k].uniform && IsTextureHandle(type)) {
							Fail(m_context, m_g, at, "texture inputs are not mapped (W130)");
						}
						args.emplace_back(name, LiteralOf(m_context, m_g, at, type, in));
					}
					// Unset: the definition's default, as the MaterialX loader leaves it.
				}
				if (m_b) {
					try {
						m_ids[index] = m_b->NodeByDef(id, args, m_prefix + (node.name.empty() ? def.node + std::to_string(index) : node.name), colorSpace);
					} catch (const std::exception& e) {
						Fail(m_context, m_g, where, e.what());
					}
				}
				m_defs[index] = id;
				m_state[index] = State::Built;
			}

			MaterialGraphBuilder* m_b;
			const ProceduralGraph& m_g;
			std::string m_prefix;
			bool m_network = false;
			std::string_view m_context;
			std::vector<State> m_state;
			std::vector<NodeId> m_ids;
			std::vector<NodeDefId> m_defs;
		};

		// The surface shader's inputs from the network (MaterialSurfaceShaders.h): a link, an interface input, a value, else the
		// definition's default (its value, or its default geometric property as a connection, as the loader resolves it).
		struct NetworkShaderInputs final : SurfaceShaderInputs {
			Walker& w;
			const ProceduralNode& node;
			SurfaceShader kind;
			NetworkShaderInputs(Walker& walker, const ProceduralNode& n, SurfaceShader k) : w(walker), node(n), kind(k) {}

			static Value Parse(BaseType type, std::string_view text) {
				Value v = Value::Of(type);
				if (type == BaseType::Integer) {
					v.i = std::stoi(std::string(text));
					return v;
				}
				if (type == BaseType::Boolean) {
					v.b = text == "true";
					return v;
				}
				std::string rest(text);
				for (uint32_t c = 0; c < FloatComponents(type); ++c) {
					size_t used = 0;
					v.f[c] = std::stod(rest, &used);
					const size_t comma = rest.find(',', used);
					rest = comma == std::string::npos ? std::string() : rest.substr(comma + 1);
				}
				return v;
			}

			SurfaceShaderInput Get(const std::string& name, BaseType type) override {
				const std::string at = "shader '" + node.name + "' input '" + name + "'";
				SurfaceShaderInput r;
				for (const ProceduralInput& in : node.inputs) {
					if (in.name != name) {
						continue;
					}
					if (!in.type.empty() && ParseType(in.type) != type) {
						Fail(w.m_context, w.m_g, at, "declared " + in.type + "; " + std::string(SurfaceShaderNodeDef(kind)) + " takes " + TypeName(type));
					}
					if (in.node >= 0) {
						const ProceduralPort p = w.NodeOutput(in.node, in.output, at);
						if (p.type != type) {
							Fail(w.m_context, w.m_g, at, std::string("connects a ") + TypeName(p.type) + " to a " + TypeName(type));
						}
						r.kind = SurfaceShaderInput::Kind::Connected;
						r.port = p.port;
						return r;
					}
					if (!in.interfaceName.empty()) {
						const ProceduralInput& bound = w.Interface(in.interfaceName, at);
						r.kind = SurfaceShaderInput::Kind::Literal;
						r.value = LiteralOf(w.m_context, w.m_g, at, type, bound);
						return r;
					}
					if (in.hasValue) {
						r.kind = SurfaceShaderInput::Kind::Literal;
						r.value = LiteralOf(w.m_context, w.m_g, at, type, in);
						return r;
					}
				}
				const SurfaceShaderInputDef* def = FindSurfaceShaderInput(kind, name);
				if (!def) {
					return r;
				}
				if (!def->defaultGeomprop.empty()) {
					r.kind = SurfaceShaderInput::Kind::Connected;
					r.port = w.m_b->Geomprop(def->defaultGeomprop);
				} else if (!def->value.empty()) {
					r.kind = SurfaceShaderInput::Kind::Literal;
					r.value = Parse(type, def->value);
				}
				return r;
			}
			Port Materialize(const SurfaceShaderInput& in, BaseType type, const std::string&) override {
				switch (in.kind) {
				case SurfaceShaderInput::Kind::Connected: return in.port;
				case SurfaceShaderInput::Kind::Literal: return w.m_b->Constant(in.value);
				case SurfaceShaderInput::Kind::Unset: break;
				}
				return w.m_b->Constant(Value::Of(type));
			}
		};

		void Walker::Surface(uint32_t index, std::set<std::string>* read) {
			if (index >= m_g.nodes.size()) {
				Fail(m_context, m_g, "shader", "node index " + std::to_string(index) + " is out of range (" + std::to_string(m_g.nodes.size()) + " nodes)");
			}
			const ProceduralNode& node = m_g.nodes[index];
			const std::string where = "shader '" + node.name + "'";
			const SurfaceShader kind = RecogniseSurfaceShader(node.nodedef);
			if (kind == SurfaceShader::None || kind == SurfaceShader::StandardSurface) {
				Fail(m_context, m_g, where,
					kind == SurfaceShader::StandardSurface ? "standard_surface is not mapped in material networks (Materials_Cutover.md W137)"
														   : "'" + node.nodedef + "' is not a standard surface shader (open_pbr_surface, gltf_pbr, UsdPreviewSurface)");
			}
			for (const ProceduralInput& in : node.inputs) {
				if (!FindSurfaceShaderInput(kind, in.name)) {
					Fail(m_context, m_g, where, "input '" + in.name + "' is not one the mapping reads from " + node.nodedef);
				}
			}
			NetworkShaderInputs inputs(*this, node, kind);
			try {
				BuildSurfaceShader(*m_b, kind, node.name, inputs, read);
			} catch (const std::invalid_argument&) {
				throw;
			} catch (const std::exception& e) {
				Fail(m_context, m_g, where, e.what());
			}
		}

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

namespace slab::mg {

	void BuildSurfaceNetwork(MaterialGraphBuilder& b, const ProceduralGraph& network, uint32_t shaderNode, std::set<std::string>* read) {
		Walker(&b, network, {}, true).Surface(shaderNode, read);
	}

	std::string CheckSurfaceNetwork(const ProceduralGraph& network, uint32_t shaderNode) {
		try {
			MaterialGraphBuilder scratch("network check");
			Walker(&scratch, network, {}, true).Surface(shaderNode, nullptr);
		} catch (const std::exception& e) {
			return e.what();
		}
		return {};
	}

} // namespace slab::mg
