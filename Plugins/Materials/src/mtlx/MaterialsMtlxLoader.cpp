// The MaterialX loader (include/Materials/MaterialsMtlx.h; docs/material/Materials_Graph_IR.md §10). See the header for what it
// maps and how. The structure: a Loader builds one graph (a material or a value graph). Nodes live in scopes: the document, a
// top-level node graph (a compound graph, shared by everything that reads it), or one instance of a definition's
// implementation graph (its interface bound to the instance's inputs, its tokens to the instance's tokens). Each node is built
// once per scope, on first read.

#include "Materials/MaterialsMtlx.h"

#include <MaterialXCore/Document.h>
#include <MaterialXCore/Util.h>
#include <MaterialXFormat/File.h>
#include <MaterialXFormat/Util.h>
#include <MaterialXFormat/XmlIo.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <deque>
#include <regex>
#include <set>
#include <stdexcept>

#include "SlabCore/MaterialLibraryFunctions.h"
#include "SlabCore/MaterialValidate.h"
#include "SlabCore/SlabKinds.h"

namespace mx = MaterialX;

namespace materials::mtlx {

	using namespace slab::mg;

	struct Libraries::Impl {
		mx::DocumentPtr doc;
		// unittype -> unit -> scale (MaterialX's unitdefs: value * scale(from) / scale(to)).
		std::map<std::string, std::map<std::string, double>> unitScales;
		// The definitions the module libraries brought (Libraries::Load's moduleLibraries) whose implementation is brhlsl: a custom
		// node of one binds to the registered function provider of its definition's name, not to the implementation's file.
		std::set<std::string, std::less<>> providerDefinitions;
	};

	namespace {

		// --- Errors and diagnostics ---------------------------------------------------------------------------------------

		struct LoadError : std::runtime_error {
			DiagnosticCode code;
			std::string node;
			LoadError(DiagnosticCode c, std::string n, const std::string& message) : std::runtime_error(message), code(c), node(std::move(n)) {}
		};

		[[noreturn]] void Throw(DiagnosticCode code, const std::string& node, const std::string& message) { throw LoadError(code, node, message); }

		Diagnostic Make(Severity severity, DiagnosticCode code, std::string node, std::string message) {
			Diagnostic d;
			d.severity = severity;
			d.code = code;
			d.nodeName = std::move(node);
			d.message = std::move(message);
			return d;
		}

		void ReadUnitScales(const mx::ConstDocumentPtr& doc, std::map<std::string, std::map<std::string, double>>& out) {
			for (const mx::ElementPtr& child : doc->getChildren()) {
				const mx::UnitDefPtr def = child->asA<mx::UnitDef>();
				if (!def) {
					continue;
				}
				for (const mx::UnitPtr& unit : def->getUnits()) {
					const std::string scale = unit->getAttribute("scale");
					if (!scale.empty()) {
						out[def->getUnitType()][unit->getName()] = std::stod(scale);
					}
				}
			}
		}

		// --- Standard surface shaders (plan §3.0) ---------------------------------------------------------------------------

		enum class StandardShader { None, OpenPbr, StandardSurface, GltfPbr, UsdPreviewSurface };

		bool IsStandardShaderNode(std::string_view category) {
			return category == "open_pbr_surface" || category == "standard_surface" || category == "gltf_pbr" || category == "UsdPreviewSurface";
		}

		// Recognised by (node, version) through the definition MaterialX resolved (language reference §1.7).
		StandardShader RecogniseShader(const std::string& nodedef) {
			if (nodedef == "ND_open_pbr_surface_surfaceshader") {
				return StandardShader::OpenPbr;
			}
			if (nodedef == "ND_standard_surface_surfaceshader" || nodedef == "ND_standard_surface_surfaceshader_100") {
				return StandardShader::StandardSurface;
			}
			if (nodedef == "ND_gltf_pbr_surfaceshader") {
				return StandardShader::GltfPbr;
			}
			if (nodedef == "ND_UsdPreviewSurface_surfaceshader") {
				return StandardShader::UsdPreviewSurface;
			}
			return StandardShader::None;
		}

		std::string KindNameOf(std::string_view node) {
			std::string name(node.substr(0, 3) == "br_" ? node.substr(3) : node);
			for (char& c : name) {
				c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
			}
			return name;
		}

		// --- The loader ---------------------------------------------------------------------------------------------------

		// A value an input or interface name resolves to.
		struct Bound {
			enum class Kind : uint8_t { Unset, Connected, Literal } kind = Kind::Unset;
			Port port;
			Value value;
			std::string colorSpace;   // the active colour space of the element the value came from (a texture's, for a filename)
			double fileScale = 1.0;   // a filename with a unit: the scale of the texture's values to the scene unit
			std::string unresolved;   // a filename that does not resolve: why
		};

		struct NodeOut {
			std::vector<std::pair<std::string, Port>> outputs;
		};

		struct Scope {
			mx::ConstElementPtr graph; // the document or a node graph: where node names resolve
			int parent = -1;
			mx::ConstNodePtr instance; // an implementation scope: the instance it expands
			mx::ConstNodeDefPtr nodedef;
			std::string prefix; // node name prefix
			std::map<std::string, std::string> tokens; // [name] -> the instance's value
			std::map<std::string, NodeOut> memo;
			std::set<std::string> building;
			std::map<std::string, Bound> bindings;
		};

		class Loader {
		public:
			Loader(const Libraries::Impl& libraries, const mx::DocumentPtr& doc, const LoadOptions& options, std::string name)
				: m_libraries(libraries), m_doc(doc), m_options(options), m_b(std::move(name)) {
				Scope root;
				root.graph = doc;
				m_scopes.push_back(std::move(root));
			}

			std::vector<Diagnostic>& Diagnostics() { return m_diagnostics; }
			MaterialGraphBuilder& Builder() { return m_b; }

			void LoadMaterial(const mx::ConstNodePtr& material) {
				if (material->getCategory() == "br_material") {
					LoadBrMaterial(material);
				} else {
					LoadSurfaceMaterial(material);
				}
			}

			// A compound node graph's output as a root port.
			Port LoadGraphOutput(const mx::ConstNodeGraphPtr& graph, const mx::ConstOutputPtr& output) {
				const int scope = CompoundScope(graph);
				const BaseType type = ParseType(output->getType());
				return Materialize(ResolveOutput(scope, output), type, output->getNamePath());
			}

			// A document-level output.
			Port LoadDocumentOutput(const mx::ConstOutputPtr& output) {
				const BaseType type = ParseType(output->getType());
				return Materialize(ResolveOutput(0, output), type, output->getNamePath());
			}

			// A library definition implemented by a node graph, built as a function body (LoadLibraryFunctions): each input of
			// the definition is a Parameter of the builder, with its default, uniform flag and defaultgeomprop, and the graph's
			// interface names bind to them. Definitions the graph uses are expanded in place, as everywhere. Returns the
			// definition's outputs.
			std::vector<std::pair<std::string, Port>> LoadFunctionBody(const mx::ConstNodeDefPtr& nodedef, const mx::ConstNodeGraphPtr& graph) {
				Scope s;
				s.graph = graph;
				s.parent = 0;
				s.nodedef = nodedef;
				for (const mx::InputPtr& in : nodedef->getActiveInputs()) {
					const BaseType type = ParseType(in->getType());
					std::string geomprop;
					Space space = Space::None;
					if (in->hasDefaultGeomPropString()) {
						geomprop = in->getDefaultGeomPropString();
						space = ParseDefaultGeomprop(geomprop).space;
					}
					const Value value = in->hasValueString() ? Literal(0, in, type, {}).value : Value::Of(type);
					Bound b;
					b.kind = Bound::Kind::Connected;
					b.port = m_b.Parameter(in->getName(), { type, space }, value, in->getIsUniform(), geomprop);
					s.bindings[in->getName()] = b;
				}
				m_scopes.push_back(std::move(s));
				const int inner = static_cast<int>(m_scopes.size() - 1);
				std::vector<std::pair<std::string, Port>> outputs;
				for (const mx::OutputPtr& o : nodedef->getActiveOutputs()) {
					const mx::ConstOutputPtr impl = graph->getOutput(o->getName());
					if (!impl) {
						Throw(DiagnosticCode::LoadFailed, nodedef->getName(), graph->getName() + " has no output " + o->getName());
					}
					outputs.emplace_back(o->getName(), Materialize(ResolveOutput(inner, impl), ParseType(o->getType()), impl->getNamePath()));
				}
				return outputs;
			}

		private:
			// --- Scopes ---

			int CompoundScope(const mx::ConstNodeGraphPtr& graph) {
				const auto it = m_compound.find(graph->getName());
				if (it != m_compound.end()) {
					return it->second;
				}
				Scope s;
				s.graph = graph;
				s.parent = 0;
				s.prefix = graph->getName() + "/";
				m_scopes.push_back(std::move(s));
				const int id = static_cast<int>(m_scopes.size() - 1);
				m_compound[graph->getName()] = id;
				return id;
			}

			mx::ConstNodePtr FindNode(int scope, const std::string& name) {
				const mx::ElementPtr child = m_scopes[scope].graph->getChild(name);
				return child ? child->asA<mx::Node>() : nullptr;
			}

			// --- Values ---

			double UnitScale(const std::string& unitType, const std::string& from, const std::string& to, const std::string& node) {
				if (from == to) {
					return 1.0;
				}
				const auto type = m_libraries.unitScales.find(unitType);
				if (type != m_libraries.unitScales.end()) {
					const auto a = type->second.find(from);
					const auto b = type->second.find(to);
					if (a != type->second.end() && b != type->second.end() && b->second != 0.0) {
						return a->second / b->second;
					}
				}
				m_diagnostics.push_back(Make(Severity::Warning, DiagnosticCode::UnitConversion, node,
					"no conversion of " + unitType + " from '" + from + "' to '" + to + "': the value as written"));
				return 1.0;
			}

