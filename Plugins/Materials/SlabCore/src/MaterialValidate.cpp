#include "SlabCore/MaterialValidate.h"

#include <algorithm>

namespace slab::mg {

	namespace {

		struct ExpectedInput {
			BaseType type = BaseType::Invalid;
			bool uniform = false;
			const std::vector<std::string>* enumValues = nullptr;
		};

		class Validator {
		public:
			Validator(const MaterialGraph& graph, std::vector<Diagnostic>& out) : m_graph(graph), m_out(out), m_slices(AnalyzeSlices(graph)) {}

			void Run() {
				Body(kInvalid);
				for (uint32_t f = 0; f < m_graph.functions.size(); ++f) {
					Body(f);
				}
				Externals();
				Outputs();
			}

		private:
			void Report(Severity severity, DiagnosticCode code, uint32_t function, NodeId node, uint32_t input, std::string message) {
				Diagnostic d;
				d.severity = severity;
				d.code = code;
				d.function = function;
				d.node = node;
				d.input = input;
				const GraphBody& body = m_graph.Body(function);
				if (node != kInvalid && node < body.nodes.size()) {
					d.nodeName = body.nodes[node].name;
				}
				d.message = std::move(message);
				m_out.push_back(std::move(d));
			}
			void Error(DiagnosticCode code, uint32_t function, NodeId node, uint32_t input, std::string message) {
				Report(Severity::Error, code, function, node, input, std::move(message));
			}

			// The definition behind a node, or a diagnostic and false.
			bool DefinitionValid(uint32_t function, NodeId id) {
				const Node& n = m_graph.Body(function).nodes[id];
				switch (n.cls) {
				case NodeClass::Value:
				case NodeClass::External:
				case NodeClass::Mix:
				case NodeClass::Weight:
				case NodeClass::Layer: {
					if (n.def >= NodeDefs().size()) {
						Error(DiagnosticCode::InvalidReference, function, id, kInvalid, "no node definition " + std::to_string(n.def));
						return false;
					}
					const Op op = GetNodeDef(n.def).op;
					const bool classMatches = n.cls == NodeClass::Mix ? op == Op::BrMix
						: n.cls == NodeClass::Weight                  ? op == Op::BrWeight
						: n.cls == NodeClass::Layer                   ? op == Op::BrLayer
						: n.cls == NodeClass::External                ? (IsBrExternalOp(op) || GetNodeDef(n.def).cls == NodeDefClass::Provider)
						                                              : (op != Op::Unknown && op != Op::BrMaterial && !IsBrExternalOp(op) && op != Op::BrMix
						                                                    && op != Op::BrWeight && op != Op::BrLayer && op != Op::BrSlab && op != Op::BrFuzz
						                                                    && GetNodeDef(n.def).cls != NodeDefClass::Provider);
					if (!classMatches) {
						Error(DiagnosticCode::UnknownNode, function, id, kInvalid,
							std::string("definition ") + GetNodeDef(n.def).name + " cannot be a " + NodeClassName(n.cls) + " node");
						return false;
					}
					return true;
				}
				case NodeClass::Closure:
					if (n.def >= KindSchemaCount()) {
						Error(DiagnosticCode::KindSchema, function, id, kInvalid, "no closure kind schema " + std::to_string(n.def));
						return false;
					}
					return true;
				case NodeClass::Extension:
					if (n.def >= ExtensionSchemaCount()) {
						Error(DiagnosticCode::KindSchema, function, id, kInvalid, "no extension schema " + std::to_string(n.def));
						return false;
					}
					return true;
				case NodeClass::Call:
				case NodeClass::Fold:
					if (n.def >= m_graph.functions.size() || (function != kInvalid && n.def >= function)) {
						Error(DiagnosticCode::InvalidReference, function, id, kInvalid,
							"call of function " + std::to_string(n.def) + ": a function calls only functions defined before it");
						return false;
					}
					return true;
				case NodeClass::Custom:
					if (n.def >= m_graph.customDefs.size()) {
						Error(DiagnosticCode::InvalidReference, function, id, kInvalid, "no custom definition " + std::to_string(n.def));
						return false;
					}
					return true;
				case NodeClass::Parameter:
					if (function == kInvalid || n.def >= m_graph.functions[function].parameters.size()) {
						Error(DiagnosticCode::InvalidReference, function, id, kInvalid, "a parameter node outside a function or past its parameters");
						return false;
					}
					return true;
				}
				return false;
			}

