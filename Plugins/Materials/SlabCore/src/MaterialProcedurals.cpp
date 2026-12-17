#include "SlabCore/MaterialProcedurals.h"

#include <algorithm>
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

	ProceduralTarget ResolveProceduralNode(const ProceduralNode& node) {
		ProceduralTarget target;
		if (!node.nodedef.empty()) {
			target.def = FindNodeDef(node.nodedef);
			target.function = target.def == kInvalid ? library::FindLibraryFunction(node.nodedef) : nullptr;
			return target;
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
		target.def = ResolveNodeDef(node.nodetype, outputTypes, inputs);
		target.function = target.def == kInvalid ? library::ResolveLibraryFunction(node.nodetype, outputTypes, inputs) : nullptr;
		return target;
	}

	namespace {

		// The colour space a node whose first output is `output` reads a file stated with `colorspace` in, as the MaterialX loader
		// takes it: the file's for a colour output (none: the working space), data otherwise. Null for a name no colour space has.
		std::optional<ColorSpace> FileColorSpaceFor(BaseType output, const std::string& colorspace) {
			if (output != BaseType::Color3 && output != BaseType::Color4) {
				return ColorSpace::Data;
			}
			if (colorspace.empty()) {
				return kWorkingColorSpace;
			}
			return ParseColorSpace(colorspace);
		}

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
			Walker(MaterialGraphBuilder* b, const ProceduralGraph& g, const std::string& prefix, bool network = false, const ProceduralValueSink& values = {})
				: m_b(b), m_g(g), m_prefix(prefix), m_values(values), m_context(network ? kNetworkContext : kProceduralContext) {
				m_state.assign(g.nodes.size(), State::Unbuilt);
				m_ids.assign(g.nodes.size(), 0);
				m_targets.assign(g.nodes.size(), {});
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
					const Value value = LiteralOf(m_context, m_g, where, type, in);
					if (m_values && FloatComponents(type) > 0) {
						return { m_values("i_" + in.name, value), type };
					}
					return { m_b->Constant(value, m_prefix + out.name), type };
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
				const Signature s = SignatureOf(m_targets[index]);
				size_t k = 0;
				if (!output.empty()) {
					while (k < s.outputs.size() && s.outputs[k].name != output) {
						++k;
					}
					if (k == s.outputs.size()) {
						Fail(m_context, m_g, where, "node '" + m_g.nodes[index].name + "' (" + std::string(s.name) + ") has no output '" + output + "'");
					}
				}
				return { MaterialGraphBuilder::Out(m_ids[index], static_cast<uint32_t>(k)), s.outputs[k].type };
			}

			// A target's ports, a node definition's or a library function's.
			struct Signature {
				std::string_view name;
				std::vector<library::LibraryFunctionPort> inputs, outputs;
				const library::LibraryFunctionPort* Input(std::string_view input) const {
					for (const auto& p : inputs) {
						if (p.name == input) return &p;
					}
					return nullptr;
				}
			};
			static Signature SignatureOf(const ProceduralTarget& target) {
				if (target.function) {
					return { target.function->definition, target.function->inputs, target.function->outputs };
				}
				const NodeDef& def = GetNodeDef(target.def);
				Signature s{ def.name, {}, {} };
				for (const NodeDefInput& in : def.inputs) {
					s.inputs.push_back({ in.name, in.type, in.uniform });
				}
				for (const NodeDefOutput& out : def.outputs) {
					s.outputs.push_back({ out.name, out.type, false });
				}
				return s;
			}

			// A stated value at an input: data through the sink (a float, vector or colour, or a file, at an input that may take a
			// connection; a file input may although it is uniform, as a function's filename parameter reaches an image), else a literal.
			void AddValue(std::vector<Arg>& args, std::string_view name, bool uniform, const std::string& valueName, Value value) {
				const bool data = value.type == BaseType::Filename || (FloatComponents(value.type) > 0 && !uniform);
				if (m_values && m_b && data) {
					args.emplace_back(name, m_values(valueName, value));
				} else {
					args.emplace_back(name, std::move(value));
				}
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
				const ProceduralTarget target = ResolveProceduralNode(node);
				if (!target) {
					Fail(m_context, m_g, where,
						node.nodedef.empty() ? "no definition of " + node.nodetype + " of type " + node.type + " with these inputs" : "no definition " + node.nodedef);
				}
				const Signature s = SignatureOf(target);
				const NodeDef* def = target.function ? nullptr : &GetNodeDef(target.def);
				if (def ? def->cls == NodeDefClass::Brlib : target.function->surface) {
					Fail(m_context, m_g, where, std::string(s.name) + " is not a node of values: a texture graph or network has no surface, external or material nodes but its shader");
				}
				const bool image = def ? def->cls == NodeDefClass::Texture : target.function->images;
				ColorSpace colorSpace = kWorkingColorSpace;
				if (def && (def->op == Op::Geomcolor || def->op == Op::Geompropvalue || def->op == Op::Geompropvalueuniform)) {
					colorSpace = ColorSpace::Data; // the stream's data as it is, as the loader reads a node without a colour space
				}
				std::vector<library::FileColorSpace> files; // a library function's file inputs' colour spaces
				std::vector<Arg> args;
				for (const ProceduralInput& in : node.inputs) {
					const library::LibraryFunctionPort* port = s.Input(in.name);
					if (!port) {
						Fail(m_context, m_g, where, std::string(s.name) + " has no input '" + in.name + "'");
					}
					const BaseType type = port->type;
					const std::string at = where + " input '" + in.name + "'";
					if (!in.type.empty() && ParseType(in.type) != type) {
						Fail(m_context, m_g, at, "declared " + in.type + "; " + std::string(s.name) + " takes " + TypeName(type));
					}
					const std::string_view name = port->name; // the signature outlives the call; Arg copies what it needs
					if (in.node >= 0) {
						const ProceduralPort p = NodeOutput(in.node, in.output, at);
						if (p.type != type) {
							Fail(m_context, m_g, at, std::string("connects a ") + TypeName(p.type) + " to a " + TypeName(type));
						}
						args.emplace_back(name, p.port);
						continue;
					}
					// A value, the input's own or an interface input's.
					const ProceduralInput* stated = &in;
					std::string valueName = "n" + std::to_string(index) + "_" + in.name;
					if (!in.interfaceName.empty()) {
						stated = &Interface(in.interfaceName, at);
						if (ParseType(stated->type) != type) {
							Fail(m_context, m_g, at, "interface input '" + stated->name + "' is a " + stated->type + "; " + std::string(s.name) + " takes " + TypeName(type));
						}
						valueName = "i_" + stated->name;
					} else if (!in.hasValue) {
						continue; // unset: the definition's default, as the MaterialX loader leaves it
					}
					if (type == BaseType::Filename) {
						if (!image) {
							Fail(m_context, m_g, at, "a texture input of a node that samples no image");
						}
						if (stated->text.empty() && !stated->value.empty()) {
							Fail(m_context, m_g, at, "names a texture by an index the importer did not resolve");
						}
						const std::optional<ColorSpace> file = FileColorSpaceFor(s.outputs.empty() ? BaseType::Invalid : s.outputs[0].type, stated->colorspace);
						if (!file) {
							Fail(m_context, m_g, at, "unknown colour space '" + stated->colorspace + "'");
						}
						if (def) {
							colorSpace = *file;
						} else {
							files.push_back({ name, *file });
						}
					}
					AddValue(args, name, port->uniform, valueName, LiteralOf(m_context, m_g, at, type, *stated));
				}
				if (m_b) {
					try {
						const std::string nodeName = m_prefix + (node.name.empty() ? (def ? def->node : std::string(target.function->node)) + std::to_string(index) : node.name);
						m_ids[index] = def ? m_b->NodeByDef(target.def, args, nodeName, colorSpace)
							: m_b->Call(library::LibraryFunction(*m_b, target.function->definition, files), args, nodeName);
					} catch (const std::exception& e) {
						Fail(m_context, m_g, where, e.what());
					}
				}
				m_targets[index] = target;
				m_state[index] = State::Built;
			}

			MaterialGraphBuilder* m_b;
			const ProceduralGraph& m_g;
			std::string m_prefix;
			ProceduralValueSink m_values;
			std::string_view m_context;
			std::vector<State> m_state;
			std::vector<NodeId> m_ids;
			std::vector<ProceduralTarget> m_targets;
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
				const SurfaceShaderInputDef* def = FindSurfaceShaderInput(kind, name, node.nodedef);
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
			if (kind == SurfaceShader::None) {
				Fail(m_context, m_g, where,
					"'" + node.nodedef + "' is not a standard surface shader (open_pbr_surface, standard_surface, gltf_pbr, UsdPreviewSurface)");
			}
			for (const ProceduralInput& in : node.inputs) {
				if (!FindSurfaceShaderInput(kind, in.name, node.nodedef)) {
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

	void VisitProceduralFiles(ProceduralGraph& graph, const std::function<void(ProceduralInput& file, ColorSpace colorSpace)>& visit) {
		for (ProceduralNode& node : graph.nodes) {
			const ProceduralTarget target = ResolveProceduralNode(node);
			if (!target) {
				continue;
			}
			const auto inputType = [&](const std::string& name) {
				if (target.function) {
					for (const library::LibraryFunctionPort& port : target.function->inputs) {
						if (port.name == name) return port.type;
					}
					return BaseType::Invalid;
				}
				const NodeDef& def = GetNodeDef(target.def);
				const uint32_t k = def.InputIndex(name);
				return k == kInvalid ? BaseType::Invalid : def.inputs[k].type;
			};
			BaseType output = BaseType::Invalid;
			if (target.function) {
				if (!target.function->outputs.empty()) output = target.function->outputs[0].type;
			} else if (!GetNodeDef(target.def).outputs.empty()) {
				output = GetNodeDef(target.def).outputs[0].type;
			}
			for (ProceduralInput& in : node.inputs) {
				if (in.node >= 0 || inputType(in.name) != BaseType::Filename) {
					continue;
				}
				if (!in.interfaceName.empty()) {
					const auto bound = std::find_if(graph.inputs.begin(), graph.inputs.end(), [&](const ProceduralInput& i) { return i.name == in.interfaceName; });
					if (bound == graph.inputs.end() || !bound->hasValue) continue;
					in.interfaceName.clear();
					in.hasValue = true;
					in.value = bound->value;
					in.text = bound->text;
					in.colorspace = bound->colorspace;
				}
				if (in.hasValue) {
					visit(in, FileColorSpaceFor(output, in.colorspace).value_or(ColorSpace::Data));
				}
			}
		}
	}

	ProceduralPort BuildProceduralOutput(MaterialGraphBuilder& b, const ProceduralGraph& graph, std::string_view output, const std::string& prefix,
		const ProceduralValueSink& values) {
		return Walker(&b, graph, prefix, false, values).Output(output);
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