			static std::string SceneUnit(const std::string& unitType) {
				if (unitType == "distance") {
					return std::string(kSceneDistanceUnit);
				}
				if (unitType == "angle") {
					return std::string(kSceneAngleUnit);
				}
				return {};
			}

			ColorSpace ColorSpaceOf(const std::string& name, const std::string& node) {
				if (name.empty()) {
					return kWorkingColorSpace;
				}
				const std::optional<ColorSpace> cs = ParseColorSpace(name);
				if (!cs) {
					Throw(DiagnosticCode::UnknownColorSpace, node, "unknown colour space '" + name + "'");
				}
				return *cs;
			}

			// Resolves a filename as MaterialX's string resolver does at the element's scope (fileprefix, interface tokens from
			// the enclosing definitions), with the scope instance's own tokens over them, then host attributes. Records why it
			// does not resolve, if it does not (language reference §1.6).
			std::string ResolveFilename(int scope, const mx::ConstValueElementPtr& ve, std::string& unresolved) {
				const mx::StringResolverPtr resolver = ve->createStringResolver();
				for (const auto& [key, value] : m_scopes[scope].tokens) {
					resolver->setFilenameSubstitution("[" + key + "]", value);
				}
				std::string path = resolver->resolve(ve->getValueString(), mx::FILENAME_TYPE_STRING);
				if (path.find("<UDIM>") != std::string::npos || path.find("<UVTILE>") != std::string::npos) {
					unresolved = "UDIM tiles are not supported";
					return path;
				}
				static const std::regex frame(R"(\{0?[0-9]*frame\})");
				if (std::regex_search(path, frame)) {
					unresolved = "image sequences are not supported";
					return path;
				}
				static const std::regex attribute(R"(\{([A-Za-z_][A-Za-z0-9_]*)\})");
				std::smatch m;
				while (std::regex_search(path, m, attribute)) {
					const auto it = m_options.hostAttributes.find(m[1].str());
					if (it == m_options.hostAttributes.end()) {
						unresolved = "unknown host attribute {" + m[1].str() + "}";
						return path;
					}
					path = m.prefix().str() + it->second + m.suffix().str();
				}
				const size_t open = path.find('[');
				if (open != std::string::npos && path.find(']', open) != std::string::npos) {
					unresolved = "an interface token without a value";
				}
				return path;
			}

			// A value element's literal: parsed as `type`, colours converted from the element's active colour space, a unit to
			// `targetUnit` (the consuming definition's unit) or the scene unit.
			Bound Literal(int scope, const mx::ConstValueElementPtr& ve, BaseType type, const std::string& targetUnit) {
				Bound r;
				r.kind = Bound::Kind::Literal;
				const std::string where = ve->getNamePath();
				r.colorSpace = ve->getActiveColorSpace();
				if (type == BaseType::Filename) {
					r.value = Value::Filename(ResolveFilename(scope, ve, r.unresolved));
					if (ve->hasUnit()) {
						const std::string unitType = ve->getUnitType();
						r.fileScale = UnitScale(unitType, ve->getUnit(), SceneUnit(unitType), where);
					}
					return r;
				}
				const std::optional<Value> parsed = ParseValue(type, ve->getValueString());
				if (!parsed) {
					Throw(DiagnosticCode::TypeMismatch, where, "value '" + ve->getValueString() + "' is not a " + TypeName(type));
				}
				r.value = *parsed;
				if ((type == BaseType::Color3 || type == BaseType::Color4)) {
					const ColorSpace cs = ColorSpaceOf(r.colorSpace, where);
					if (!IsIdentityColorSpace(cs)) {
						const std::array<double, 3> rgb = DecodeToWorking(cs, { r.value.f[0], r.value.f[1], r.value.f[2] });
						for (int c = 0; c < 3; ++c) {
							r.value.f[c] = rgb[c];
						}
					}
				}
				if (ve->hasUnit() && IsFloatValued(type)) {
					const std::string unitType = ve->getUnitType();
					const std::string to = targetUnit.empty() ? SceneUnit(unitType) : targetUnit;
					const double scale = to.empty() ? 1.0 : UnitScale(unitType, ve->getUnit(), to, where);
					for (uint32_t c = 0; c < r.value.Components(); ++c) {
						r.value.f[c] *= scale;
					}
				}
				return r;
			}

			static std::string DeclaredUnit(const mx::ConstNodeDefPtr& nodedef, const std::string& input) {
				if (!nodedef) {
					return {};
				}
				const mx::InputPtr in = nodedef->getActiveInput(input);
				return in && in->hasUnit() ? in->getUnit() : std::string();
			}

			Port Materialize(const Bound& r, BaseType type, const std::string& where) {
				switch (r.kind) {
				case Bound::Kind::Connected: return r.port;
				case Bound::Kind::Literal: return m_b.Constant(r.value);
				case Bound::Kind::Unset: break;
				}
				if (IsFloatValued(type) || type == BaseType::Integer || type == BaseType::Boolean) {
					return m_b.Constant(Value::Of(type));
				}
				Throw(DiagnosticCode::LoadFailed, where, "an output with no value");
			}

			static Port PortOf(const NodeOut& out, const std::string& output, const std::string& node) {
				if (out.outputs.empty()) {
					Throw(DiagnosticCode::InvalidReference, node, "node has no outputs");
				}
				if (output.empty()) {
					return out.outputs.front().second;
				}
				for (const auto& [name, port] : out.outputs) {
					if (name == output) {
						return port;
					}
				}
				Throw(DiagnosticCode::InvalidReference, node, "no output '" + output + "'");
			}

			// An input of a node (or of a node graph's interface) in `scope`. `type` is what the consumer expects; `nodedef` the
			// consuming definition (for its declared unit).
			Bound ResolveInput(int scope, const mx::ConstInputPtr& in, BaseType type, const mx::ConstNodeDefPtr& nodedef) {
				const std::string where = in->getNamePath();
				if (in->hasInterfaceName()) {
					Bound r = Binding(scope, in->getInterfaceName(), type);
					if (r.kind != Bound::Kind::Unset || !in->hasValueString()) {
						return r;
					}
				}
				if (in->hasNodeName()) {
					const mx::ConstNodePtr node = FindNode(scope, in->getNodeName());
					if (!node) {
						Throw(DiagnosticCode::InvalidReference, where, "no node '" + in->getNodeName() + "'");
					}
					Bound r;
					r.kind = Bound::Kind::Connected;
					r.port = PortOf(BuildNode(scope, node), in->getOutputString(), where);
					return r;
				}
				if (in->hasNodeGraphString()) {
					const mx::ElementPtr child = m_doc->getChild(in->getNodeGraphString());
					const mx::ConstNodeGraphPtr graph = child ? child->asA<mx::NodeGraph>() : nullptr;
					if (!graph) {
						Throw(DiagnosticCode::InvalidReference, where, "no node graph '" + in->getNodeGraphString() + "'");
					}
					mx::ConstOutputPtr output = in->hasOutputString() ? graph->getOutput(in->getOutputString()) : nullptr;
					if (!output && !in->hasOutputString() && graph->getOutputCount() == 1) {
						output = graph->getOutputs().front();
					}
					if (!output) {
						Throw(DiagnosticCode::InvalidReference, where, "no output '" + in->getOutputString() + "' on " + graph->getName());
					}
					Bound r;
					r.kind = Bound::Kind::Connected;
					r.port = Materialize(ResolveOutput(CompoundScope(graph), output), ParseType(output->getType()), output->getNamePath());
					return r;
				}
				if (in->hasOutputString()) {
					Throw(DiagnosticCode::LoadFailed, where, "a connection by output alone is not supported");
				}
				if (in->hasValueString()) {
					return Literal(scope, in, type, DeclaredUnit(nodedef, in->getName()));
				}
				return {};
			}

			Bound ResolveOutput(int scope, const mx::ConstOutputPtr& out) {
				const std::string where = out->getNamePath();
				if (out->hasNodeName()) {
					const mx::ConstNodePtr node = FindNode(scope, out->getNodeName());
					if (!node) {
						Throw(DiagnosticCode::InvalidReference, where, "no node '" + out->getNodeName() + "'");
					}
					Bound r;
					r.kind = Bound::Kind::Connected;
					r.port = PortOf(BuildNode(scope, node), out->getOutputString(), where);
					return r;
				}
				if (out->hasInterfaceName()) {
					return Binding(scope, out->getInterfaceName(), ParseType(out->getType()));
				}
				if (out->hasValueString()) {
					return Literal(scope, out, ParseType(out->getType()), {});
				}
				Throw(DiagnosticCode::LoadFailed, where, "output connects to nothing");
			}

			// An interface name in `scope`: an implementation's binds to its instance's input, else the definition's default
			// (or its defaultgeomprop); a compound graph's to its own input.
			Bound Binding(int scope, const std::string& name, BaseType type) {
				Scope& s = m_scopes[scope];
				const auto memo = s.bindings.find(name);
				if (memo != s.bindings.end()) {
					return memo->second;
				}
				Bound r;
				if (s.instance) {
					const mx::ConstInputPtr given = s.instance->getInput(name);
					if (given) {
						r = ResolveInput(s.parent, given, type, s.nodedef);
					}
					if (r.kind == Bound::Kind::Unset) {
						const mx::ConstInputPtr declared = s.nodedef->getActiveInput(name);
						if (declared && declared->hasDefaultGeomPropString()) {
							r.kind = Bound::Kind::Connected;
							r.port = m_b.Geomprop(declared->getDefaultGeomPropString());
						} else if (declared && declared->hasValueString()) {
							r = Literal(scope, declared, type, {});
						}
					}
				} else if (const mx::ConstNodeGraphPtr graph = s.graph->asA<mx::NodeGraph>()) {
					const mx::ConstInputPtr own = graph->getInput(name);
					if (own) {
						r = ResolveInput(s.parent, own, type, nullptr);
					}
				}
				m_scopes[scope].bindings[name] = r;
				return r;
			}