			std::vector<ExpectedInput> ExpectedInputs(uint32_t function, NodeId id) const {
				std::vector<ExpectedInput> out;
				const Node& n = m_graph.Body(function).nodes[id];
				switch (n.cls) {
				case NodeClass::Value:
				case NodeClass::External:
				case NodeClass::Mix:
				case NodeClass::Weight:
				case NodeClass::Layer:
					for (const NodeDefInput& in : GetNodeDef(n.def).inputs) {
						out.push_back({ in.type, in.uniform, &in.enumValues });
					}
					break;
				case NodeClass::Closure:
					for (const KindSchemaInput& in : GetKindSchema(n.def).inputs) {
						out.push_back({ in.type.base, in.isStatic, nullptr });
					}
					break;
				case NodeClass::Extension:
					for (const KindSchemaInput& in : GetExtensionSchema(n.def).inputs) {
						out.push_back({ in.type.base, in.isStatic, nullptr });
					}
					break;
				case NodeClass::Call:
					for (const FunctionParameter& p : m_graph.functions[n.def].parameters) {
						out.push_back({ p.type.base, p.uniform, nullptr });
					}
					break;
				case NodeClass::Fold: {
					const GraphFunction& f = m_graph.functions[n.def];
					BaseType outType = BaseType::Invalid;
					for (const FunctionOutput& o : f.outputs) {
						if (o.name == "out") {
							outType = o.type.base;
						}
					}
					out.push_back({ BaseType::Integer, false, nullptr });
					out.push_back({ BaseType::String, true, nullptr });
					out.push_back({ BaseType::Integer, true, nullptr });
					out.push_back({ outType, false, nullptr });
					for (const FunctionParameter& p : f.parameters) {
						out.push_back({ p.type.base, p.uniform, nullptr });
					}
					break;
				}
				case NodeClass::Custom:
					for (const FunctionParameter& p : m_graph.customDefs[n.def].inputs) {
						out.push_back({ p.type.base, p.uniform, nullptr });
					}
					break;
				case NodeClass::Parameter: break;
				}
				return out;
			}

			void Body(uint32_t function) {
				const GraphBody& body = m_graph.Body(function);
				const std::vector<uint32_t>& slices = function == kInvalid ? m_slices.nodeSlices : m_slices.functionSlices[function];
				const std::vector<bool>& coordinate = function == kInvalid ? m_slices.coordinate : m_slices.functionCoordinate[function];
				for (NodeId id = 0; id < body.nodes.size(); ++id) {
					const Node& n = body.nodes[id];
					if (n.firstInput + n.inputCount > body.inputs.size() || n.firstOutput + n.outputCount > body.outputTypes.size()) {
						Error(DiagnosticCode::InvalidReference, function, id, kInvalid, "input or output slice outside the body's pools");
						continue;
					}
					if (!DefinitionValid(function, id)) {
						continue;
					}
					const std::vector<ExpectedInput> expected = ExpectedInputs(function, id);
					const std::vector<std::string> names = InputNamesOf(m_graph, body, id);
					if (n.cls != NodeClass::Parameter && expected.size() != n.inputCount) {
						Error(n.cls == NodeClass::Closure || n.cls == NodeClass::Extension ? DiagnosticCode::KindSchema : DiagnosticCode::InputCount, function, id, kInvalid,
							"has " + std::to_string(n.inputCount) + " inputs, its definition " + std::to_string(expected.size()));
						continue;
					}
					const std::vector<ValueType> declared = DeclaredOutputTypes(m_graph, body, id);
					if (declared.size() != n.outputCount) {
						Error(DiagnosticCode::InvalidReference, function, id, kInvalid, "output count differs from its definition's");
						continue;
					}
					bool inputsValid = true;
					for (uint32_t k = 0; k < n.inputCount; ++k) {
						inputsValid = Input(function, id, k, expected[k], k < names.size() ? names[k] : std::string()) && inputsValid;
					}
					if (!inputsValid) {
						continue;
					}
					std::vector<ValueType> inferred;
					std::string spaceError;
					if (!InferOutputTypes(m_graph, body, id, inferred, spaceError)) {
						Error(DiagnosticCode::SpaceMismatch, function, id, kInvalid, spaceError);
					}
					for (uint32_t k = 0; k < n.outputCount && k < inferred.size(); ++k) {
						if (body.outputTypes[n.firstOutput + k].base != inferred[k].base) {
							Error(DiagnosticCode::TypeMismatch, function, id, kInvalid, "output " + std::to_string(k) + " type differs from its definition's");
						}
					}
					Specific(function, id, slices[id], coordinate[id]);
				}
				if (function != kInvalid) {
					const GraphFunction& f = m_graph.functions[function];
					for (const FunctionOutput& o : f.outputs) {
						if (!o.port.Valid() || o.port.node >= body.nodes.size() || o.port.output >= body.nodes[o.port.node].outputCount) {
							Error(DiagnosticCode::BadOutput, function, kInvalid, kInvalid, "function output " + o.name + " names no node output");
						} else if (m_graph.OutputType(body, o.port).base != o.type.base) {
							Error(DiagnosticCode::BadOutput, function, o.port.node, kInvalid, "function output " + o.name + " has the wrong type");
						}
					}
				}
			}

