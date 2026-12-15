#include "SlabCore/MaterialFold.h"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "SlabCore/MaterialNodeDefs.h"

namespace slab::mg {

	namespace {

		// Appends nodes to a new body of `graph` (literals go to the graph's shared list).
		struct BodyWriter {
			MaterialGraph& graph;
			GraphBody out;

			Input Literal(Value v) {
				graph.literals.push_back(std::move(v));
				Input in;
				in.source = InputSource::Literal;
				in.literal = static_cast<uint32_t>(graph.literals.size() - 1);
				return in;
			}
			static Input Connect(Port p) {
				Input in;
				in.source = InputSource::Connection;
				in.port = p;
				return in;
			}

			NodeId Append(const Node& proto, std::vector<Input> inputs, std::vector<ValueType> outputs) {
				Node n = proto;
				n.firstInput = static_cast<uint32_t>(out.inputs.size());
				n.inputCount = static_cast<uint32_t>(inputs.size());
				n.firstOutput = static_cast<uint32_t>(out.outputTypes.size());
				n.outputCount = static_cast<uint32_t>(outputs.size());
				out.inputs.insert(out.inputs.end(), inputs.begin(), inputs.end());
				out.outputTypes.insert(out.outputTypes.end(), outputs.begin(), outputs.end());
				const NodeId id = static_cast<NodeId>(out.nodes.size());
				out.nodes.push_back(std::move(n));
				std::vector<ValueType> inferred;
				std::string error;
				if (InferOutputTypes(graph, out, id, inferred, error)) {
					for (uint32_t k = 0; k < inferred.size() && k < out.nodes[id].outputCount; ++k) {
						out.outputTypes[out.nodes[id].firstOutput + k] = inferred[k];
					}
				}
				return id;
			}

			// A node of definition `nodedef` with the named inputs set and the others at the definition's defaults.
			Port Def(NodeClass cls, std::string_view nodedef, std::initializer_list<std::pair<std::string_view, Input>> args, std::string name) {
				const NodeDefId id = FindNodeDef(nodedef);
				if (id == kInvalid) {
					throw std::logic_error("ExpandFolds: no node definition " + std::string(nodedef));
				}
				const NodeDef& def = GetNodeDef(id);
				std::vector<Input> inputs;
				for (const NodeDefInput& in : def.inputs) {
					inputs.push_back(Literal(in.defaultValue));
				}
				for (const auto& [input, value] : args) {
					const uint32_t k = def.InputIndex(input);
					if (k == kInvalid) {
						throw std::logic_error("ExpandFolds: " + def.name + " has no input " + std::string(input));
					}
					inputs[k] = value;
				}
				std::vector<ValueType> outputs;
				for (const NodeDefOutput& o : def.outputs) {
					outputs.push_back(ValueType{ o.type });
				}
				Node n;
				n.cls = cls;
				n.def = id;
				n.name = std::move(name);
				return { Append(n, std::move(inputs), std::move(outputs)), 0 };
			}
			Port Value(std::string_view nodedef, std::initializer_list<std::pair<std::string_view, Input>> args, std::string name) {
				return Def(NodeClass::Value, nodedef, args, std::move(name));
			}
			Input Float(double v) { return Literal(slab::mg::Value::Float(v)); }
		};

		bool ExpandsFold(const MaterialGraph& graph, const GraphBody& body, NodeId id, FoldExpansion which) {
			if (body.nodes[id].cls != NodeClass::Fold) {
				return false;
			}
			if (which == FoldExpansion::All) {
				return true;
			}
			const Input& combine = graph.InputsOf(body, id)[kFoldInputCombine];
			return combine.source == InputSource::Literal && ParseFoldCombine(graph.literals[combine.literal].s) == FoldCombine::Exact;
		}