			// --- Nodes ---

			const NodeOut& BuildNode(int scope, const mx::ConstNodePtr& node) {
				const std::string key = node->getName();
				{
					Scope& s = m_scopes[scope];
					const auto it = s.memo.find(key);
					if (it != s.memo.end()) {
						return it->second;
					}
					if (!s.building.insert(key).second) {
						Throw(DiagnosticCode::InvalidReference, node->getNamePath(), "a cycle through this node");
					}
				}
				NodeOut out = BuildNodeUncached(scope, node);
				Scope& s = m_scopes[scope];
				s.building.erase(key);
				return s.memo[key] = std::move(out);
			}

			std::string NameOf(int scope, const mx::ConstNodePtr& node) const { return m_scopes[scope].prefix + node->getName(); }

			NodeOut BuildNodeUncached(int scope, const mx::ConstNodePtr& node) {
				const std::string where = node->getNamePath();
				const std::string category = node->getCategory();
				if (category == "br_material" || category == "surfacematerial") {
					Throw(DiagnosticCode::LoadFailed, where, "a material node read as a value");
				}
				const mx::ConstNodeDefPtr nodedef = node->getNodeDef(mx::EMPTY_STRING, true);
				if (!nodedef) {
					if (node->hasVersionString()) {
						Throw(DiagnosticCode::UnknownVersion, where,
							"no definition of " + category + " version " + node->getVersionString() + " in the pinned library");
					}
					Throw(DiagnosticCode::UnknownNode, where, "no node definition for " + category + " of type " + node->getType());
				}
				if (IsStandardShaderNode(category) || nodedef->getType() == "surfaceshader") {
					Throw(DiagnosticCode::LoadFailed, where, "a shader node outside a surfacematerial's surfaceshader");
				}
				const NodeDefId row = FindNodeDef(nodedef->getName());
				if (row != kInvalid) {
					return BuildRow(scope, node, nodedef, row);
				}
				if (nodedef->getType() == "brsurface") {
					// A brsurface definition with a brhlsl implementation is a custom surface node (OP7.2); with a node graph, a surface
					// function (brlib's surface shaders, OP9.5), expanded below as any; with neither, a kind.
					bool surfaceFunction = false;
					for (const mx::InterfaceElementPtr& impl : m_doc->getMatchingImplementations(nodedef->getName())) {
						if (const mx::ConstImplementationPtr i = impl->asA<mx::Implementation>(); i && i->getTarget() == "brhlsl") {
							return BuildCustom(scope, node, nodedef, i);
						}
						surfaceFunction = surfaceFunction || impl->asA<mx::NodeGraph>() != nullptr;
					}
					if (!surfaceFunction) {
						if (nodedef->getNodeString().rfind("br_ext_", 0) == 0) {
							return BuildExtension(scope, node, nodedef); // a registered extension kind's node (OP8.1)
						}
						return BuildKind(scope, node, nodedef);
					}
				}
				mx::ConstNodeGraphPtr graph;
				for (const mx::InterfaceElementPtr& impl : m_doc->getMatchingImplementations(nodedef->getName())) {
					if (const mx::ConstImplementationPtr i = impl->asA<mx::Implementation>(); i && i->getTarget() == "brhlsl") {
						return BuildCustom(scope, node, nodedef, i);
					}
					if (!graph) {
						graph = impl->asA<mx::NodeGraph>();
					}
				}
				if (graph && node->hasAttribute("brfold")) {
					return BuildFold(scope, node, nodedef, graph);
				}
				if (graph) {
					return Expand(scope, node, nodedef, graph);
				}
				Throw(DiagnosticCode::UnknownNode, where,
					"node definition " + nodedef->getName() + " is not a primitive and has no graph or brhlsl implementation");
			}

			// The node's document inputs against a definition's inputs: resolved values, and the declared types checked.
			struct Gathered {
				std::vector<std::pair<std::string, Bound>> inputs;
				const Bound* Find(std::string_view name) const {
					for (const auto& [n, b] : inputs) {
						if (n == name) {
							return &b;
						}
					}
					return nullptr;
				}
			};
			Gathered Gather(int scope, const mx::ConstNodePtr& node, const mx::ConstNodeDefPtr& nodedef,
				const std::function<std::optional<BaseType>(const std::string&)>& typeOf) {
				Gathered g;
				for (const mx::InputPtr& in : node->getInputs()) {
					const std::optional<BaseType> expected = typeOf(in->getName());
					if (!expected) {
						Throw(DiagnosticCode::LoadFailed, in->getNamePath(), "input '" + in->getName() + "' is not an input of " + nodedef->getName());
					}
					const BaseType declared = ParseType(in->getType());
					if (declared != *expected) {
						Throw(DiagnosticCode::TypeMismatch, in->getNamePath(),
							"input '" + in->getName() + "' is declared " + in->getType() + "; " + nodedef->getName() + " takes " + TypeName(*expected));
					}
					g.inputs.emplace_back(in->getName(), ResolveInput(scope, in, *expected, nodedef));
				}
				return g;
			}

			static void ToArgs(const Gathered& g, std::vector<Arg>& args, const std::function<std::string_view(const std::string&)>& nameOf) {
				for (const auto& [name, b] : g.inputs) {
					if (b.kind == Bound::Kind::Connected) {
						args.emplace_back(nameOf(name), b.port);
					} else if (b.kind == Bound::Kind::Literal) {
						args.emplace_back(nameOf(name), b.value);
					}
				}
			}

			NodeOut OutputsOf(NodeId id, const NodeDef& def) {
				NodeOut out;
				for (uint32_t k = 0; k < def.outputs.size(); ++k) {
					out.outputs.emplace_back(def.outputs[k].name, Port{ id, k });
				}
				return out;
			}

			Port Scaled(Port port, BaseType type, double scale) {
				if (scale == 1.0) {
					return port;
				}
				return { m_b.Node("multiply", type, { Arg("in1", port), Arg("in2", Value::Float(scale)) }), 0 };
			}

			NodeOut BuildRow(int scope, const mx::ConstNodePtr& node, const mx::ConstNodeDefPtr& nodedef, NodeDefId row) {
				const NodeDef& def = GetNodeDef(row);
				const std::string where = node->getNamePath();
				const std::string name = NameOf(scope, node);
				Gathered g = Gather(scope, node, nodedef, [&](const std::string& input) -> std::optional<BaseType> {
					const uint32_t k = def.InputIndex(input);
					return k == kInvalid ? std::nullopt : std::optional<BaseType>(def.inputs[k].type);
				});
				const BaseType outType = def.outputs.empty() ? BaseType::Invalid : def.outputs[0].type;
				const bool colour = outType == BaseType::Color3 || outType == BaseType::Color4;
				ColorSpace colorSpace = kWorkingColorSpace;
				double scale = 1.0;
				switch (def.op) {
				case Op::Image:
				case Op::Hextiledimage:
				case Op::Hextilednormalmap: {
					const Bound* file = g.Find("file");
					std::string unresolved = file ? file->unresolved : std::string();
					const Bound* layer = g.Find("layer");
					if (unresolved.empty() && layer && layer->kind == Bound::Kind::Literal && !layer->value.s.empty()) {
						unresolved = "image layers are not supported";
					}
					if (!unresolved.empty() && def.op == Op::Image) {
						// MaterialX's rule: an image that cannot resolve returns its default.
						m_diagnostics.push_back(Make(Severity::Warning, DiagnosticCode::ImageUnresolved, name,
							"'" + (file ? file->value.s : std::string()) + "': " + unresolved + "; the image takes its default"));
						const Bound* fallback = g.Find("default");
						const uint32_t k = def.InputIndex("default");
						const Port p = fallback && fallback->kind != Bound::Kind::Unset ? Materialize(*fallback, outType, where)
																						: m_b.Constant(def.inputs[k].defaultValue);
						return { { { def.outputs[0].name, p } } };
					}
					if (colour) {
						colorSpace = ColorSpaceOf(file ? file->colorSpace : std::string(), where);
					} else {
						colorSpace = ColorSpace::Data;
					}
					scale = file ? file->fileScale : 1.0;
					break;
				}
				case Op::Geomcolor:
				case Op::Geompropvalue:
				case Op::Geompropvalueuniform: {
					colorSpace = colour && node->hasColorSpace() ? ColorSpaceOf(node->getColorSpace(), where) : ColorSpace::Data;
					if (def.op != Op::Geomcolor) {
						// A geompropdef names a geometric property (texcoord index 1) or a stream with a unit (language reference §1.4, §1.5).
						for (auto& [input, b] : g.inputs) {
							if (input != "geomprop" || b.kind != Bound::Kind::Literal) {
								continue;
							}
							const mx::ElementPtr child = m_doc->getChild(b.value.s);
							const mx::ConstGeomPropDefPtr gp = child ? child->asA<mx::GeomPropDef>() : nullptr;
							if (!gp) {
								continue;
							}
							if (gp->hasGeomProp()) {
								const Op op = OpFromName(gp->getGeomProp());
								const std::optional<Space> space = ParseSpace(gp->getSpace());
								const int32_t index = gp->hasIndex() ? std::stoi(gp->getIndex()) : 0;
								b.value.s = GeometricName(op, space ? *space : Space::None, index);
							}
							if (gp->hasAttribute("unit")) {
								const std::string unitType = gp->getAttribute("unittype");
								scale = UnitScale(unitType, gp->getAttribute("unit"), SceneUnit(unitType), where);
							}
						}
					}
					break;
				}
				case Op::BrExternal:
				case Op::BrListGet:
					colorSpace = colour && node->hasColorSpace() ? ColorSpaceOf(node->getColorSpace(), where) : kWorkingColorSpace;
					break;
				default: break;
				}
				std::vector<Arg> args;
				ToArgs(g, args, [&](const std::string& input) { return std::string_view(def.inputs[def.InputIndex(input)].name); });
				const NodeId id = m_b.NodeByDef(row, args, name, colorSpace);
				NodeOut out = OutputsOf(id, def);
				if (scale != 1.0 && !out.outputs.empty()) {
					out.outputs[0].second = Scaled(out.outputs[0].second, outType, scale);
				}
				return out;
			}