			bool Input(uint32_t function, NodeId id, uint32_t k, const ExpectedInput& expected, const std::string& name) {
				const GraphBody& body = m_graph.Body(function);
				const slab::mg::Input& in = body.inputs[body.nodes[id].firstInput + k];
				const std::string label = "input " + name;
				if (in.source == InputSource::Connection) {
					if (!in.port.Valid() || in.port.node >= id) {
						Error(DiagnosticCode::InvalidReference, function, id, k, label + " connects to a later node or itself (a cycle or an order error)");
						return false;
					}
					if (in.port.output >= body.nodes[in.port.node].outputCount) {
						Error(DiagnosticCode::InvalidReference, function, id, k, label + " connects to a missing output");
						return false;
					}
					const ValueType t = m_graph.OutputType(body, in.port);
					if (t.base != expected.type) {
						Error(DiagnosticCode::TypeMismatch, function, id, k,
							label + " is " + TypeName(expected.type) + ", connected to " + TypeName(t.base));
						return false;
					}
					if (expected.uniform) {
						const Node& src = body.nodes[in.port.node];
						const bool uniformParameter =
							src.cls == NodeClass::Parameter && function != kInvalid && m_graph.functions[function].parameters[src.def].uniform;
						// A texture handle from data (OP9.2, LS3): a record list's handle field may feed a uniform handle input (an
						// image's file, a custom node's handle); the compiler samples it per sample.
						const bool dataHandle = IsTextureHandle(expected.type) && src.cls == NodeClass::External && src.external < m_graph.externals.size() &&
							m_graph.externals[src.external].read == ExternalRead::ListField;
						if (!uniformParameter && !dataHandle) {
							Error(DiagnosticCode::UniformConnected, function, id, k, label + " is uniform (static) and cannot be connected");
							return false;
						}
					}
					return true;
				}
				if (in.literal >= m_graph.literals.size()) {
					Error(DiagnosticCode::InvalidReference, function, id, k, label + ": no literal " + std::to_string(in.literal));
					return false;
				}
				const Value& v = m_graph.literals[in.literal];
				if (v.type != expected.type) {
					Error(DiagnosticCode::TypeMismatch, function, id, k, label + " is " + TypeName(expected.type) + ", its literal " + TypeName(v.type));
					return false;
				}
				if (expected.enumValues && !expected.enumValues->empty() && v.type == BaseType::String && !v.s.empty()
					&& std::find(expected.enumValues->begin(), expected.enumValues->end(), v.s) == expected.enumValues->end()) {
					Error(DiagnosticCode::TypeMismatch, function, id, k, label + ": \"" + v.s + "\" is not one of its enumeration values");
					return false;
				}
				return true;
			}