		// Writes fold `id` of `body` unrolled; returns the ports of its outputs (the function's, in order).
		std::vector<Port> WriteFold(BodyWriter& w, const GraphBody& body, NodeId id, const std::vector<Input>& in) {
			MaterialGraph& graph = w.graph;
			const Node& fold = body.nodes[id];
			const GraphFunction& f = graph.functions[fold.def];
			const std::string base = fold.name;
			const auto literalOf = [&](uint32_t k) -> const slab::mg::Value& {
				if (in[k].source != InputSource::Literal) {
					throw std::logic_error("ExpandFolds: fold " + base + " has a connected uniform input");
				}
				return graph.literals[in[k].literal];
			};
			const std::optional<FoldCombine> parsed = ParseFoldCombine(literalOf(kFoldInputCombine).s);
			if (!parsed) {
				throw std::logic_error("ExpandFolds: fold " + base + " has an unknown combine");
			}
			const FoldCombine combine = *parsed;
			const int32_t max = std::clamp(literalOf(kFoldInputMax).i, 0, kFoldMaxLimit);
			uint32_t indexParameter = kInvalid, outOutput = kInvalid, auxOutput = kInvalid;
			for (uint32_t p = 0; p < f.parameters.size(); ++p) {
				if (f.parameters[p].name == "index") {
					indexParameter = p;
				}
			}
			for (uint32_t o = 0; o < f.outputs.size(); ++o) {
				if (f.outputs[o].name == "out") {
					outOutput = o;
				} else if (f.outputs[o].name == (combine == FoldCombine::Argmax ? "key" : "weight")) {
					auxOutput = o;
				}
			}
			if (outOutput == kInvalid || (combine != FoldCombine::Sum && auxOutput == kInvalid)) {
				throw std::logic_error("ExpandFolds: fold " + base + "'s body lacks the outputs its combine needs");
			}
			const ValueType outType = f.outputs[outOutput].type;
			const std::string typeName = TypeName(outType.base);

			// n as a float: element i is active where n > i + 0.5 (count beyond max reaches no further element).
			const Port countF = w.Value("ND_convert_integer_float", { { "in", in[kFoldInputCount] } }, base + ".count_f");
			std::vector<Port> calls;
			std::vector<Port> active;
			for (int32_t i = 0; i < max; ++i) {
				std::vector<Input> args(in.begin() + kFoldInputArguments, in.end());
				if (indexParameter < args.size()) {
					args[indexParameter] = w.Literal(slab::mg::Value::Integer(i));
				}
				std::vector<ValueType> outputs;
				for (const FunctionOutput& o : f.outputs) {
					outputs.push_back(o.type);
				}
				Node call;
				call.cls = NodeClass::Call;
				call.def = fold.def;
				call.name = base + "." + std::to_string(i);
				calls.push_back({ w.Append(call, std::move(args), std::move(outputs)), 0 });
				active.push_back(w.Value("ND_ifgreater_float",
					{ { "value1", BodyWriter::Connect(countF) }, { "value2", w.Float(i + 0.5) }, { "in1", w.Float(1.0) }, { "in2", w.Float(0.0) } },
					base + ".active" + std::to_string(i)));
			}
			const auto element = [&](int32_t i, uint32_t output) { return BodyWriter::Connect({ calls[i].node, output }); };
			const auto result = [&](Port out, Port aux) {
				std::vector<Port> ports;
				for (uint32_t o = 0; o < f.outputs.size(); ++o) {
					ports.push_back(o == outOutput ? out : aux);
				}
				return ports;
			};

			if (combine == FoldCombine::Sum) {
				Input acc = in[kFoldInputDefault];
				for (int32_t i = 0; i < max; ++i) {
					const Port added = w.Value("ND_add_" + typeName, { { "in1", acc }, { "in2", element(i, outOutput) } }, base + ".sum" + std::to_string(i));
					acc = BodyWriter::Connect(w.Value("ND_ifgreater_" + typeName,
						{ { "value1", BodyWriter::Connect(countF) }, { "value2", w.Float(i + 0.5) }, { "in1", BodyWriter::Connect(added) }, { "in2", acc } },
						base + ".acc" + std::to_string(i)));
				}
				Port out = acc.source == InputSource::Connection ? acc.port : w.Value("ND_constant_" + typeName, { { "value", acc } }, base + ".out");
				return result(out, out);
			}
			if (combine == FoldCombine::Argmax) {
				Input best = in[kFoldInputDefault];
				Input bestKey = w.Float(0.0);
				Input has = w.Float(0.0);
				for (int32_t i = 0; i < max; ++i) {
					const std::string k = std::to_string(i);
					const Port greater = w.Value("ND_ifgreater_float",
						{ { "value1", element(i, auxOutput) }, { "value2", bestKey }, { "in1", w.Float(1.0) }, { "in2", w.Float(0.0) } }, base + ".greater" + k);
					const Port first = w.Value("ND_ifgreater_float",
						{ { "value1", has }, { "value2", w.Float(0.5) }, { "in1", BodyWriter::Connect(greater) }, { "in2", w.Float(1.0) } }, base + ".first" + k);
					const Port take = w.Value("ND_multiply_float", { { "in1", BodyWriter::Connect(first) }, { "in2", BodyWriter::Connect(active[i]) } }, base + ".take" + k);
					best = BodyWriter::Connect(w.Value("ND_ifgreater_" + typeName,
						{ { "value1", BodyWriter::Connect(take) }, { "value2", w.Float(0.5) }, { "in1", element(i, outOutput) }, { "in2", best } }, base + ".best" + k));
					bestKey = BodyWriter::Connect(w.Value("ND_ifgreater_float",
						{ { "value1", BodyWriter::Connect(take) }, { "value2", w.Float(0.5) }, { "in1", element(i, auxOutput) }, { "in2", bestKey } }, base + ".key" + k));
					has = BodyWriter::Connect(w.Value("ND_max_float", { { "in1", has }, { "in2", BodyWriter::Connect(take) } }, base + ".has" + k));
				}
				const Port out = best.source == InputSource::Connection ? best.port : w.Value("ND_constant_" + typeName, { { "value", best } }, base + ".out");
				const Port key = bestKey.source == InputSource::Connection ? bestKey.port : w.Value("ND_constant_float", { { "value", bestKey } }, base + ".key");
				return result(out, key);
			}

			// Mixes: c_i = max(w_i, 0) / max(1, W) over the active elements, the default's max(0, 1 - W) / max(1, W).
			std::vector<Port> clamped;
			Input total = w.Float(0.0);
			for (int32_t i = 0; i < max; ++i) {
				const std::string k = std::to_string(i);
				const Port positive = w.Value("ND_max_float", { { "in1", element(i, auxOutput) }, { "in2", w.Float(0.0) } }, base + ".positive" + k);
				clamped.push_back(w.Value("ND_multiply_float", { { "in1", BodyWriter::Connect(positive) }, { "in2", BodyWriter::Connect(active[i]) } }, base + ".w" + k));
				total = BodyWriter::Connect(w.Value("ND_add_float", { { "in1", total }, { "in2", BodyWriter::Connect(clamped.back()) } }, base + ".total" + k));
			}
			const Port totalPort = total.source == InputSource::Connection ? total.port : w.Value("ND_constant_float", { { "value", total } }, base + ".total");
			const Port norm = w.Value("ND_max_float", { { "in1", BodyWriter::Connect(totalPort) }, { "in2", w.Float(1.0) } }, base + ".norm");
			const Port rest = w.Value("ND_subtract_float", { { "in1", w.Float(1.0) }, { "in2", BodyWriter::Connect(totalPort) } }, base + ".rest");
			const Port restClamped = w.Value("ND_max_float", { { "in1", BodyWriter::Connect(rest) }, { "in2", w.Float(0.0) } }, base + ".rest_clamped");
			const Port fill = w.Value("ND_divide_float", { { "in1", BodyWriter::Connect(restClamped) }, { "in2", BodyWriter::Connect(norm) } }, base + ".fill");
			const Input& def = in[kFoldInputDefault];
			const bool emptyDefault = def.source == InputSource::Literal;
			const bool parameter = combine == FoldCombine::Parameter;
			const slab::mg::Value mode = slab::mg::Value::String(parameter ? "parameter" : "exact");
			const auto mixInto = [&](Input bg, Input fg, Port m, const std::string& name) {
				return BodyWriter::Connect(w.Def(NodeClass::Mix, "ND_br_mix", { { "bg", bg }, { "fg", fg }, { "mix", BodyWriter::Connect(m) }, { "mode", w.Literal(mode) } }, name));
			};
			// The elements in order: element i at c_i / C_i, C_i the coefficients so far. A parameter chain starts at element 0
			// (a parameter mix with the empty surface would mix exactly); an exact one at the empty surface.
			Input acc = w.Literal(slab::mg::Value::EmptySurface());
			Input so = w.Float(0.0);
			int32_t from = 0;
			if (parameter && max > 0) {
				acc = element(0, outOutput);
				so = BodyWriter::Connect(w.Value("ND_divide_float", { { "in1", BodyWriter::Connect(clamped[0]) }, { "in2", BodyWriter::Connect(norm) } }, base + ".c0"));
				from = 1;
			}
			for (int32_t i = from; i < max; ++i) {
				const std::string k = std::to_string(i);
				const Port c = w.Value("ND_divide_float", { { "in1", BodyWriter::Connect(clamped[i]) }, { "in2", BodyWriter::Connect(norm) } }, base + ".c" + k);
				so = BodyWriter::Connect(w.Value("ND_add_float", { { "in1", so }, { "in2", BodyWriter::Connect(c) } }, base + ".so" + k));
				const Port safe = w.Value("ND_max_float", { { "in1", so }, { "in2", w.Float(1e-30) } }, base + ".so_safe" + k);
				const Port m = w.Value("ND_divide_float", { { "in1", BodyWriter::Connect(c) }, { "in2", BodyWriter::Connect(safe) } }, base + ".m" + k);
				acc = mixInto(acc, element(i, outOutput), m, base + ".mix" + k);
			}
			// The default last, at fill (the coefficients and fill sum to 1). A parameter fold without one covers min(1, W).
			if (parameter && emptyDefault) {
				if (max > 0) {
					const Port coverage = w.Value("ND_min_float", { { "in1", BodyWriter::Connect(totalPort) }, { "in2", w.Float(1.0) } }, base + ".coverage");
					acc = BodyWriter::Connect(w.Def(NodeClass::Weight, "ND_br_weight", { { "in", acc }, { "weight", BodyWriter::Connect(coverage) } }, base + ".weight"));
				}
			} else if (parameter && max == 0) {
				acc = def;
			} else {
				acc = mixInto(acc, def, fill, base + ".mix_default");
			}
			Port out;
			if (acc.source == InputSource::Connection) {
				out = acc.port;
			} else {
				// No element and an empty default: the empty surface, as a weight of nothing.
				out = w.Def(NodeClass::Weight, "ND_br_weight", { { "in", acc }, { "weight", w.Float(0.0) } }, base + ".out");
			}
			return result(out, totalPort);
		}