			NodeOut Expand(int scope, const mx::ConstNodePtr& node, const mx::ConstNodeDefPtr& nodedef, const mx::ConstNodeGraphPtr& graph) {
				// Unknown inputs are an error here too.
				for (const mx::InputPtr& in : node->getInputs()) {
					const mx::InputPtr declared = nodedef->getActiveInput(in->getName());
					if (!declared) {
						Throw(DiagnosticCode::LoadFailed, in->getNamePath(), "input '" + in->getName() + "' is not an input of " + nodedef->getName());
					}
					if (declared->getType() != in->getType()) {
						Throw(DiagnosticCode::TypeMismatch, in->getNamePath(),
							"input '" + in->getName() + "' is declared " + in->getType() + "; " + nodedef->getName() + " takes " + declared->getType());
					}
				}
				Scope s;
				s.graph = graph;
				s.parent = scope;
				s.instance = node;
				s.nodedef = nodedef;
				s.prefix = NameOf(scope, node) + "/";
				for (const mx::TokenPtr& token : node->getTokens()) {
					s.tokens[token->getName()] = token->getResolvedValueString();
				}
				m_scopes.push_back(std::move(s));
				const int inner = static_cast<int>(m_scopes.size() - 1);
				NodeOut out;
				for (const mx::OutputPtr& o : nodedef->getActiveOutputs()) {
					const mx::ConstOutputPtr impl = graph->getOutput(o->getName());
					if (!impl) {
						Throw(DiagnosticCode::LoadFailed, node->getNamePath(), graph->getName() + " has no output " + o->getName());
					}
					out.outputs.emplace_back(o->getName(), Materialize(ResolveOutput(inner, impl), ParseType(o->getType()), impl->getNamePath()));
				}
				return out;
			}

			// A fold (OP9.3; MaterialGraph.h "Folds"; language reference §3.8): a call of a node-graph definition with brfold (the
			// combine: sum, argmax, parameter, exact), brlist (the record list) and brmax (the bound). The definition is the
			// body: an integer input `index` (the element's, never given), the outputs its combine needs. Its input `default`,
			// when it has one, is also the fold's default (else the type's zero, or the empty surface).
			// Whether a function's body reads its parameter `name` (a node input or an output).
			static bool BodyReads(const GraphFunction& f, std::string_view name) {
				for (NodeId id = 0; id < f.body.nodes.size(); ++id) {
					const slab::mg::Node& n = f.body.nodes[id];
					if (n.cls != NodeClass::Parameter || n.name != name) {
						continue;
					}
					for (const FunctionOutput& o : f.outputs) {
						if (o.port.node == id) {
							return true;
						}
					}
					for (const slab::mg::Input& in : f.body.inputs) {
						if (in.source == InputSource::Connection && in.port.node == id) {
							return true;
						}
					}
				}
				return false;
			}

			NodeOut BuildFold(int scope, const mx::ConstNodePtr& node, const mx::ConstNodeDefPtr& nodedef, const mx::ConstNodeGraphPtr& graph) {
				const std::string where = node->getNamePath();
				const std::optional<FoldCombine> combine = ParseFoldCombine(node->getAttribute("brfold"));
				if (!combine) {
					Throw(DiagnosticCode::LoadFailed, where, "brfold '" + node->getAttribute("brfold") + "' is not sum, argmax, parameter or exact");
				}
				const std::string list = node->getAttribute("brlist");
				if (list.empty()) {
					Throw(DiagnosticCode::LoadFailed, where, "a fold without brlist");
				}
				int32_t max = 0;
				try {
					max = std::stoi(node->getAttribute("brmax"));
				} catch (const std::exception&) {
					Throw(DiagnosticCode::LoadFailed, where, "a fold without an integer brmax");
				}
				if (node->getInput("index")) {
					Throw(DiagnosticCode::LoadFailed, where, "a fold's index is the element's: it is not an input");
				}
				uint32_t function = kInvalid;
				if (const auto known = m_foldFunctions.find(nodedef->getName()); known != m_foldFunctions.end()) {
					function = known->second;
				} else {
					Loader body(m_libraries, m_doc, m_options, nodedef->getName());
					std::vector<std::pair<std::string, Port>> outputs = body.LoadFunctionBody(nodedef, graph);
					m_diagnostics.insert(m_diagnostics.end(), body.Diagnostics().begin(), body.Diagnostics().end());
					function = m_b.AddFunction(nodedef->getName(), nodedef->getNodeString(), std::move(body.Builder()), std::move(outputs));
					m_foldFunctions[nodedef->getName()] = function;
				}
				Gathered g = Gather(scope, node, nodedef, [&](const std::string& input) -> std::optional<BaseType> {
					const mx::InputPtr declared = nodedef->getActiveInput(input);
					return declared ? std::optional<BaseType>(ParseType(declared->getType())) : std::nullopt;
				});
				BaseType outType = BaseType::Invalid;
				for (const mx::OutputPtr& o : nodedef->getActiveOutputs()) {
					if (o->getName() == "out") {
						outType = ParseType(o->getType());
					}
				}
				std::variant<Port, Value> fallback = outType == BaseType::Surface ? Value::EmptySurface() : Value::Of(outType);
				const Bound* given = g.Find("default");
				if (given && given->kind == Bound::Kind::Connected) {
					fallback = given->port;
				} else if (given && given->kind == Bound::Kind::Literal) {
					fallback = given->value;
				} else if (const mx::InputPtr declared = nodedef->getActiveInput("default"); declared && declared->hasValueString()) {
					fallback = Literal(scope, declared, outType, {}).value;
				}
				// The default is an argument only where the body reads it: an unread surface argument would still be read by the
				// coverage slice (a call's arguments are, conservatively), so the fold's program would differ from its canonical graph's.
				if (!BodyReads(m_b.Graph().functions[function], "default")) {
					std::erase_if(g.inputs, [](const auto& entry) { return entry.first == "default"; });
				}
				std::vector<std::string> names;
				for (const auto& entry : g.inputs) {
					names.push_back(entry.first);
				}
				std::vector<Arg> args;
				ToArgs(g, args, [&](const std::string& input) { return std::string_view(*std::find(names.begin(), names.end(), input)); });
				const std::string name = NameOf(scope, node);
				const NodeId count = m_b.ListCount(list, MissingPolicy::Default, name + ".count");
				const NodeId id = m_b.FoldOver(function, Port{ count, 0 }, *combine, max, fallback, args, name);
				NodeOut out;
				const GraphFunction& f = m_b.Graph().functions[function];
				for (const mx::OutputPtr& o : nodedef->getActiveOutputs()) {
					for (uint32_t k = 0; k < f.outputs.size(); ++k) {
						if (f.outputs[k].name == o->getName()) {
							out.outputs.emplace_back(o->getName(), Port{ id, k });
						}
					}
				}
				return out;
			}

			KindSchemaId EnsureKindSchema(const mx::ConstNodeDefPtr& nodedef) {
				const std::string node = nodedef->getNodeString();
				KindSchema schema;
				schema.node = node;
				schema.nodedef = nodedef->getName();
				for (const mx::InputPtr& in : nodedef->getActiveInputs()) {
					KindSchemaInput input;
					input.name = in->getName();
					const BaseType type = ParseType(in->getType());
					input.type = { type, Space::None };
					input.isStatic = in->getIsUniform();
					input.geometricNormal = in->getDefaultGeomPropString() == "Nworld";
					if (in->hasValueString()) {
						input.defaultValue = Literal(0, in, type, {}).value;
					} else {
						input.defaultValue = RegisteredKindInputRole(input.name, type) == KindInputRole::Normal ? Value::Vector3(0, 0, 1) : Value::Of(type);
					}
					schema.inputs.push_back(std::move(input));
				}
				// Roles and record indices as a module's registration derives them (RegisteredKindSchema), so one kind has one schema.
				AssignRegisteredKindRoles(schema);
				const KindSchemaId existing = FindKindSchema(node);
				if (existing != kInvalid) {
					// Registered by an earlier load or by the kind's module (materials::RegisterClosureKind): it must be the same
					// definition, defaults included.
					schema.kind = GetKindSchema(existing).kind;
					if (!SameKindSchema(GetKindSchema(existing), schema)) {
						Throw(DiagnosticCode::KindSchema, nodedef->getName(), "the document's definition of " + node + " differs from its registered schema");
					}
					return existing;
				}
				std::optional<slab::ClosureKind> kind;
				if (m_options.kindId) {
					kind = m_options.kindId(node);
				} else if (const slab::ClosureKindModel* model = slab::FindClosureKind(KindNameOf(node))) {
					kind = model->Id();
				}
				if (!kind) {
					Throw(DiagnosticCode::KindSchema, nodedef->getName(),
						"no closure kind is registered for node " + node + " (looked for " + KindNameOf(node) + ")");
				}
				schema.kind = *kind;
				return RegisterKindSchema(std::move(schema));
			}