			// Class-specific rules.
			void Specific(uint32_t function, NodeId id, uint32_t slices, bool coordinate) {
				const GraphBody& body = m_graph.Body(function);
				const Node& n = body.nodes[id];
				const std::span<const slab::mg::Input> inputs = m_graph.InputsOf(body, id);
				switch (n.cls) {
				case NodeClass::Closure: {
					const KindSchema& schema = GetKindSchema(n.def);
					for (uint32_t k = 0; k < schema.inputs.size(); ++k) {
						if (schema.inputs[k].role != KindInputRole::Normal || inputs[k].source != InputSource::Connection) {
							continue;
						}
						const Space s = m_graph.OutputType(body, inputs[k].port).space;
						if (s != Space::World && s != Space::None) {
							Error(DiagnosticCode::SpaceMismatch, function, id, k,
								std::string("a closure normal is in world space; this one is in ") + SpaceName(s) + " space");
						}
					}
					break;
				}
				case NodeClass::Mix: {
					const uint32_t modeIndex = InputIndexOf(m_graph, body, id, "mode");
					const slab::mg::Input& mode = inputs[modeIndex];
					if (mode.source != InputSource::Literal || m_graph.literals[mode.literal].s != "parameter") {
						break;
					}
					const auto side = [&](std::string_view input) -> std::optional<std::string> {
						const slab::mg::Input& s = inputs[InputIndexOf(m_graph, body, id, input)];
						if (s.source == InputSource::Literal) {
							return std::string("E");
						}
						return SurfaceStructure(m_graph, function, s.port);
					};
					const std::optional<std::string> bg = side("bg");
					const std::optional<std::string> fg = side("fg");
					if (bg && fg && *bg != *fg && (bg->find("param#") != std::string::npos || fg->find("param#") != std::string::npos)) {
						break; // depends on the call: the reference checks it where the call is lowered (open: a per-call check here)
					}
					if (!bg || !fg) {
						Error(DiagnosticCode::ParameterStructure, function, id, kInvalid,
							"a parameter-mode mix over a surface whose structure is not known at compile time (an external value or a custom node)");
					} else if (*bg != *fg) {
						Error(DiagnosticCode::ParameterStructure, function, id, kInvalid,
							"a parameter-mode mix needs sides of the same closure structure: bg " + *bg + ", fg " + *fg);
					}
					break;
				}
				case NodeClass::Custom: {
					const CustomNodeDef& def = m_graph.customDefs[n.def];
					if ((slices & ~def.stages) != 0) {
						std::string read;
						for (uint32_t s = 0; s < kSliceCount; ++s) {
							if ((slices & ~def.stages) & (1u << s)) {
								read += std::string(read.empty() ? "" : ", ") + SliceName(static_cast<Slice>(s));
							}
						}
						Error(DiagnosticCode::StageViolation, function, id, kInvalid, def.name + " is read by the " + read + " slice, which its stages exclude");
					}
					// A custom surface node (OP7.2): one output, the surface, and a shape this stage builds (W28).
					if (def.IsSurface()) {
						if (def.outputs.size() != 1) {
							Error(DiagnosticCode::SurfaceShape, function, id, kInvalid, def.name + ": a custom surface node has one output, its surface");
						} else if (def.surface.Empty()) {
							Error(DiagnosticCode::SurfaceShape, function, id, kInvalid, def.name + " has a surface output and declares no shape (brshape)");
						} else if (const std::string why = UnsupportedSurfaceShape(def.surface); !why.empty()) {
							Error(DiagnosticCode::SurfaceShape, function, id, kInvalid, def.name + ": " + why);
						}
					} else if (!def.surface.Empty()) {
						Error(DiagnosticCode::SurfaceShape, function, id, kInvalid, def.name + " declares a surface shape and has no surface output");
					}
					if (def.derivative == DerivativeRule::Passthrough
						&& std::none_of(def.inputs.begin(), def.inputs.end(), [&](const FunctionParameter& p) { return p.name == def.derivativeInput; })) {
						Error(DiagnosticCode::InvalidReference, function, id, kInvalid, def.name + ": passthrough names no input " + def.derivativeInput);
					}
					if (coordinate && !def.pure && def.derivative != DerivativeRule::None && def.derivative != DerivativeRule::Provided
						&& def.derivative != DerivativeRule::Passthrough) {
						Error(DiagnosticCode::ImpureCoordinate, function, id, kInvalid,
							def.name + " is impure and feeds a texture coordinate without a derivative rule (none, passthrough or provided)");
					}
					if (coordinate && def.pure && def.derivative == DerivativeRule::None) {
						Report(Severity::Warning, DiagnosticCode::ImpureCoordinate, function, id, kInvalid,
							def.name + " feeds a texture coordinate with rule none: the sample is unfiltered");
					}
					break;
				}
				case NodeClass::Parameter: {
					const FunctionParameter& p = m_graph.functions[function].parameters[n.def];
					if (body.outputTypes[n.firstOutput].base != p.type.base) {
						Error(DiagnosticCode::TypeMismatch, function, id, kInvalid, "parameter node type differs from parameter " + p.name);
					}
					break;
				}
				case NodeClass::Fold: FoldRules(function, id); break;
				default: break;
				}
			}