		struct Remap {
			std::vector<std::vector<Port>> map;
		};

		Remap BuildRemap(MaterialGraph& scratch, const GraphBody& body, FoldExpansion which, GraphBody& out) {
			BodyWriter w{ scratch, {} };
			Remap r;
			r.map.resize(body.nodes.size());
			for (NodeId id = 0; id < body.nodes.size(); ++id) {
				const Node& n = body.nodes[id];
				std::vector<Input> inputs(scratch.InputsOf(body, id).begin(), scratch.InputsOf(body, id).end());
				for (Input& in : inputs) {
					if (in.source == InputSource::Connection) {
						in.port = r.map[in.port.node][in.port.output];
					}
				}
				if (ExpandsFold(scratch, body, id, which)) {
					r.map[id] = WriteFold(w, body, id, inputs);
					continue;
				}
				std::vector<ValueType> outputs(body.outputTypes.begin() + n.firstOutput, body.outputTypes.begin() + n.firstOutput + n.outputCount);
				const NodeId copy = w.Append(n, std::move(inputs), std::move(outputs));
				for (uint32_t o = 0; o < n.outputCount; ++o) {
					r.map[id].push_back({ copy, o });
				}
			}
			out = std::move(w.out);
			return r;
		}

		bool BodyHasFold(const MaterialGraph& graph, const GraphBody& body, FoldExpansion which) {
			for (NodeId id = 0; id < body.nodes.size(); ++id) {
				if (ExpandsFold(graph, body, id, which)) {
					return true;
				}
			}
			return false;
		}