			// A br_ext_<name> definition: input `in` (brsurface), then the extension's parameters, derived as a module's registration
			// derives them (RegisteredExtensionSchema), so one extension kind has one schema.
			ExtensionSchemaId EnsureExtensionSchema(const mx::ConstNodeDefPtr& nodedef) {
				const std::string node = nodedef->getNodeString();
				ExtensionSchema schema;
				schema.node = node;
				schema.nodedef = nodedef->getName();
				uint32_t record = 0;
				for (const mx::InputPtr& in : nodedef->getActiveInputs()) {
					KindSchemaInput input;
					input.name = in->getName();
					const BaseType type = ParseType(in->getType());
					input.type = { type, Space::None };
					if (type == BaseType::Surface) {
						input.defaultValue = Value::EmptySurface();
					} else {
						input.defaultValue = in->hasValueString() ? Literal(0, in, type, {}).value : Value::Of(type);
						input.role = KindInputRole::Record;
						input.recordIndex = record++;
					}
					schema.inputs.push_back(std::move(input));
				}
				if (schema.inputs.empty() || schema.inputs[0].name != "in" || schema.inputs[0].type.base != BaseType::Surface) {
					Throw(DiagnosticCode::KindSchema, nodedef->getName(), "an extension node's first input is `in`, a brsurface");
				}
				const ExtensionSchemaId existing = FindExtensionSchema(node);
				if (existing != kInvalid) {
					schema.kind = GetExtensionSchema(existing).kind;
					if (!SameExtensionSchema(GetExtensionSchema(existing), schema)) {
						Throw(DiagnosticCode::KindSchema, nodedef->getName(), "the document's definition of " + node + " differs from its registered schema");
					}
					return existing;
				}
				const std::string name = KindNameOf("br_" + node.substr(7));
				const slab::ExtensionKindModel* model = slab::FindExtensionKind(name);
				if (!model) {
					Throw(DiagnosticCode::KindSchema, nodedef->getName(), "no extension kind is registered for node " + node + " (looked for " + name + ")");
				}
				schema.kind = model->Id();
				if (!SameExtensionSchema(RegisteredExtensionSchema(*model), schema)) {
					Throw(DiagnosticCode::KindSchema, nodedef->getName(), "the document's definition of " + node + " differs from its kind's parameters");
				}
				return RegisterExtensionSchema(std::move(schema));
			}

			NodeOut BuildExtension(int scope, const mx::ConstNodePtr& node, const mx::ConstNodeDefPtr& nodedef) {
				const ExtensionSchema& schema = GetExtensionSchema(EnsureExtensionSchema(nodedef));
				Gathered g = Gather(scope, node, nodedef, [&](const std::string& input) -> std::optional<BaseType> {
					const uint32_t k = schema.InputIndex(input);
					return k == kInvalid ? std::nullopt : std::optional<BaseType>(schema.inputs[k].type.base);
				});
				Port in;
				if (const Bound* b = g.Find("in"); b && b->kind == Bound::Kind::Connected) {
					in = b->port;
				}
				std::erase_if(g.inputs, [](const auto& entry) { return entry.first == "in"; });
				std::vector<Arg> args;
				ToArgs(g, args, [&](const std::string& input) { return std::string_view(schema.inputs[schema.InputIndex(input)].name); });
				const NodeId id = m_b.Extension(schema.node, in, args, NameOf(scope, node));
				return { { { "out", Port{ id, 0 } } } };
			}

			NodeOut BuildKind(int scope, const mx::ConstNodePtr& node, const mx::ConstNodeDefPtr& nodedef) {
				const KindSchema& schema = GetKindSchema(EnsureKindSchema(nodedef));
				Gathered g = Gather(scope, node, nodedef, [&](const std::string& input) -> std::optional<BaseType> {
					const uint32_t k = schema.InputIndex(input);
					return k == kInvalid ? std::nullopt : std::optional<BaseType>(schema.inputs[k].type.base);
				});
				std::vector<Arg> args;
				ToArgs(g, args, [&](const std::string& input) { return std::string_view(schema.inputs[schema.InputIndex(input)].name); });
				const NodeId id = m_b.Closure(schema.node, args, NameOf(scope, node));
				return { { { "out", Port{ id, 0 } } } };
			}

			NodeOut BuildCustom(int scope, const mx::ConstNodePtr& node, const mx::ConstNodeDefPtr& nodedef, const mx::ConstImplementationPtr& impl) {
				uint32_t index = kInvalid;
				const auto known = m_customDefs.find(nodedef->getName());
				if (known != m_customDefs.end()) {
					index = known->second;
				} else {
					CustomNodeDef def;
					def.name = nodedef->getName();
					def.node = nodedef->getNodeString();
					// A module library's definition (a provider library the host also registers): the registered provider of the
					// definition's name supplies the file, under the root the host registered the library with.
					if (!m_libraries.providerDefinitions.contains(nodedef->getName())) {
						def.hlslFile = impl->getAttribute("file");
						def.hlslFunction = impl->getAttribute("function");
					}
					def.pure = impl->getAttribute("brpure") == "true";
					const std::string derivative = impl->getAttribute("brderivative");
					if (derivative == "none") {
						def.derivative = DerivativeRule::None;
					} else if (derivative.rfind("passthrough", 0) == 0) {
						def.derivative = DerivativeRule::Passthrough;
						const size_t colon = derivative.find(':');
						def.derivativeInput = colon == std::string::npos ? std::string() : derivative.substr(colon + 1);
					} else if (derivative == "provided") {
						def.derivative = DerivativeRule::Provided;
					} else if (derivative == "finite") {
						def.derivative = DerivativeRule::Finite;
					} else if (!derivative.empty()) {
						Throw(DiagnosticCode::LoadFailed, impl->getNamePath(), "unknown brderivative '" + derivative + "'");
					}
					for (const std::string& r : mx::splitString(impl->getAttribute("brrequires"), ",")) {
						const std::string t = mx::trimSpaces(r);
						if (!t.empty()) {
							def.requirements.push_back(t);
						}
					}
					if (impl->hasAttribute("brstages")) {
						const std::optional<uint32_t> stages = ParseStages(impl->getAttribute("brstages"));
						if (!stages) {
							Throw(DiagnosticCode::LoadFailed, impl->getNamePath(), "unknown brstages '" + impl->getAttribute("brstages") + "'");
						}
						def.stages = *stages;
					}
					for (const mx::InputPtr& in : nodedef->getActiveInputs()) {
						FunctionParameter p;
						p.name = in->getName();
						const BaseType type = ParseType(in->getType());
						p.type = { type, Space::None };
						p.uniform = in->getIsUniform();
						p.defaultValue = in->hasValueString() ? Literal(0, in, type, {}).value : Value::Of(type);
						def.inputs.push_back(std::move(p));
					}
					for (const mx::OutputPtr& o : nodedef->getActiveOutputs()) {
						FunctionOutput fo;
						fo.name = o->getName();
						fo.type = { ParseType(o->getType()), Space::None };
						def.outputs.push_back(std::move(fo));
					}
					// A custom surface node's declared shape (OP7.2): brshape on the node definition (or on its implementation, beside
					// the other registration attributes). Validation refuses a surface output without one, and shapes this stage does
					// not build (W28).
					const std::string shape = nodedef->hasAttribute("brshape") ? nodedef->getAttribute("brshape") : impl->getAttribute("brshape");
					if (!shape.empty()) {
						const std::optional<CustomSurfaceShape> parsed = ParseSurfaceShape(mx::trimSpaces(shape));
						if (!parsed) {
							Throw(DiagnosticCode::SurfaceShape, nodedef->getName(), "unknown brshape '" + shape + "' (slab or slab+glint)");
						}
						def.surface = *parsed;
					}
					index = m_b.AddCustomDef(std::move(def));
					m_customDefs[nodedef->getName()] = index;
				}
				const CustomNodeDef& def = m_b.Graph().customDefs[index];
				Gathered g = Gather(scope, node, nodedef, [&](const std::string& input) -> std::optional<BaseType> {
					for (const FunctionParameter& p : def.inputs) {
						if (p.name == input) {
							return p.type.base;
						}
					}
					return std::nullopt;
				});
				std::vector<Arg> args;
				const auto paramName = [&](const std::string& input) -> std::string_view {
					for (const FunctionParameter& p : def.inputs) {
						if (p.name == input) {
							return p.name;
						}
					}
					return {};
				};
				ToArgs(g, args, paramName);
				// Unset inputs with a defaultgeomprop read the geometric property, as a definition's would.
				for (const mx::InputPtr& in : nodedef->getActiveInputs()) {
					const Bound* given = g.Find(in->getName());
					if ((!given || given->kind == Bound::Kind::Unset) && in->hasDefaultGeomPropString()) {
						args.emplace_back(paramName(in->getName()), m_b.Geomprop(in->getDefaultGeomPropString()));
					}
				}
				const NodeId id = m_b.Custom(index, args, NameOf(scope, node));
				NodeOut out;
				const CustomNodeDef& after = m_b.Graph().customDefs[index];
				for (uint32_t k = 0; k < after.outputs.size(); ++k) {
					out.outputs.emplace_back(after.outputs[k].name, Port{ id, k });
				}
				return out;
			}

			// --- Materials ---

			// One input of a material or shader node: its value, or the definition's default, or nothing.
			Bound MaterialInput(int scope, const mx::ConstNodePtr& node, const mx::ConstNodeDefPtr& nodedef, const std::string& name, BaseType type) {
				const mx::ConstInputPtr in = node->getInput(name);
				if (in) {
					if (ParseType(in->getType()) != type) {
						Throw(DiagnosticCode::TypeMismatch, in->getNamePath(), "input '" + name + "' is declared " + in->getType() + ", expected " + TypeName(type));
					}
					Bound r = ResolveInput(scope, in, type, nodedef);
					if (r.kind != Bound::Kind::Unset) {
						return r;
					}
				}
				const mx::ConstInputPtr declared = nodedef ? nodedef->getActiveInput(name) : nullptr;
				if (declared && declared->hasDefaultGeomPropString()) {
					Bound r;
					r.kind = Bound::Kind::Connected;
					r.port = m_b.Geomprop(declared->getDefaultGeomPropString());
					return r;
				}
				if (declared && declared->hasValueString()) {
					return Literal(scope, declared, type, {});
				}
				return {};
			}