			// A fold (OP9.3; MaterialGraph.h "Folds"): the combine and its bound, the body's interface, no fold in the body.
			void FoldRules(uint32_t function, NodeId id) {
				const GraphBody& body = m_graph.Body(function);
				const std::span<const slab::mg::Input> inputs = m_graph.InputsOf(body, id);
				const GraphFunction& f = m_graph.functions[body.nodes[id].def];
				const auto literal = [&](uint32_t k) -> const Value* {
					return inputs[k].source == InputSource::Literal ? &m_graph.literals[inputs[k].literal] : nullptr;
				};
				const Value* combineText = literal(kFoldInputCombine);
				const std::optional<FoldCombine> combine = combineText ? ParseFoldCombine(combineText->s) : std::nullopt;
				if (!combine) {
					Error(DiagnosticCode::TypeMismatch, function, id, kFoldInputCombine, "a fold's combine is sum, argmax, parameter or exact");
					return;
				}
				const Value* max = literal(kFoldInputMax);
				const int32_t bound = *combine == FoldCombine::Exact ? kFoldExactMaxLimit : kFoldMaxLimit;
				if (!max || max->i < 1 || max->i > bound) {
					Error(DiagnosticCode::TypeMismatch, function, id, kFoldInputMax,
						std::string("a fold's max is an integer in [1, ") + std::to_string(bound) + "] for combine " + FoldCombineName(*combine));
				}
				uint32_t indexParameter = kInvalid;
				for (uint32_t p = 0; p < f.parameters.size(); ++p) {
					if (f.parameters[p].name == "index") {
						indexParameter = p;
					}
				}
				if (indexParameter == kInvalid || f.parameters[indexParameter].type.base != BaseType::Integer || f.parameters[indexParameter].uniform) {
					Error(DiagnosticCode::TypeMismatch, function, id, kInvalid, f.name + ": a fold's body has a varying integer parameter index");
				} else if (inputs[kFoldInputArguments + indexParameter].source != InputSource::Literal) {
					Error(DiagnosticCode::TypeMismatch, function, id, kFoldInputArguments + indexParameter, "a fold supplies its body's index: it is not an argument");
				}
				std::vector<std::pair<std::string, BaseType>> expected;
				const auto valueType = [](BaseType t) { return IsFloatValued(t) && !IsMatrix(t); };
				BaseType outType = BaseType::Invalid;
				for (const FunctionOutput& o : f.outputs) {
					if (o.name == "out") {
						outType = o.type.base;
					}
				}
				switch (*combine) {
				case FoldCombine::Sum: expected = { { "out", outType } }; break;
				case FoldCombine::Argmax: expected = { { "out", outType }, { "key", BaseType::Float } }; break;
				case FoldCombine::Parameter:
				case FoldCombine::Exact: expected = { { "out", BaseType::Surface }, { "weight", BaseType::Float } }; break;
				}
				bool interface = f.outputs.size() == expected.size();
				for (const auto& [name, type] : expected) {
					interface = interface && std::any_of(f.outputs.begin(), f.outputs.end(), [&](const FunctionOutput& o) { return o.name == name && o.type.base == type; });
				}
				if ((*combine == FoldCombine::Sum || *combine == FoldCombine::Argmax) && !valueType(outType)) {
					interface = false;
				}
				if (!interface) {
					std::string want;
					for (const auto& [name, type] : expected) {
						want += (want.empty() ? "" : ", ") + name + (name == "out" && type != BaseType::Surface ? std::string(" (float, colour or vector)") : std::string(" ") + TypeName(type));
					}
					Error(DiagnosticCode::TypeMismatch, function, id, kInvalid, f.name + ": a " + FoldCombineName(*combine) + " fold's body has the outputs " + want);
					return;
				}
				// No fold inside the body (nested folds are not built; Materials_Layered_Study.md §7).
				std::vector<uint32_t> stack{ body.nodes[id].def };
				std::vector<bool> seen(m_graph.functions.size(), false);
				while (!stack.empty()) {
					const uint32_t g = stack.back();
					stack.pop_back();
					if (g >= seen.size() || seen[g]) {
						continue;
					}
					seen[g] = true;
					for (const Node& inner : m_graph.functions[g].body.nodes) {
						if (inner.cls == NodeClass::Fold) {
							Error(DiagnosticCode::NotImplemented, function, id, kInvalid, f.name + ": a fold inside a fold's body (nested folds are not built)");
							return;
						}
						if (inner.cls == NodeClass::Call) {
							stack.push_back(inner.def);
						}
					}
				}
				if (*combine == FoldCombine::Parameter) {
					// One closure per element, as a parameter-mode mix needs one structure.
					Port out;
					for (const FunctionOutput& o : f.outputs) {
						if (o.name == "out") {
							out = o.port;
						}
					}
					const std::optional<std::string> s = SurfaceStructure(m_graph, body.nodes[id].def, out);
					const bool one = s && *s != "E" && s->find("mix:") == std::string::npos && s->find("weight(") == std::string::npos &&
						s->find("layer(") == std::string::npos && s->find("param#") == std::string::npos;
					if (!one) {
						Error(DiagnosticCode::ParameterStructure, function, id, kInvalid,
							f.name + ": a parameter fold's body returns one closure (a closure node, with extension nodes over it)" + (s ? ", not " + *s : std::string()));
					} else if (inputs[kFoldInputDefault].source == InputSource::Connection) {
						const std::optional<std::string> d = SurfaceStructure(m_graph, function, inputs[kFoldInputDefault].port);
						if (!d || *d != *s) {
							Error(DiagnosticCode::ParameterStructure, function, id, kFoldInputDefault,
								"a parameter fold's default is empty or the body's structure " + *s + (d ? ", not " + *d : std::string()));
						}
					}
				}
			}