		Port Mapped(const Remap& r, Port p) { return p.Valid() ? r.map[p.node][p.output] : p; }

	} // namespace

	bool HasFolds(const MaterialGraph& graph) {
		if (BodyHasFold(graph, graph.body, FoldExpansion::All)) {
			return true;
		}
		for (const GraphFunction& f : graph.functions) {
			if (BodyHasFold(graph, f.body, FoldExpansion::All)) {
				return true;
			}
		}
		return false;
	}

	MaterialGraph ExpandFolds(const MaterialGraph& graph, FoldExpansion which) {
		MaterialGraph g = graph;
		// A declaration names its node: renumbered with its body.
		const auto remapDeclarations = [&](uint32_t function, const Remap& r) {
			for (ExternalDecl& e : g.externals) {
				if (e.function == function && e.node < r.map.size() && !r.map[e.node].empty()) {
					e.node = r.map[e.node][0].node;
				}
			}
		};
		for (uint32_t fi = 0; fi < g.functions.size(); ++fi) {
			GraphFunction& f = g.functions[fi];
			if (!BodyHasFold(g, f.body, which)) {
				continue;
			}
			const GraphBody body = f.body;
			GraphBody out;
			const Remap r = BuildRemap(g, body, which, out);
			g.functions[fi].body = std::move(out);
			for (FunctionOutput& o : g.functions[fi].outputs) {
				o.port = Mapped(r, o.port);
			}
			remapDeclarations(fi, r);
		}
		if (BodyHasFold(g, g.body, which)) {
			const GraphBody body = g.body;
			GraphBody out;
			const Remap r = BuildRemap(g, body, which, out);
			g.body = std::move(out);
			remapDeclarations(kInvalid, r);
			MaterialOutputs& o = g.outputs;
			o.surface = Mapped(r, o.surface);
			o.coverage = Mapped(r, o.coverage);
			o.alphaCutoff = Mapped(r, o.alphaCutoff);
			o.displacement = Mapped(r, o.displacement);
			o.occlusion = Mapped(r, o.occlusion);
			for (BlendExport& b : o.blend) {
				b.port = Mapped(r, b.port);
			}
		}
		return g;
	}

} // namespace slab::mg