			void CheckInputs(const mx::ConstNodePtr& node, const mx::ConstNodeDefPtr& nodedef) {
				for (const mx::InputPtr& in : node->getInputs()) {
					if (!nodedef->getActiveInput(in->getName())) {
						Throw(DiagnosticCode::LoadFailed, in->getNamePath(), "input '" + in->getName() + "' is not an input of " + nodedef->getName());
					}
				}
			}

			void LoadBrMaterial(const mx::ConstNodePtr& material) {
				const mx::ConstNodeDefPtr nodedef = material->getNodeDef(mx::EMPTY_STRING, true);
				if (!nodedef) {
					Throw(DiagnosticCode::UnknownNode, material->getNamePath(), "no definition of br_material for this node");
				}
				CheckInputs(material, nodedef);
				MaterialOutputs& o = m_b.Outputs();
				const auto port = [&](const std::string& name, BaseType type) -> Port {
					const mx::ConstInputPtr in = material->getInput(name);
					if (!in) {
						return {};
					}
					if (ParseType(in->getType()) != type) {
						Throw(DiagnosticCode::TypeMismatch, in->getNamePath(), "input '" + name + "' is declared " + in->getType() + ", expected " + TypeName(type));
					}
					const Bound r = ResolveInput(0, in, type, nodedef);
					return r.kind == Bound::Kind::Unset ? Port{} : Materialize(r, type, in->getNamePath());
				};
				o.surface = port("surface", BaseType::Surface);
				o.coverage = port("coverage", BaseType::Float);
				o.alphaCutoff = port("alpha_cutoff", BaseType::Float);
				o.occlusion = port("occlusion", BaseType::Float);
				o.displacement = material->getInput("displacement_vector") ? port("displacement_vector", BaseType::Vector3) : port("displacement", BaseType::Float);
				const Port blendHeight = port("blend_height", BaseType::Float);
				if (blendHeight.Valid()) {
					o.blend.push_back({ "height", blendHeight });
				}
				const Bound mode = MaterialInput(0, material, nodedef, "alpha_mode", BaseType::String);
				if (mode.kind == Bound::Kind::Literal) {
					o.alphaMode = mode.value.s == "mask" ? AlphaMode::Mask : (mode.value.s == "blend" ? AlphaMode::Blend : AlphaMode::Opaque);
				}
				const Bound twoSided = MaterialInput(0, material, nodedef, "two_sided", BaseType::Boolean);
				o.twoSided = twoSided.kind == Bound::Kind::Literal && twoSided.value.b;
			}

			void LoadSurfaceMaterial(const mx::ConstNodePtr& material) {
				const mx::ConstInputPtr in = material->getInput("surfaceshader");
				if (!in) {
					Throw(DiagnosticCode::LoadFailed, material->getNamePath(), "surfacematerial without a surfaceshader");
				}
				if (material->getInput("displacementshader")) {
					m_diagnostics.push_back(Make(Severity::Warning, DiagnosticCode::NotImplemented, material->getNamePath(),
						"displacementshader is not mapped (OP9's library functions)"));
				}
				// The shader node: in the document, or behind a node graph's output.
				int scope = 0;
				mx::ConstNodePtr shader;
				if (in->hasNodeName()) {
					shader = FindNode(0, in->getNodeName());
				} else if (in->hasNodeGraphString()) {
					const mx::ElementPtr child = m_doc->getChild(in->getNodeGraphString());
					const mx::ConstNodeGraphPtr graph = child ? child->asA<mx::NodeGraph>() : nullptr;
					const mx::ConstOutputPtr out = graph ? (in->hasOutputString() ? graph->getOutput(in->getOutputString()) : graph->getOutputs().front()) : nullptr;
					if (out && out->hasNodeName()) {
						scope = CompoundScope(graph);
						shader = FindNode(scope, out->getNodeName());
					}
				}
				if (!shader) {
					Throw(DiagnosticCode::InvalidReference, in->getNamePath(), "the surfaceshader connects to no shader node");
				}
				const mx::ConstNodeDefPtr nodedef = shader->getNodeDef(mx::EMPTY_STRING, true);
				const std::string category = shader->getCategory();
				if (!nodedef) {
					Throw(shader->hasVersionString() ? DiagnosticCode::UnknownVersion : DiagnosticCode::UnknownNode, shader->getNamePath(),
						"no definition of " + category + (shader->hasVersionString() ? " version " + shader->getVersionString() : std::string()));
				}
				const StandardShader kind = RecogniseShader(nodedef->getName());
				if (kind == StandardShader::None) {
					if (IsStandardShaderNode(category)) {
						Throw(DiagnosticCode::UnknownVersion, shader->getNamePath(),
							category + " version " + nodedef->getVersionString() + " (" + nodedef->getName() + ") is not a recognised version");
					}
					Throw(DiagnosticCode::LoadFailed, shader->getNamePath(),
						"shader " + category + " is not mapped: only the standard surface shaders are (BSDF graph translation is OP9's)");
				}
				CheckInputs(shader, nodedef);
				StandIn s{ *this, scope, shader, nodedef };
				switch (kind) {
				case StandardShader::OpenPbr: s.OpenPbr(); break;
				case StandardShader::StandardSurface: s.StandardSurface(); break;
				case StandardShader::GltfPbr: s.GltfPbr(); break;
				case StandardShader::UsdPreviewSurface: s.UsdPreviewSurface(); break;
				case StandardShader::None: break;
				}
				// Inputs the mapping does not read are reported, so a document is not silently simplified.
				std::string unread;
				for (const mx::InputPtr& i : shader->getInputs()) {
					if (!s.read.count(i->getName())) {
						unread += (unread.empty() ? "" : ", ") + i->getName();
					}
				}
				if (!unread.empty()) {
					m_diagnostics.push_back(Make(Severity::Note, DiagnosticCode::NotImplemented, shader->getNamePath(),
						category + " ignores: " + unread));
				}
			}

			// The standard surface shaders (plan §3.0) through brlib's surface functions (brlib_ng.mtlx, OP9.5): a base function and
			// one function per layer the shader has (a coat, a sheen or fuzz), each called only when its weight is connected or a
			// literal other than 0, so which closures exist is structure. Opacity becomes coverage. UsdPreviewSurface is still a
			// stand-in built here (Base, Coat) until OP9.6.
			struct StandIn {
				Loader& l;
				int scope;
				mx::ConstNodePtr node;
				mx::ConstNodeDefPtr nodedef;
				std::set<std::string> read;

				MaterialGraphBuilder& B() { return l.m_b; }

				Bound Get(const std::string& name, BaseType type) {
					read.insert(name);
					return l.MaterialInput(scope, node, nodedef, name, type);
				}
				Port P(const std::string& name, BaseType type) { return l.Materialize(Get(name, type), type, node->getNamePath() + "/" + name); }
				// Whether an input selects structure: connected, or a literal other than `neutral`.
				bool Present(const std::string& name, BaseType type, double neutral) {
					const Bound b = Get(name, type);
					if (b.kind == Bound::Kind::Connected) {
						return true;
					}
					if (b.kind == Bound::Kind::Unset) {
						return false;
					}
					for (uint32_t c = 0; c < b.value.Components(); ++c) {
						if (b.value.f[c] != neutral) {
							return true;
						}
					}
					return false;
				}
				bool Connected(const std::string& name, BaseType type) { return Get(name, type).kind == Bound::Kind::Connected; }

				Port Op2(const char* op, BaseType type, Port a, Port b) { return { B().Node(op, type, { Arg("in1", a), Arg("in2", b) }), 0 }; }
				Port Mul(BaseType type, Port a, Port b) { return Op2("multiply", type, a, b); }
				Port OneMinus(Port x) { return Op2("subtract", BaseType::Float, B().Float(1.0), x); }
				Port Lerp(BaseType type, Port bg, Port fg, Port mix) { return { B().Node("mix", type, { Arg("bg", bg), Arg("fg", fg), Arg("mix", mix) }), 0 }; }
				Port Grey(Port x) { return Mul(BaseType::Color3, B().Color(1.0, 1.0, 1.0), x); }
				// Normal-incidence reflectance of a dielectric of index `ior` in air: ((ior - 1) / (ior + 1))^2.
				Port F0(Port ior) {
					const Port a = Op2("subtract", BaseType::Float, ior, B().Float(1.0));
					const Port b = Op2("add", BaseType::Float, ior, B().Float(1.0));
					const Port r = Op2("divide", BaseType::Float, a, b);
					return Mul(BaseType::Float, r, r);
				}

				// The shader's inputs (with their types) as the function's arguments of the same names; an input marked
				// ifConnected is passed only when connected (a normal: unconnected, the function's own geometric normal).
				struct In {
					const char* name;
					BaseType type;
					bool ifConnected = false;
				};
				std::vector<Arg> Args(std::initializer_list<In> inputs) {
					std::vector<Arg> args;
					for (const In& in : inputs) {
						if (in.ifConnected && !Connected(in.name, in.type)) {
							continue;
						}
						args.emplace_back(in.name, P(in.name, in.type));
					}
					return args;
				}
				// A call of the brlib surface function `definition`; a layer function gets the surface beneath as `base`.
				Port Call(const char* definition, std::vector<Arg> args, const char* suffix, std::optional<Port> base = std::nullopt) {
					if (base) {
						args.emplace_back("base", *base);
					}
					const uint32_t fn = slab::mg::library::LibraryFunction(B(), definition);
					return { B().Call(fn, args, node->getName() + "/" + suffix), 0 };
				}