			void Externals() {
				for (uint32_t i = 0; i < m_graph.externals.size(); ++i) {
					const ExternalDecl& e = m_graph.externals[i];
					if (e.function != kInvalid && e.function >= m_graph.functions.size()) {
						Error(DiagnosticCode::BadExternal, kInvalid, kInvalid, kInvalid, "declaration " + e.name + " is in no body");
						continue;
					}
					const GraphBody& body = m_graph.Body(e.function);
					if (e.node >= body.nodes.size() || body.nodes[e.node].cls != NodeClass::External || body.nodes[e.node].external != i) {
						Error(DiagnosticCode::BadExternal, e.function, e.node, kInvalid, "declaration " + e.name + " and its node do not name each other");
						continue;
					}
					if (e.name.empty()) {
						Error(DiagnosticCode::BadExternal, e.function, e.node, kInvalid, "an external value without a name");
					}
					if (body.outputTypes[body.nodes[e.node].firstOutput].base != e.type.base) {
						Error(DiagnosticCode::BadExternal, e.function, e.node, kInvalid, "declaration " + e.name + " type differs from its node's");
					}
					if (e.read == ExternalRead::ListField && e.field.empty()) {
						Error(DiagnosticCode::BadExternal, e.function, e.node, kInvalid, "a record list read of " + e.name + " names no field");
					}
					if (e.type.base == BaseType::Surface && e.colorSpace != kWorkingColorSpace) {
						Error(DiagnosticCode::BadExternal, e.function, e.node, kInvalid, "a surface value has no colour space");
					}
				}
				for (uint32_t f = 0; f <= m_graph.functions.size(); ++f) {
					const uint32_t function = f == m_graph.functions.size() ? kInvalid : f;
					const GraphBody& body = m_graph.Body(function);
					for (NodeId id = 0; id < body.nodes.size(); ++id) {
						const Node& n = body.nodes[id];
						if (n.cls == NodeClass::External && n.external >= m_graph.externals.size()) {
							Error(DiagnosticCode::BadExternal, function, id, kInvalid, "an external node without a declaration");
						}
					}
				}
			}