				// UsdPreviewSurface's stand-in pieces (OP9.6 moves it onto a brlib function).
				Port Base(Port baseColor, Port metal, Port f0Dielectric, Port roughness, Port emission, std::optional<Port> normal) {
					std::vector<Arg> args;
					args.emplace_back("diffuse_albedo", Mul(BaseType::Color3, baseColor, OneMinus(metal)));
					args.emplace_back("f0", Lerp(BaseType::Color3, f0Dielectric, baseColor, metal));
					args.emplace_back("roughness", roughness);
					args.emplace_back("emission", emission);
					if (normal) {
						args.emplace_back("normal", *normal);
					}
					return { B().Closure("br_slab", args, node->getName() + "/base"), 0 };
				}
				Port Coat(Port surface, Port weight, Port roughness, Port ior) {
					std::vector<Arg> args;
					args.emplace_back("diffuse_albedo", Value::Color3(0, 0, 0));
					args.emplace_back("f0", Grey(F0(ior)));
					args.emplace_back("roughness", roughness);
					args.emplace_back("medium", Value::Boolean(true));
					args.emplace_back("medium_transmittance", B().Color(1.0, 1.0, 1.0));
					args.emplace_back("medium_distance", kStandInCoatThickness);
					const Port coat{ B().Closure("br_slab", args, node->getName() + "/coat"), 0 };
					const Port top{ B().Weight(coat, weight, node->getName() + "/coat_weight"), 0 };
					return { B().Layer(top, surface, kStandInCoatThickness, 1.0, node->getName() + "/coat_layer"), 0 };
				}

				void OpenPbr() {
					Port surface = Call("ND_br_open_pbr_base",
						Args({ { "base_weight", BaseType::Float }, { "base_color", BaseType::Color3 }, { "base_metalness", BaseType::Float },
							{ "base_diffuse_roughness", BaseType::Float }, { "specular_weight", BaseType::Float }, { "specular_color", BaseType::Color3 },
							{ "specular_roughness", BaseType::Float }, { "specular_ior", BaseType::Float }, { "emission_luminance", BaseType::Float },
							{ "emission_color", BaseType::Color3 }, { "geometry_normal", BaseType::Vector3, true } }),
						"base");
					const bool coat = Present("coat_weight", BaseType::Float, 0.0);
					if (coat) {
						surface = Call("ND_br_open_pbr_coat",
							Args({ { "coat_weight", BaseType::Float }, { "coat_color", BaseType::Color3 }, { "coat_roughness", BaseType::Float },
								{ "coat_ior", BaseType::Float }, { "coat_darkening", BaseType::Float }, { "geometry_coat_normal", BaseType::Vector3, true } }),
							"coat", surface);
					}
					if (Present("fuzz_weight", BaseType::Float, 0.0)) {
						// The fuzz follows the base's normal when there is no coat, else the geometric one (br_openpbr_surface's rule).
						surface = Call("ND_br_open_pbr_fuzz",
							Args({ { "fuzz_weight", BaseType::Float }, { "fuzz_color", BaseType::Color3 }, { "fuzz_roughness", BaseType::Float },
								{ "geometry_normal", BaseType::Vector3, !coat } }),
							"fuzz", surface);
					}
					B().Outputs().surface = surface;
					if (Present("geometry_opacity", BaseType::Float, 1.0)) {
						B().Outputs().coverage = P("geometry_opacity", BaseType::Float);
						B().Outputs().alphaMode = AlphaMode::Blend;
					}
				}

				void StandardSurface() {
					Port surface = Call("ND_br_standard_surface_base",
						Args({ { "base", BaseType::Float }, { "base_color", BaseType::Color3 }, { "diffuse_roughness", BaseType::Float },
							{ "metalness", BaseType::Float }, { "specular", BaseType::Float }, { "specular_color", BaseType::Color3 },
							{ "specular_roughness", BaseType::Float }, { "specular_IOR", BaseType::Float }, { "emission", BaseType::Float },
							{ "emission_color", BaseType::Color3 }, { "normal", BaseType::Vector3, true } }),
						"base");
					const bool coat = Present("coat", BaseType::Float, 0.0);
					if (coat) {
						surface = Call("ND_br_standard_surface_coat",
							Args({ { "coat", BaseType::Float }, { "coat_color", BaseType::Color3 }, { "coat_roughness", BaseType::Float },
								{ "coat_IOR", BaseType::Float }, { "coat_normal", BaseType::Vector3, true } }),
							"coat", surface);
					}
					if (Present("sheen", BaseType::Float, 0.0)) {
						surface = Call("ND_br_standard_surface_sheen",
							Args({ { "sheen", BaseType::Float }, { "sheen_color", BaseType::Color3 }, { "sheen_roughness", BaseType::Float },
								{ "normal", BaseType::Vector3, !coat } }),
							"sheen", surface);
					}
					B().Outputs().surface = surface;
					if (Present("opacity", BaseType::Color3, 1.0)) {
						B().Outputs().coverage = { B().Node("extract", BaseType::Float, { Arg("in", P("opacity", BaseType::Color3)), Arg("index", Value::Integer(0)) }), 0 };
						B().Outputs().alphaMode = AlphaMode::Blend;
					}
				}

				void GltfPbr() {
					Port surface = Call("ND_br_gltf_pbr_base",
						Args({ { "base_color", BaseType::Color3 }, { "metallic", BaseType::Float }, { "roughness", BaseType::Float },
							{ "normal", BaseType::Vector3, true }, { "specular", BaseType::Float }, { "specular_color", BaseType::Color3 },
							{ "ior", BaseType::Float }, { "emissive", BaseType::Color3 }, { "emissive_strength", BaseType::Float } }),
						"base");
					const bool coat = Present("clearcoat", BaseType::Float, 0.0);
					if (coat) {
						surface = Call("ND_br_gltf_clearcoat",
							Args({ { "clearcoat", BaseType::Float }, { "clearcoat_roughness", BaseType::Float }, { "clearcoat_normal", BaseType::Vector3, true } }),
							"clearcoat", surface);
					}
					if (Present("sheen_color", BaseType::Color3, 0.0)) {
						std::vector<Arg> args = Args({ { "sheen_color", BaseType::Color3 }, { "sheen_roughness", BaseType::Float } });
						if (!coat && Connected("normal", BaseType::Vector3)) {
							args.emplace_back("normal", P("normal", BaseType::Vector3));
						}
						surface = Call("ND_br_gltf_sheen", std::move(args), "sheen", surface);
					}
					MaterialOutputs& o = B().Outputs();
					o.surface = surface;
					if (Present("occlusion", BaseType::Float, 1.0)) {
						o.occlusion = P("occlusion", BaseType::Float);
					}
					const Bound mode = Get("alpha_mode", BaseType::Integer);
					const int32_t alphaMode = mode.kind == Bound::Kind::Literal ? mode.value.i : 0;
					if (alphaMode == 1 || alphaMode == 2) {
						o.alphaMode = alphaMode == 1 ? AlphaMode::Mask : AlphaMode::Blend;
						o.coverage = P("alpha", BaseType::Float);
						o.alphaCutoff = P("alpha_cutoff", BaseType::Float);
					}
				}

				void UsdPreviewSurface() {
					const Port diffuse = P("diffuseColor", BaseType::Color3);
					const Bound workflow = Get("useSpecularWorkflow", BaseType::Integer);
					const bool specularWorkflow = workflow.kind == Bound::Kind::Literal && workflow.value.i != 0;
					Port metal = specularWorkflow ? B().Float(0.0) : P("metallic", BaseType::Float);
					const Port f0d = specularWorkflow ? P("specularColor", BaseType::Color3) : Grey(F0(P("ior", BaseType::Float)));
					std::optional<Port> normal;
					if (Connected("normal", BaseType::Vector3)) {
						// UsdPreviewSurface's normal is a tangent-space direction; normalmap decodes 2 in - 1.
						const Port encoded = Op2("add", BaseType::Vector3, Mul(BaseType::Vector3, P("normal", BaseType::Vector3), B().Float(0.5)), B().Float(0.5));
						normal = Port{ B().Node("normalmap", BaseType::Vector3, { Arg("in", encoded) }), 0 };
					}
					Port surface = Base(diffuse, metal, f0d, P("roughness", BaseType::Float), P("emissiveColor", BaseType::Color3), normal);
					if (Present("clearcoat", BaseType::Float, 0.0)) {
						surface = Coat(surface, P("clearcoat", BaseType::Float), P("clearcoatRoughness", BaseType::Float), B().Float(1.5));
					}
					MaterialOutputs& o = B().Outputs();
					o.surface = surface;
					if (Present("opacityThreshold", BaseType::Float, 0.0)) {
						o.alphaMode = AlphaMode::Mask;
						o.coverage = P("opacity", BaseType::Float);
						o.alphaCutoff = P("opacityThreshold", BaseType::Float);
					} else if (Present("opacity", BaseType::Float, 1.0)) {
						o.alphaMode = AlphaMode::Blend;
						o.coverage = P("opacity", BaseType::Float);
					}
					if (Present("occlusion", BaseType::Float, 1.0)) {
						o.occlusion = P("occlusion", BaseType::Float);
					}
					if (Present("displacement", BaseType::Float, 0.0)) {
						o.displacement = P("displacement", BaseType::Float);
					}
				}
			};

			const Libraries::Impl& m_libraries;
			mx::DocumentPtr m_doc;
			const LoadOptions& m_options;
			MaterialGraphBuilder m_b;
			std::vector<Diagnostic> m_diagnostics;
			std::deque<Scope> m_scopes;
			std::map<std::string, int> m_compound;
			std::map<std::string, uint32_t> m_customDefs;
			std::map<std::string, uint32_t> m_foldFunctions; // a fold's body, by definition name
		};

		// Runs `body`, turning load errors and builder errors into a diagnostic. Returns false on error.
		template <class F>
		bool Guarded(std::vector<Diagnostic>& diagnostics, const std::string& subject, F&& body) {
			try {
				body();
				return true;
			} catch (const LoadError& e) {
				diagnostics.push_back(Make(Severity::Error, e.code, e.node.empty() ? subject : e.node, e.what()));
			} catch (const std::exception& e) {
				diagnostics.push_back(Make(Severity::Error, DiagnosticCode::LoadFailed, subject, e.what()));
			}
			return false;
		}

		LoadResult LoadDocument(const Libraries& libraries, const mx::DocumentPtr& doc, const LoadOptions& options) {
			LoadResult result;
			doc->setDataLibrary(libraries.Get().doc);
			std::string message;
			if (!doc->validate(&message)) {
				result.diagnostics.push_back(Make(Severity::Error, DiagnosticCode::LoadFailed, doc->getSourceUri(), "MaterialX validate() fails:\n" + message));
			}
			Libraries::Impl units = { nullptr, libraries.Get().unitScales, libraries.Get().providerDefinitions };
			ReadUnitScales(doc, units.unitScales);

			for (const mx::ElementPtr& child : doc->getChildren()) {
				const mx::ConstNodePtr node = child->asA<mx::Node>();
				if (!node || (node->getCategory() != "br_material" && node->getCategory() != "surfacematerial")) {
					continue;
				}
				LoadedMaterial m;
				m.name = node->getName();
				Loader loader(units, doc, options, m.name);
				const bool ok = Guarded(loader.Diagnostics(), node->getNamePath(), [&] { loader.LoadMaterial(node); });
				m.diagnostics = std::move(loader.Diagnostics());
				m.graph = loader.Builder().Build();
				if (ok) {
					const std::vector<Diagnostic> validation = ValidateGraph(m.graph);
					m.diagnostics.insert(m.diagnostics.end(), validation.begin(), validation.end());
				}
				m.proxy = HasErrors(m.diagnostics);
				result.materials.push_back(std::move(m));
			}

			if (options.valueGraphs) {
				const auto addGraph = [&](const std::string& name, const std::vector<mx::OutputPtr>& outputs, const mx::ConstNodeGraphPtr& graph) {
					LoadedValueGraph v;
					v.name = name;
					Loader loader(units, doc, options, name);
					for (const mx::OutputPtr& out : outputs) {
						const BaseType type = ParseType(out->getType());
						if (!(IsFloatValued(type) || type == BaseType::Integer || type == BaseType::Boolean)) {
							v.skipped.push_back(out->getName());
							loader.Diagnostics().push_back(
								Make(Severity::Note, DiagnosticCode::NotImplemented, out->getNamePath(), "output type " + out->getType() + " is not a value"));
							continue;
						}
						Port port;
						const bool ok = Guarded(loader.Diagnostics(), out->getNamePath(),
							[&] { port = graph ? loader.LoadGraphOutput(graph, out) : loader.LoadDocumentOutput(out); });
						if (ok) {
							v.outputs.emplace_back(out->getName(), port);
						} else {
							v.skipped.push_back(out->getName());
						}
					}
					v.diagnostics = std::move(loader.Diagnostics());
					v.graph = loader.Builder().Build();
					// A value graph has no surface: validation's missing-surface error does not apply.
					for (const Diagnostic& d : ValidateGraph(v.graph)) {
						if (d.code != DiagnosticCode::BadOutput || d.message.rfind("the material has no surface", 0) != 0) {
							v.diagnostics.push_back(d);
						}
					}
					result.valueGraphs.push_back(std::move(v));
				};
				std::vector<mx::OutputPtr> documentOutputs;
				for (const mx::ElementPtr& child : doc->getChildren()) {
					if (const mx::NodeGraphPtr graph = child->asA<mx::NodeGraph>(); graph && !graph->hasNodeDefString()) {
						addGraph(graph->getName(), graph->getOutputs(), graph);
					} else if (const mx::OutputPtr out = child->asA<mx::Output>()) {
						documentOutputs.push_back(out);
					}
				}
				if (!documentOutputs.empty()) {
					addGraph("(document)", documentOutputs, nullptr);
				}
			}
			return result;
		}

	} // namespace

	// --- Library functions ---

	std::vector<LoadedFunction> LoadLibraryFunctions(const Libraries& libraries, std::string_view prefix) {
		const mx::DocumentPtr& library = libraries.Get().doc;
		mx::DocumentPtr doc = mx::createDocument();
		doc->setDataLibrary(library);
		const LoadOptions options;
		std::vector<mx::NodeGraphPtr> graphs;
		for (const mx::NodeGraphPtr& graph : library->getNodeGraphs()) {
			if (graph->getNodeDefString().rfind(prefix, 0) == 0) {
				graphs.push_back(graph);
			}
		}
		std::sort(graphs.begin(), graphs.end(),
			[](const mx::NodeGraphPtr& a, const mx::NodeGraphPtr& b) { return a->getNodeDefString() < b->getNodeDefString(); });
		std::vector<LoadedFunction> result;
		for (const mx::NodeGraphPtr& graph : graphs) {
			LoadedFunction f;
			f.definition = graph->getNodeDefString();
			const mx::NodeDefPtr nodedef = library->getNodeDef(f.definition);
			if (!nodedef) {
				f.diagnostics.push_back(Make(Severity::Error, DiagnosticCode::InvalidReference, graph->getName(), "no node definition " + f.definition));
				result.push_back(std::move(f));
				continue;
			}
			f.node = nodedef->getNodeString();
			Loader loader(libraries.Get(), doc, options, f.definition);
			std::vector<std::pair<std::string, Port>> outputs;
			const bool ok = Guarded(loader.Diagnostics(), f.definition, [&] { outputs = loader.LoadFunctionBody(nodedef, graph); });
			f.diagnostics = std::move(loader.Diagnostics());
			MaterialGraphBuilder outer(f.definition);
			if (ok) {
				f.function = outer.AddFunction(f.definition, f.node, std::move(loader.Builder()), std::move(outputs));
			}
			f.graph = outer.Build();
			if (ok) {
				// A function has no surface: validation's missing-surface error does not apply.
				for (const Diagnostic& d : ValidateGraph(f.graph)) {
					if (d.code != DiagnosticCode::BadOutput || d.message.rfind("the material has no surface", 0) != 0) {
						f.diagnostics.push_back(d);
					}
				}
			}
			result.push_back(std::move(f));
		}
		return result;
	}

	// --- Libraries ---

	Libraries::Libraries(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
	Libraries::~Libraries() = default;

	std::shared_ptr<const Libraries> Libraries::Load(const std::filesystem::path& mtlxLibraries, const std::filesystem::path& brlib,
		std::span<const std::filesystem::path> moduleLibraries) {
		auto impl = std::make_unique<Impl>();
		impl->doc = mx::createDocument();
		const mx::FileSearchPath search(mx::FilePath(mtlxLibraries.generic_string()));
		const mx::FilePathVec folders = { mx::FilePath("targets"), mx::FilePath("stdlib"), mx::FilePath("pbrlib"), mx::FilePath("bxdf") };
		const mx::StringSet loaded = mx::loadLibraries(folders, search, impl->doc);
		if (loaded.empty()) {
			throw std::runtime_error("no MaterialX libraries under " + mtlxLibraries.string());
		}
		const mx::StringSet brlibLoaded = mx::loadLibraries({ mx::FilePath(brlib.generic_string()) }, mx::FileSearchPath(), impl->doc);
		if (brlibLoaded.empty()) {
			throw std::runtime_error("no brlib under " + brlib.string());
		}
		for (const std::filesystem::path& file : moduleLibraries) {
			if (!std::filesystem::is_regular_file(file)) {
				throw std::runtime_error("no module library " + file.string());
			}
			mx::DocumentPtr module = mx::createDocument();
			mx::readFromXmlFile(module, mx::FilePath(file.generic_string()));
			for (const mx::ImplementationPtr& implementation : module->getImplementations()) {
				if (implementation->getTarget() == "brhlsl" && implementation->hasNodeDefString()) {
					impl->providerDefinitions.insert(implementation->getNodeDefString());
				}
			}
			// Definitions only: a provider library's declarations (br_external record lists and the like) are the provider
			// registry's, not nodes of the documents that import it.
			std::vector<std::string> declarations;
			for (const mx::ElementPtr& child : module->getChildren()) {
				if (!child->isA<mx::NodeDef>() && !child->isA<mx::Implementation>() && !child->isA<mx::NodeGraph>() && !child->isA<mx::TypeDef>()) {
					declarations.push_back(child->getName());
				}
			}
			for (const std::string& name : declarations) {
				module->removeChild(name);
			}
			impl->doc->importLibrary(module);
		}
		ReadUnitScales(impl->doc, impl->unitScales);
		return std::shared_ptr<const Libraries>(new Libraries(std::move(impl)));
	}

	size_t Libraries::NodeDefCount() const { return m_impl->doc->getNodeDefs().size(); }

	// --- Loading ---

	bool LoadResult::HasErrors() const {
		if (slab::mg::HasErrors(diagnostics)) {
			return true;
		}
		return std::any_of(materials.begin(), materials.end(), [](const LoadedMaterial& m) { return m.proxy; });
	}

	const LoadedMaterial* LoadResult::Find(std::string_view material) const {
		for (const LoadedMaterial& m : materials) {
			if (m.name == material) {
				return &m;
			}
		}
		return nullptr;
	}

	LoadResult LoadFile(const Libraries& libraries, const std::filesystem::path& document, const LoadOptions& options) {
		mx::DocumentPtr doc = mx::createDocument();
		try {
			mx::readFromXmlFile(doc, mx::FilePath(document.generic_string()));
		} catch (const std::exception& e) {
			LoadResult r;
			r.diagnostics.push_back(Make(Severity::Error, DiagnosticCode::LoadFailed, document.string(), std::string("read failed: ") + e.what()));
			return r;
		}
		return LoadDocument(libraries, doc, options);
	}

	LoadResult LoadString(const Libraries& libraries, std::string_view xml, const LoadOptions& options) {
		mx::DocumentPtr doc = mx::createDocument();
		try {
			mx::readFromXmlString(doc, std::string(xml));
		} catch (const std::exception& e) {
			LoadResult r;
			r.diagnostics.push_back(Make(Severity::Error, DiagnosticCode::LoadFailed, "(string)", std::string("read failed: ") + e.what()));
			return r;
		}
		return LoadDocument(libraries, doc, options);
	}

} // namespace materials::mtlx