			void Outputs() {
				const MaterialOutputs& o = m_graph.outputs;
				const auto check = [&](const char* name, Port port, std::initializer_list<BaseType> types, bool required) {
					if (!port.Valid()) {
						if (required) {
							Error(DiagnosticCode::BadOutput, kInvalid, kInvalid, kInvalid, std::string("the material has no ") + name + " output");
						}
						return;
					}
					if (port.node >= m_graph.body.nodes.size() || port.output >= m_graph.body.nodes[port.node].outputCount) {
						Error(DiagnosticCode::BadOutput, kInvalid, kInvalid, kInvalid, std::string("output ") + name + " names no node output");
						return;
					}
					const BaseType t = m_graph.OutputType(port).base;
					if (std::find(types.begin(), types.end(), t) == types.end()) {
						Error(DiagnosticCode::BadOutput, kInvalid, port.node, kInvalid, std::string("output ") + name + " cannot be of type " + TypeName(t));
					}
				};
				check("surface", o.surface, { BaseType::Surface }, true);
				check("coverage", o.coverage, { BaseType::Float }, false);
				check("alpha_cutoff", o.alphaCutoff, { BaseType::Float }, false);
				check("displacement", o.displacement, { BaseType::Float, BaseType::Vector3 }, false);
				check("occlusion", o.occlusion, { BaseType::Float }, false);
				for (const BlendExport& e : o.blend) {
					if (e.name.empty()) {
						Error(DiagnosticCode::BadOutput, kInvalid, kInvalid, kInvalid, "a blend export without a name");
					}
					check(("blend." + e.name).c_str(), e.port, { BaseType::Float, BaseType::Vector2, BaseType::Vector3, BaseType::Color3 }, false);
				}
				if (o.displacement.Valid() && o.displacement.node < m_graph.body.nodes.size()) {
					const ValueType t = m_graph.OutputType(o.displacement);
					if (t.base == BaseType::Vector3 && t.space != Space::None && t.space != Space::Tangent) {
						Error(DiagnosticCode::SpaceMismatch, kInvalid, o.displacement.node, kInvalid, "vector displacement is in the tangent frame");
					}
				}
			}

			const MaterialGraph& m_graph;
			std::vector<Diagnostic>& m_out;
			SliceAnalysis m_slices;
		};

		struct CallContext {
			uint32_t function = kInvalid;
			NodeId call = kInvalid; // in the parent body
			const CallContext* parent = nullptr;
		};

		std::optional<std::string> Structure(const MaterialGraph& graph, const CallContext& ctx, Port port, uint32_t depth) {
			if (depth > 256) {
				return std::nullopt;
			}
			const GraphBody& body = graph.Body(ctx.function);
			if (!port.Valid() || port.node >= body.nodes.size()) {
				return std::nullopt;
			}
			const Node& n = body.nodes[port.node];
			const std::span<const Input> inputs = graph.InputsOf(body, port.node);
			const auto operand = [&](std::string_view input) -> std::optional<std::string> {
				const uint32_t k = InputIndexOf(graph, body, port.node, input);
				if (k == kInvalid || k >= inputs.size()) {
					return std::nullopt;
				}
				if (inputs[k].source == InputSource::Literal) {
					return std::string("E");
				}
				return Structure(graph, ctx, inputs[k].port, depth + 1);
			};
			const auto join = [](std::string head, std::initializer_list<std::optional<std::string>> parts) -> std::optional<std::string> {
				head += "(";
				bool first = true;
				for (const std::optional<std::string>& p : parts) {
					if (!p) {
						return std::nullopt;
					}
					head += (first ? "" : ",") + *p;
					first = false;
				}
				return head + ")";
			};
			switch (n.cls) {
			case NodeClass::Closure: {
				if (n.def >= KindSchemaCount()) {
					return std::nullopt;
				}
				const KindSchema& schema = GetKindSchema(n.def);
				std::string s = schema.node + "(";
				for (uint32_t k = 0; k < schema.inputs.size() && k < inputs.size(); ++k) {
					if (!schema.inputs[k].isStatic) {
						continue;
					}
					s += schema.inputs[k].name + "=";
					s += inputs[k].source == InputSource::Literal && inputs[k].literal < graph.literals.size() ? FormatValue(graph.literals[inputs[k].literal])
																											: std::string("?");
					s += ";";
				}
				return s + ")";
			}
			case NodeClass::Mix: {
				const uint32_t k = InputIndexOf(graph, body, port.node, "mode");
				const std::string mode = k < inputs.size() && inputs[k].source == InputSource::Literal ? graph.literals[inputs[k].literal].s : "?";
				return join("mix:" + mode, { operand("bg"), operand("fg") });
			}
			case NodeClass::Weight: return join("weight", { operand("in") });
			case NodeClass::Extension: return n.def < ExtensionSchemaCount() ? join(GetExtensionSchema(n.def).node, { operand("in") }) : std::nullopt;
			case NodeClass::Layer: return join("layer", { operand("top"), operand("base") });
			case NodeClass::Parameter: {
				if (!ctx.parent || ctx.call == kInvalid) {
					return "param#" + std::to_string(n.def); // a function body seen on its own: its structure is its caller's
				}
				const GraphBody& parentBody = graph.Body(ctx.parent->function);
				const std::span<const Input> callInputs = graph.InputsOf(parentBody, ctx.call);
				const uint32_t k = n.def + (parentBody.nodes[ctx.call].cls == NodeClass::Fold ? kFoldInputArguments : 0u);
				if (k >= callInputs.size()) {
					return std::nullopt;
				}
				if (callInputs[k].source == InputSource::Literal) {
					return std::string("E");
				}
				return Structure(graph, *ctx.parent, callInputs[k].port, depth + 1);
			}
			case NodeClass::Call: {
				if (n.def >= graph.functions.size() || port.output >= graph.functions[n.def].outputs.size()) {
					return std::nullopt;
				}
				const CallContext inner{ n.def, port.node, &ctx };
				return Structure(graph, inner, graph.functions[n.def].outputs[port.output].port, depth + 1);
			}
			case NodeClass::Fold: {
				// A parameter fold is one closure of its body's structure; an exact fold keeps every element's.
				if (n.def >= graph.functions.size() || port.output >= graph.functions[n.def].outputs.size() || inputs.size() <= kFoldInputCombine) {
					return std::nullopt;
				}
				const std::string combine = inputs[kFoldInputCombine].source == InputSource::Literal ? graph.literals[inputs[kFoldInputCombine].literal].s : "?";
				const CallContext inner{ n.def, port.node, &ctx };
				const std::optional<std::string> element = Structure(graph, inner, graph.functions[n.def].outputs[port.output].port, depth + 1);
				if (combine == "parameter" || !element) {
					return element;
				}
				const int32_t max = inputs[kFoldInputMax].source == InputSource::Literal ? graph.literals[inputs[kFoldInputMax].literal].i : 0;
				return "fold:" + combine + "#" + std::to_string(max) + "(" + *element + ")";
			}
			default: return std::nullopt;
			}
		}

	} // namespace

	std::optional<std::string> SurfaceStructure(const MaterialGraph& graph, uint32_t function, Port port) {
		const CallContext ctx{ function, kInvalid, nullptr };
		return Structure(graph, ctx, port, 0);
	}

	std::vector<Diagnostic> ValidateGraph(const MaterialGraph& graph) {
		std::vector<Diagnostic> out;
		Validator v(graph, out);
		v.Run();
		return out;
	}

} // namespace slab::mg
