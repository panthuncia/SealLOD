#include "SlabCore/MaterialGraph.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>

#include "SlabCore/SlabKinds.h"

namespace slab::mg {

	namespace {

		[[noreturn]] void Fail(const std::string& message) { throw std::invalid_argument(message); }

		// --- Kind schemas -----------------------------------------------------------------------------------------------

		struct KindRegistry {
			std::mutex mutex;
			std::deque<KindSchema> schemas; // stable references: GetKindSchema hands them out
		};

		struct ExtensionRegistry {
			std::mutex mutex;
			std::deque<ExtensionSchema> schemas;
		};
		ExtensionRegistry& Extensions() {
			static ExtensionRegistry registry;
			return registry;
		}

		KindSchema SchemaFromNodeDef(std::string_view nodedef, ClosureKind kind, std::initializer_list<std::pair<std::string_view, KindInputRole>> roles) {
			const NodeDefId id = FindNodeDef(nodedef);
			if (id == kInvalid) {
				Fail("brlib has no node definition " + std::string(nodedef));
			}
			const NodeDef& def = GetNodeDef(id);
			KindSchema schema;
			schema.node = def.node;
			schema.nodedef = def.name;
			schema.kind = kind;
			for (const NodeDefInput& in : def.inputs) {
				KindSchemaInput input;
				input.name = in.name;
				input.type = { in.type, in.name == "normal" ? Space::World : Space::None };
				input.defaultValue = in.defaultValue;
				input.isStatic = in.uniform;
				input.geometricNormal = in.defaultGeomprop == "Nworld";
				bool found = false;
				for (const auto& [name, role] : roles) {
					if (name == in.name) {
						input.role = role;
						found = true;
					}
				}
				if (!found) {
					Fail("kind schema " + schema.node + ": no role for input " + in.name);
				}
				schema.inputs.push_back(std::move(input));
			}
			return schema;
		}

		KindRegistry& Kinds() {
			static KindRegistry registry;
			static std::once_flag once;
			std::call_once(once, [] {
				KindRegistry& r = registry;
				r.schemas.push_back(SchemaFromNodeDef("ND_br_slab", ClosureKind::Slab,
					{ { "diffuse_albedo", KindInputRole::DiffuseAlbedo }, { "f0", KindInputRole::F0 }, { "f90", KindInputRole::F90 },
						{ "roughness", KindInputRole::Roughness }, { "diffuse_roughness", KindInputRole::DiffuseRoughness },
						{ "emission", KindInputRole::Emission }, { "medium", KindInputRole::Medium },
						{ "medium_transmittance", KindInputRole::MediumTransmittance }, { "medium_distance", KindInputRole::MediumDistance },
						{ "glint", KindInputRole::Glint }, { "glint_density", KindInputRole::GlintDensity },
						{ "glint_micro_roughness", KindInputRole::GlintMicroRoughness }, { "glint_filter_width", KindInputRole::GlintFilterWidth },
						{ "glint_texcoord", KindInputRole::GlintTexcoord }, { "normal", KindInputRole::Normal } }));
				r.schemas.push_back(SchemaFromNodeDef("ND_br_fuzz", ClosureKind::Fuzz,
					{ { "color", KindInputRole::DiffuseAlbedo }, { "roughness", KindInputRole::Roughness }, { "normal", KindInputRole::Normal } }));
			});
			return registry;
		}

		std::string SpaceSuffix(Space space) {
			std::string s = SpaceName(space);
			return s;
		}

		bool IsVectorType(BaseType t) { return t == BaseType::Vector2 || t == BaseType::Vector3 || t == BaseType::Vector4; }

		// Element-wise and selecting operations: their output carries the common space of their same-typed vector operands.
		bool PropagatesSpace(Op op) {
			switch (op) {
			case Op::Add:
			case Op::Subtract:
			case Op::Multiply:
			case Op::Divide:
			case Op::Mix:
			case Op::Min:
			case Op::Max:
			case Op::Clamp:
			case Op::Normalize:
			case Op::Invert:
			case Op::Absval:
			case Op::Crossproduct:
			case Op::Ifgreater:
			case Op::Ifgreatereq:
			case Op::Ifequal:
			case Op::Dot:
			case Op::Rotate3d:
			case Op::Dotproduct: return true;
			default: return false;
			}
		}

		std::string LiteralString(const MaterialGraph& graph, const GraphBody& body, NodeId node, std::string_view input) {
			const uint32_t k = InputIndexOf(graph, body, node, input);
			if (k == kInvalid) {
				return {};
			}
			const Input& in = body.inputs[body.nodes[node].firstInput + k];
			if (in.source != InputSource::Literal || in.literal >= graph.literals.size()) {
				return {};
			}
			return graph.literals[in.literal].s;
		}

		int32_t LiteralInteger(const MaterialGraph& graph, const GraphBody& body, NodeId node, std::string_view input) {
			const uint32_t k = InputIndexOf(graph, body, node, input);
			if (k == kInvalid) {
				return 0;
			}
			const Input& in = body.inputs[body.nodes[node].firstInput + k];
			if (in.source != InputSource::Literal || in.literal >= graph.literals.size()) {
				return 0;
			}
			return graph.literals[in.literal].i;
		}

	} // namespace

	// --- Names ----------------------------------------------------------------------------------------------------------

	const char* NodeClassName(NodeClass cls) {
		switch (cls) {
		case NodeClass::Value: return "value";
		case NodeClass::External: return "external";
		case NodeClass::Closure: return "closure";
		case NodeClass::Mix: return "mix";
		case NodeClass::Weight: return "weight";
		case NodeClass::Layer: return "layer";
		case NodeClass::Call: return "call";
		case NodeClass::Custom: return "custom";
		case NodeClass::Parameter: return "parameter";
		case NodeClass::Extension: return "extension";
		case NodeClass::Fold: return "fold";
		}
		return "?";
	}

	const char* FoldCombineName(FoldCombine combine) {
		switch (combine) {
		case FoldCombine::Sum: return "sum";
		case FoldCombine::Argmax: return "argmax";
		case FoldCombine::Parameter: return "parameter";
		case FoldCombine::Exact: return "exact";
		}
		return "?";
	}

	std::optional<FoldCombine> ParseFoldCombine(std::string_view text) {
		for (FoldCombine c : { FoldCombine::Sum, FoldCombine::Argmax, FoldCombine::Parameter, FoldCombine::Exact }) {
			if (text == FoldCombineName(c)) {
				return c;
			}
		}
		return std::nullopt;
	}

	const char* MissingPolicyName(MissingPolicy policy) {
		switch (policy) {
		case MissingPolicy::Default: return "default";
		case MissingPolicy::Marker: return "marker";
		case MissingPolicy::Required: return "required";
		}
		return "default";
	}

	const char* SliceName(Slice slice) {
		switch (slice) {
		case Slice::Coverage: return "coverage";
		case Slice::Displacement: return "displacement";
		case Slice::Surface: return "surface";
		}
		return "?";
	}

	std::optional<uint32_t> ParseStages(std::string_view text) {
		uint32_t mask = 0;
		size_t start = 0;
		while (start <= text.size()) {
			size_t end = text.find(',', start);
			if (end == std::string_view::npos) {
				end = text.size();
			}
			std::string_view t = text.substr(start, end - start);
			while (!t.empty() && t.front() == ' ') {
				t.remove_prefix(1);
			}
			while (!t.empty() && t.back() == ' ') {
				t.remove_suffix(1);
			}
			if (t == "all") {
				mask |= kSliceAll;
			} else if (t == "coverage") {
				mask |= kSliceCoverage;
			} else if (t == "displacement") {
				mask |= kSliceDisplacement;
			} else if (t == "surface" || t == "surfacelite") {
				mask |= kSliceSurface;
			} else if (!t.empty()) {
				return std::nullopt;
			}
			start = end + 1;
		}
		return mask;
	}

	const char* AlphaModeName(AlphaMode mode) {
		switch (mode) {
		case AlphaMode::Opaque: return "opaque";
		case AlphaMode::Mask: return "mask";
		case AlphaMode::Blend: return "blend";
		}
		return "opaque";
	}

	std::string GeometricName(Op op, Space space, int32_t index) {
		const std::string suffix = SpaceSuffix(space);
		const std::string idx = index > 0 ? std::to_string(index) : std::string();
		switch (op) {
		case Op::Position: return "P" + suffix;
		case Op::Normal: return "N" + suffix;
		case Op::Tangent: return "T" + suffix + idx;
		case Op::Bitangent: return "B" + suffix + idx;
		case Op::Texcoord: return "uv" + std::to_string(index);
		case Op::Geomcolor: return "color" + std::to_string(index);
		case Op::Time: return "time";
		case Op::Frame: return "frame";
		default: return OpName(op);
		}
	}

	std::string CanonicalGeompropName(std::string_view geomprop) {
		const auto digitsAfter = [&](std::string_view prefix) -> std::optional<std::string> {
			if (geomprop.size() > prefix.size() && geomprop.substr(0, prefix.size()) == prefix) {
				const std::string_view rest = geomprop.substr(prefix.size());
				if (std::all_of(rest.begin(), rest.end(), [](char c) { return c >= '0' && c <= '9'; })) {
					return std::string(rest);
				}
			}
			return std::nullopt;
		};
		if (auto n = digitsAfter("UV")) {
			return "uv" + *n;
		}
		if (auto n = digitsAfter("TEXCOORD_")) {
			return "uv" + *n;
		}
		if (auto n = digitsAfter("COLOR_")) {
			return "color" + *n;
		}
		return std::string(geomprop);
	}

	// --- Kind schemas ---------------------------------------------------------------------------------------------------

	uint32_t KindSchema::InputIndex(std::string_view input) const {
		for (uint32_t k = 0; k < inputs.size(); ++k) {
			if (inputs[k].name == input) {
				return k;
			}
		}
		return kInvalid;
	}

	KindSchemaId RegisterKindSchema(KindSchema schema) {
		KindRegistry& r = Kinds();
		std::lock_guard lock(r.mutex);
		for (const KindSchema& s : r.schemas) {
			if (s.node == schema.node || s.kind == schema.kind) {
				Fail("kind schema " + schema.node + ": its node name or kind id is already registered");
			}
		}
		for (const KindSchemaInput& in : schema.inputs) {
			if (in.type.base == BaseType::Invalid || in.name.empty()) {
				Fail("kind schema " + schema.node + ": an input without a name or type");
			}
		}
		r.schemas.push_back(std::move(schema));
		return static_cast<KindSchemaId>(r.schemas.size() - 1);
	}

	const KindSchema& GetKindSchema(KindSchemaId id) {
		KindRegistry& r = Kinds();
		std::lock_guard lock(r.mutex);
		if (id >= r.schemas.size()) {
			throw std::out_of_range("GetKindSchema: invalid id");
		}
		return r.schemas[id];
	}

	KindSchemaId FindKindSchema(std::string_view node) {
		KindRegistry& r = Kinds();
		std::lock_guard lock(r.mutex);
		for (uint32_t k = 0; k < r.schemas.size(); ++k) {
			if (r.schemas[k].node == node) {
				return k;
			}
		}
		return kInvalid;
	}

	KindSchemaId FindKindSchema(ClosureKind kind) {
		KindRegistry& r = Kinds();
		std::lock_guard lock(r.mutex);
		for (uint32_t k = 0; k < r.schemas.size(); ++k) {
			if (r.schemas[k].kind == kind) {
				return k;
			}
		}
		return kInvalid;
	}

	uint32_t KindSchemaCount() {
		KindRegistry& r = Kinds();
		std::lock_guard lock(r.mutex);
		return static_cast<uint32_t>(r.schemas.size());
	}

	// --- Registered closure kinds' schemas ---

	KindInputRole RegisteredKindInputRole(std::string_view name, BaseType type) {
		if ((name == "albedo" || name == "diffuse_albedo" || name == "color") && type == BaseType::Color3) {
			return KindInputRole::DiffuseAlbedo;
		}
		if (name == "f0" && type == BaseType::Color3) {
			return KindInputRole::F0;
		}
		if (name == "f90" && type == BaseType::Color3) {
			return KindInputRole::F90;
		}
		if (name == "roughness" && type == BaseType::Float) {
			return KindInputRole::Roughness;
		}
		if (name == "diffuse_roughness" && type == BaseType::Float) {
			return KindInputRole::DiffuseRoughness;
		}
		if (name == "emission" && type == BaseType::Color3) {
			return KindInputRole::Emission;
		}
		if (name == "normal" && type == BaseType::Vector3) {
			return KindInputRole::Normal;
		}
		return KindInputRole::Record;
	}

	void AssignRegisteredKindRoles(KindSchema& schema) {
		uint32_t record = 0;
		for (KindSchemaInput& in : schema.inputs) {
			in.role = RegisteredKindInputRole(in.name, in.type.base);
			in.type.space = in.role == KindInputRole::Normal ? Space::World : Space::None;
			in.recordIndex = in.role == KindInputRole::Record ? record++ : 0;
		}
	}

	std::string RegisteredKindNodeName(std::string_view kindName) {
		std::string node = "br_";
		for (const char c : kindName) {
			node += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		}
		return node;
	}

	KindSchema RegisteredKindSchema(const ClosureKindModel& kind) {
		KindSchema schema;
		schema.node = RegisteredKindNodeName(kind.Name());
		schema.nodedef = "ND_" + schema.node;
		schema.kind = kind.Id();
		const KindSchema& slab = GetKindSchema(FindKindSchema("br_slab"));
		for (const char* name : { "diffuse_albedo", "f0", "f90", "roughness", "diffuse_roughness", "emission", "normal" }) {
			KindSchemaInput in = slab.inputs[slab.InputIndex(name)];
			if (in.geometricNormal) {
				in.defaultValue = Value::Vector3(0.0, 0.0, 1.0); // the loader's default for a defaultgeomprop input without a value
			}
			schema.inputs.push_back(std::move(in));
		}
		for (const KindRecordInput& r : kind.RecordInputs()) {
			KindSchemaInput in;
			in.name = std::string(r.name);
			switch (r.components) {
			case 1: in.defaultValue = Value::Float(r.defaultValue[0]); break;
			case 2: in.defaultValue = Value::Vector2(r.defaultValue[0], r.defaultValue[1]); break;
			case 3:
				in.defaultValue = r.color ? Value::Color3(r.defaultValue[0], r.defaultValue[1], r.defaultValue[2])
										  : Value::Vector3(r.defaultValue[0], r.defaultValue[1], r.defaultValue[2]);
				break;
			case 4: in.defaultValue = Value::Vector4(r.defaultValue[0], r.defaultValue[1], r.defaultValue[2], r.defaultValue[3]); break;
			default: Fail("kind " + std::string(kind.Name()) + ": record input " + in.name + " has " + std::to_string(r.components) + " components");
			}
			in.type = { in.defaultValue.type, Space::None };
			schema.inputs.push_back(std::move(in));
		}
		AssignRegisteredKindRoles(schema);
		// As many record floats as the kind's record has words (4 or 8; the program carries 8 in record and record1, OP8.1c).
		if (KindRecordComponents(schema) > kind.RecordWords()) {
			Fail("kind " + std::string(kind.Name()) + ": more record floats than its " + std::to_string(kind.RecordWords()) + "-word record");
		}
		return schema;
	}

	bool SameKindSchema(const KindSchema& a, const KindSchema& b) {
		if (a.node != b.node || a.kind != b.kind || a.inputs.size() != b.inputs.size()) {
			return false;
		}
		for (size_t k = 0; k < a.inputs.size(); ++k) {
			const KindSchemaInput& x = a.inputs[k];
			const KindSchemaInput& y = b.inputs[k];
			if (x.name != y.name || x.type != y.type || x.role != y.role || x.recordIndex != y.recordIndex || x.isStatic != y.isStatic ||
				x.geometricNormal != y.geometricNormal || (!x.geometricNormal && !(x.defaultValue == y.defaultValue))) {
				return false;
			}
		}
		return true;
	}

	uint32_t KindRecordComponents(const KindSchema& schema) {
		uint32_t n = 0;
		for (const KindSchemaInput& in : schema.inputs) {
			if (in.role == KindInputRole::Record) {
				n += (std::max)(FloatComponents(in.type.base), 1u);
			}
		}
		return n;
	}

	std::vector<double> KindRecordValues(const KindSchema& schema, std::span<const double> parameters) {
		std::vector<const KindSchemaInput*> record;
		for (const KindSchemaInput& in : schema.inputs) {
			if (in.role == KindInputRole::Record) {
				record.push_back(&in);
			}
		}
		std::stable_sort(record.begin(), record.end(), [](const KindSchemaInput* x, const KindSchemaInput* y) { return x->recordIndex < y->recordIndex; });
		std::vector<double> values;
		for (const KindSchemaInput* in : record) {
			const uint32_t count = (std::max)(FloatComponents(in->type.base), 1u);
			for (uint32_t c = 0; c < count; ++c) {
				const size_t k = values.size();
				const double fallback = FloatComponents(in->type.base) == 0 ? (in->defaultValue.type == BaseType::Boolean ? (in->defaultValue.b ? 1.0 : 0.0)
																									  : static_cast<double>(in->defaultValue.i))
																			: in->defaultValue.f[c];
				values.push_back(k < parameters.size() ? parameters[k] : fallback);
			}
		}
		return values;
	}

	// --- Extension kinds' schemas ---

	uint32_t ExtensionSchema::InputIndex(std::string_view input) const {
		for (uint32_t k = 0; k < inputs.size(); ++k) {
			if (inputs[k].name == input) {
				return k;
			}
		}
		return kInvalid;
	}

	ExtensionSchemaId RegisterExtensionSchema(ExtensionSchema schema) {
		ExtensionRegistry& r = Extensions();
		std::lock_guard lock(r.mutex);
		for (const ExtensionSchema& s : r.schemas) {
			if (s.node == schema.node || s.kind == schema.kind) {
				Fail("extension schema " + schema.node + ": its node name or kind id is already registered");
			}
		}
		if (schema.inputs.empty() || schema.inputs[0].name != "in" || schema.inputs[0].type.base != BaseType::Surface) {
			Fail("extension schema " + schema.node + ": its first input must be `in`, a brsurface");
		}
		for (const KindSchemaInput& in : schema.inputs) {
			if (in.type.base == BaseType::Invalid || in.name.empty()) {
				Fail("extension schema " + schema.node + ": an input without a name or type");
			}
		}
		r.schemas.push_back(std::move(schema));
		return static_cast<ExtensionSchemaId>(r.schemas.size() - 1);
	}

	const ExtensionSchema& GetExtensionSchema(ExtensionSchemaId id) {
		ExtensionRegistry& r = Extensions();
		std::lock_guard lock(r.mutex);
		if (id >= r.schemas.size()) {
			throw std::out_of_range("GetExtensionSchema: invalid id");
		}
		return r.schemas[id];
	}

	ExtensionSchemaId FindExtensionSchema(std::string_view node) {
		ExtensionRegistry& r = Extensions();
		std::lock_guard lock(r.mutex);
		for (uint32_t k = 0; k < r.schemas.size(); ++k) {
			if (r.schemas[k].node == node) {
				return k;
			}
		}
		return kInvalid;
	}

	ExtensionSchemaId FindExtensionSchema(ExtensionKind kind) {
		ExtensionRegistry& r = Extensions();
		std::lock_guard lock(r.mutex);
		for (uint32_t k = 0; k < r.schemas.size(); ++k) {
			if (r.schemas[k].kind == kind) {
				return k;
			}
		}
		return kInvalid;
	}

	uint32_t ExtensionSchemaCount() {
		ExtensionRegistry& r = Extensions();
		std::lock_guard lock(r.mutex);
		return static_cast<uint32_t>(r.schemas.size());
	}

	std::string RegisteredExtensionNodeName(std::string_view kindName) { return "br_ext_" + RegisteredKindNodeName(kindName).substr(3); }

	ExtensionSchema RegisteredExtensionSchema(const ExtensionKindModel& kind) {
		ExtensionSchema schema;
		schema.node = RegisteredExtensionNodeName(kind.Name());
		schema.nodedef = "ND_" + schema.node;
		schema.kind = kind.Id();
		KindSchemaInput surface;
		surface.name = "in";
		surface.type = { BaseType::Surface, Space::None };
		surface.defaultValue = Value::EmptySurface();
		schema.inputs.push_back(std::move(surface));
		uint32_t record = 0, floats = 0;
		for (const KindRecordInput& r : kind.ParameterInputs()) {
			KindSchemaInput in;
			in.name = std::string(r.name);
			switch (r.components) {
			case 1: in.defaultValue = Value::Float(r.defaultValue[0]); break;
			case 2: in.defaultValue = Value::Vector2(r.defaultValue[0], r.defaultValue[1]); break;
			case 3:
				in.defaultValue = r.color ? Value::Color3(r.defaultValue[0], r.defaultValue[1], r.defaultValue[2])
										  : Value::Vector3(r.defaultValue[0], r.defaultValue[1], r.defaultValue[2]);
				break;
			case 4: in.defaultValue = Value::Vector4(r.defaultValue[0], r.defaultValue[1], r.defaultValue[2], r.defaultValue[3]); break;
			default: Fail("extension " + std::string(kind.Name()) + ": parameter " + in.name + " has " + std::to_string(r.components) + " components");
			}
			in.type = { in.defaultValue.type, Space::None };
			in.role = KindInputRole::Record;
			in.recordIndex = record++;
			floats += r.components;
			schema.inputs.push_back(std::move(in));
		}
		if (floats > 4 * kind.Units()) {
			Fail("extension " + std::string(kind.Name()) + ": more than 4 parameter floats per unit");
		}
		return schema;
	}

	bool SameExtensionSchema(const ExtensionSchema& a, const ExtensionSchema& b) {
		if (a.node != b.node || a.kind != b.kind || a.inputs.size() != b.inputs.size()) {
			return false;
		}
		for (size_t k = 0; k < a.inputs.size(); ++k) {
			const KindSchemaInput& x = a.inputs[k];
			const KindSchemaInput& y = b.inputs[k];
			if (x.name != y.name || x.type != y.type || x.recordIndex != y.recordIndex || (k > 0 && !(x.defaultValue == y.defaultValue))) {
				return false;
			}
		}
		return true;
	}

	std::vector<double> ExtensionParameterValues(const ExtensionSchema& schema, std::span<const double> parameters) {
		KindSchema asKind;
		asKind.inputs.assign(schema.inputs.begin() + (schema.inputs.empty() ? 0 : 1), schema.inputs.end());
		return KindRecordValues(asKind, parameters);
	}

	ExtensionKindList ClosureExtensions(ClosureKind kind, bool glint, std::span<const ExtensionKind> applied, std::vector<uint32_t>* skipped) {
		ExtensionKindList list;
		if (glint && kind != ClosureKind::Fuzz) {
			list.Add(ExtensionKind::Glint);
		}
		for (uint32_t k = 0; k < applied.size(); ++k) {
			// Every interface modulates the specular lobe (OP9.5b), which a Fuzz closure has not.
			const bool eligible = kind != ClosureKind::Fuzz;
			if (!eligible || !list.Add(applied[k])) {
				if (skipped) {
					skipped->push_back(k);
				}
			}
		}
		return list;
	}

	// --- Graph queries --------------------------------------------------------------------------------------------------

	ValueType MaterialGraph::OutputType(const GraphBody& b, Port port) const {
		if (port.node >= b.nodes.size() || port.output >= b.nodes[port.node].outputCount) {
			return {};
		}
		return b.outputTypes[b.nodes[port.node].firstOutput + port.output];
	}

	ValueType MaterialGraph::InputType(const GraphBody& b, const Input& input) const {
		if (input.source == InputSource::Connection) {
			return OutputType(b, input.port);
		}
		if (input.literal < literals.size()) {
			return { literals[input.literal].type, Space::None };
		}
		return {};
	}

	std::vector<std::string> InputNamesOf(const MaterialGraph& graph, const GraphBody& body, NodeId node) {
		std::vector<std::string> names;
		const Node& n = body.nodes[node];
		switch (n.cls) {
		case NodeClass::Value:
		case NodeClass::External:
		case NodeClass::Mix:
		case NodeClass::Weight:
		case NodeClass::Layer:
			if (n.def < NodeDefs().size()) {
				for (const NodeDefInput& in : GetNodeDef(n.def).inputs) {
					names.push_back(in.name);
				}
			}
			break;
		case NodeClass::Closure:
			if (n.def < KindSchemaCount()) {
				for (const KindSchemaInput& in : GetKindSchema(n.def).inputs) {
					names.push_back(in.name);
				}
			}
			break;
		case NodeClass::Call:
			if (n.def < graph.functions.size()) {
				for (const FunctionParameter& p : graph.functions[n.def].parameters) {
					names.push_back(p.name);
				}
			}
			break;
		case NodeClass::Fold:
			names = { "count", "combine", "max", "default" };
			if (n.def < graph.functions.size()) {
				for (const FunctionParameter& p : graph.functions[n.def].parameters) {
					names.push_back(p.name);
				}
			}
			break;
		case NodeClass::Custom:
			if (n.def < graph.customDefs.size()) {
				for (const FunctionParameter& p : graph.customDefs[n.def].inputs) {
					names.push_back(p.name);
				}
			}
			break;
		case NodeClass::Extension:
			if (n.def < ExtensionSchemaCount()) {
				for (const KindSchemaInput& in : GetExtensionSchema(n.def).inputs) {
					names.push_back(in.name);
				}
			}
			break;
		case NodeClass::Parameter: break;
		}
		return names;
	}

	uint32_t InputIndexOf(const MaterialGraph& graph, const GraphBody& body, NodeId node, std::string_view input) {
		const std::vector<std::string> names = InputNamesOf(graph, body, node);
		for (uint32_t k = 0; k < names.size(); ++k) {
			if (names[k] == input) {
				return k;
			}
		}
		return kInvalid;
	}

	std::vector<ValueType> DeclaredOutputTypes(const MaterialGraph& graph, const GraphBody& body, NodeId node) {
		std::vector<ValueType> out;
		const Node& n = body.nodes[node];
		switch (n.cls) {
		case NodeClass::Value:
		case NodeClass::External:
		case NodeClass::Mix:
		case NodeClass::Weight:
		case NodeClass::Layer:
			if (n.def < NodeDefs().size()) {
				for (const NodeDefOutput& o : GetNodeDef(n.def).outputs) {
					out.push_back({ o.type, Space::None });
				}
			}
			break;
		case NodeClass::Closure:
		case NodeClass::Extension: out.push_back({ BaseType::Surface, Space::None }); break;
		case NodeClass::Call:
		case NodeClass::Fold:
			if (n.def < graph.functions.size()) {
				for (const FunctionOutput& o : graph.functions[n.def].outputs) {
					out.push_back(o.type);
				}
			}
			break;
		case NodeClass::Custom:
			if (n.def < graph.customDefs.size()) {
				for (const FunctionOutput& o : graph.customDefs[n.def].outputs) {
					out.push_back(o.type);
				}
			}
			break;
		case NodeClass::Parameter:
			// The type is the parameter's; a body under construction keeps it in its own output slot.
			if (n.outputCount == 1) {
				out.push_back(body.outputTypes[n.firstOutput]);
			}
			break;
		}
		return out;
	}

	bool InferOutputTypes(const MaterialGraph& graph, const GraphBody& body, NodeId node, std::vector<ValueType>& types, std::string& error) {
		types = DeclaredOutputTypes(graph, body, node);
		const Node& n = body.nodes[node];
		if (n.cls == NodeClass::Call || n.cls == NodeClass::Fold || n.cls == NodeClass::Custom || n.cls == NodeClass::Parameter || n.cls == NodeClass::Closure ||
			n.cls == NodeClass::Extension) {
			return true;
		}
		if (n.def >= NodeDefs().size()) {
			return true;
		}
		const NodeDef& def = GetNodeDef(n.def);
		const std::span<const Input> inputs = graph.InputsOf(body, node);
		const auto spaceOfInput = [&](std::string_view name) -> Space {
			const uint32_t k = def.InputIndex(name);
			return k == kInvalid || k >= inputs.size() ? Space::None : graph.InputType(body, inputs[k]).space;
		};
		const auto staticSpace = [&](std::string_view name) -> Space {
			const std::string s = LiteralString(graph, body, node, name);
			const std::optional<Space> space = ParseSpace(s);
			return space ? *space : Space::None;
		};
		switch (def.op) {
		case Op::Position:
		case Op::Normal:
		case Op::Tangent:
		case Op::Bitangent: types[0].space = staticSpace("space"); return true;
		case Op::BrExternal:
			if (IsVectorType(types[0].base) && def.InputIndex("space") != kInvalid) {
				types[0].space = staticSpace("space");
			}
			return true;
		case Op::Transformpoint:
		case Op::Transformvector:
		case Op::Transformnormal: {
			const Space from = staticSpace("fromspace");
			const Space in = spaceOfInput("in");
			if (in != Space::None && in != from) {
				error = std::string("input is in ") + SpaceName(in) + " space, transform is from " + SpaceName(from);
				types[0].space = staticSpace("tospace");
				return false;
			}
			types[0].space = staticSpace("tospace");
			return true;
		}
		case Op::Normalmap: {
			const Space ns = spaceOfInput("normal");
			const Space ts = spaceOfInput("tangent");
			const Space bs = spaceOfInput("bitangent");
			Space common = ns;
			for (Space s : { ts, bs }) {
				if (s == Space::None) {
					continue;
				}
				if (common == Space::None) {
					common = s;
				} else if (s != common) {
					error = "normal, tangent and bitangent are in different spaces";
					types[0].space = common;
					return false;
				}
			}
			types[0].space = common;
			return true;
		}
		case Op::BrFoldSum:
		case Op::BrFoldArgmax: {
			// The combined value is in the body's out space (the default's when the body's has none).
			const Space v = spaceOfInput("value");
			types[0].space = v != Space::None ? v : spaceOfInput("default");
			return true;
		}
		default: break;
		}
		if (!PropagatesSpace(def.op) || types.empty()) {
			return true;
		}
		Space common = Space::None;
		for (uint32_t k = 0; k < def.inputs.size() && k < inputs.size(); ++k) {
			const ValueType t = graph.InputType(body, inputs[k]);
			if (!IsVectorType(t.base) || t.space == Space::None) {
				continue;
			}
			const bool objectFrame = (common == Space::Object || common == Space::Model) && (t.space == Space::Object || t.space == Space::Model);
			if (common == Space::None) {
				common = t.space;
			} else if (objectFrame) {
				// Model space is the undeformed object frame (language reference §1.5): the same axes as object space, so their
				// operands combine (Pobject - Pmodel is the deformation), in object space.
				common = t.space == common ? common : Space::Object;
			} else if (t.space != common) {
				error = std::string("operands in ") + SpaceName(common) + " and " + SpaceName(t.space) + " space";
				return false;
			}
		}
		if (IsVectorType(types[0].base)) {
			types[0].space = common;
		}
		return true;
	}

	// --- Diagnostics ----------------------------------------------------------------------------------------------------

	const char* DiagnosticCodeName(DiagnosticCode code) {
		switch (code) {
		case DiagnosticCode::InvalidReference: return "InvalidReference";
		case DiagnosticCode::InputCount: return "InputCount";
		case DiagnosticCode::TypeMismatch: return "TypeMismatch";
		case DiagnosticCode::UniformConnected: return "UniformConnected";
		case DiagnosticCode::SpaceMismatch: return "SpaceMismatch";
		case DiagnosticCode::UnknownNode: return "UnknownNode";
		case DiagnosticCode::KindSchema: return "KindSchema";
		case DiagnosticCode::ParameterStructure: return "ParameterStructure";
		case DiagnosticCode::BadOutput: return "BadOutput";
		case DiagnosticCode::BadExternal: return "BadExternal";
		case DiagnosticCode::StageViolation: return "StageViolation";
		case DiagnosticCode::ImpureCoordinate: return "ImpureCoordinate";
		case DiagnosticCode::NotImplemented: return "NotImplemented";
		case DiagnosticCode::MissingProvider: return "MissingProvider";
		case DiagnosticCode::RequiredMissing: return "RequiredMissing";
		case DiagnosticCode::ProviderTypeMismatch: return "ProviderTypeMismatch";
		case DiagnosticCode::ProviderSpaceMismatch: return "ProviderSpaceMismatch";
		case DiagnosticCode::ProviderStageExcluded: return "ProviderStageExcluded";
		case DiagnosticCode::ColorConversion: return "ColorConversion";
		case DiagnosticCode::CustomUnresolved: return "CustomUnresolved";
		case DiagnosticCode::DeferredStream: return "DeferredStream";
		case DiagnosticCode::ProviderInvalid: return "ProviderInvalid";
		case DiagnosticCode::ProviderDuplicate: return "ProviderDuplicate";
		case DiagnosticCode::ReferenceValue: return "ReferenceValue";
		case DiagnosticCode::LoadFailed: return "LoadFailed";
		case DiagnosticCode::UnknownColorSpace: return "UnknownColorSpace";
		case DiagnosticCode::UnknownVersion: return "UnknownVersion";
		case DiagnosticCode::ImageUnresolved: return "ImageUnresolved";
		case DiagnosticCode::UnitConversion: return "UnitConversion";
		case DiagnosticCode::SurfaceShape: return "SurfaceShape";
		case DiagnosticCode::Extension: return "Extension";
		}
		return "?";
	}

	// --- Custom surface shapes (OP7.2) ------------------------------------------------------------------------------------

	uint32_t CustomSurfaceShape::Glints() const {
		uint32_t n = 0;
		for (const DeclaredClosure& c : closures) {
			n += c.glint ? 1u : 0u;
		}
		return n;
	}

	std::optional<CustomSurfaceShape> ParseSurfaceShape(std::string_view text) {
		CustomSurfaceShape shape;
		if (text == "slab") {
			shape.closures.push_back({ ClosureKind::Slab, false });
		} else if (text == "slab+glint") {
			shape.closures.push_back({ ClosureKind::Slab, true });
		} else {
			return std::nullopt;
		}
		return shape;
	}

	std::string SurfaceShapeName(const CustomSurfaceShape& shape) {
		std::string out;
		for (const DeclaredClosure& c : shape.closures) {
			out += out.empty() ? "" : ", ";
			out += c.kind == ClosureKind::Slab ? "slab" : (c.kind == ClosureKind::Fuzz ? "fuzz" : "kind " + std::to_string(static_cast<uint32_t>(c.kind)));
			out += c.glint ? "+glint" : "";
		}
		return out.empty() ? std::string("none") : out;
	}

	std::string UnsupportedSurfaceShape(const CustomSurfaceShape& shape) {
		if (shape.closures.size() != 1) {
			return "a declared shape of " + std::to_string(shape.closures.size()) + " closures (" + SurfaceShapeName(shape) +
				"): custom surface nodes declare exactly one closure (W28)";
		}
		if (shape.closures[0].kind != ClosureKind::Slab) {
			return "a declared " + SurfaceShapeName(shape) + " closure: custom surface nodes declare one Slab closure (W28)";
		}
		return {};
	}

	bool HasErrors(std::span<const Diagnostic> diagnostics) {
		return std::any_of(diagnostics.begin(), diagnostics.end(), [](const Diagnostic& d) { return d.severity == Severity::Error; });
	}

	std::string FormatDiagnostic(const Diagnostic& d) {
		std::string out = d.severity == Severity::Error ? "error" : (d.severity == Severity::Warning ? "warning" : "note");
		out += " ";
		out += DiagnosticCodeName(d.code);
		if (d.function != kInvalid) {
			out += " [function " + std::to_string(d.function) + "]";
		}
		if (d.node != kInvalid) {
			out += " node " + std::to_string(d.node);
		}
		if (!d.nodeName.empty()) {
			out += " '" + d.nodeName + "'";
		}
		if (d.input != kInvalid) {
			out += " input " + std::to_string(d.input);
		}
		out += ": " + d.message;
		return out;
	}

	std::string FormatDiagnostics(std::span<const Diagnostic> diagnostics) {
		std::string out;
		for (const Diagnostic& d : diagnostics) {
			out += FormatDiagnostic(d);
			out += "\n";
		}
		return out;
	}

	// --- Builder --------------------------------------------------------------------------------------------------------

	MaterialGraphBuilder::MaterialGraphBuilder(std::string name) { m_graph.name = std::move(name); }

	uint32_t MaterialGraphBuilder::AddLiteral(slab::mg::Value v) {
		m_graph.literals.push_back(std::move(v));
		return static_cast<uint32_t>(m_graph.literals.size() - 1);
	}

	BaseType MaterialGraphBuilder::ArgType(const Arg& arg) const {
		if (const Port* p = std::get_if<Port>(&arg.value)) {
			return m_graph.OutputType(*p).base;
		}
		if (const slab::mg::Value* v = std::get_if<slab::mg::Value>(&arg.value)) {
			return v->type;
		}
		return BaseType::Invalid; // a number: broadcast once the definition is known
	}

	MaterialGraphBuilder::ResolvedArg MaterialGraphBuilder::ResolveArg(const Arg& arg, BaseType inputType) const {
		ResolvedArg r;
		if (const Port* p = std::get_if<Port>(&arg.value)) {
			if (!p->Valid()) {
				// An unset operand: the type's empty value (the empty surface for surfaces).
				r.literal = slab::mg::Value::Of(inputType);
				return r;
			}
			r.connected = true;
			r.port = *p;
			return r;
		}
		if (const slab::mg::Value* v = std::get_if<slab::mg::Value>(&arg.value)) {
			r.literal = *v;
			return r;
		}
		const double x = std::get<double>(arg.value);
		if (IsFloatValued(inputType)) {
			r.literal = slab::mg::Value::Splat(inputType, x);
		} else if (inputType == BaseType::Integer) {
			r.literal = slab::mg::Value::Integer(static_cast<int32_t>(x));
		} else if (inputType == BaseType::Boolean) {
			r.literal = slab::mg::Value::Boolean(x != 0.0);
		} else {
			Fail(std::string("argument ") + std::string(arg.name) + ": a number for an input of type " + TypeName(inputType));
		}
		return r;
	}

	NodeId MaterialGraphBuilder::Append(NodeClass cls, uint32_t def, std::string name, std::vector<Input> inputs, std::vector<ValueType> outputs,
		ColorSpace colorSpace, uint32_t external) {
		GraphBody& b = m_graph.body;
		slab::mg::Node n;
		n.cls = cls;
		n.def = def;
		n.name = std::move(name);
		n.firstInput = static_cast<uint32_t>(b.inputs.size());
		n.inputCount = static_cast<uint32_t>(inputs.size());
		n.firstOutput = static_cast<uint32_t>(b.outputTypes.size());
		n.outputCount = static_cast<uint32_t>(outputs.size());
		n.colorSpace = colorSpace;
		n.external = external;
		b.inputs.insert(b.inputs.end(), inputs.begin(), inputs.end());
		b.outputTypes.insert(b.outputTypes.end(), outputs.begin(), outputs.end());
		const NodeId id = static_cast<NodeId>(b.nodes.size());
		b.nodes.push_back(std::move(n));
		if (b.nodes[id].name.empty()) {
			b.nodes[id].name = std::string(NodeClassName(cls)) + "_" + std::to_string(id);
		}
		std::vector<ValueType> inferred;
		std::string error;
		InferOutputTypes(m_graph, b, id, inferred, error); // conflicts are reported by validation
		for (uint32_t k = 0; k < inferred.size() && k < b.nodes[id].outputCount; ++k) {
			b.outputTypes[b.nodes[id].firstOutput + k] = inferred[k];
		}
		return id;
	}

	Port MaterialGraphBuilder::Geomprop(std::string_view geomprop) {
		for (const auto& [name, port] : m_geomprops) {
			if (name == geomprop) {
				return port;
			}
		}
		const GeompropSource source = ParseDefaultGeomprop(geomprop);
		if (source.op == Op::Unknown) {
			Fail("unknown defaultgeomprop " + std::string(geomprop));
		}
		NodeId node = kInvalid;
		const std::string label = std::string("geomprop_") + std::string(geomprop);
		if (source.op == Op::Texcoord) {
			node = Node("texcoord", BaseType::Vector2, { Arg("index", slab::mg::Value::Integer(source.index)) }, label);
		} else {
			node = Node(OpName(source.op), BaseType::Vector3, { Arg("space", slab::mg::Value::String(SpaceName(source.space))) }, label);
		}
		const Port port{ node, 0 };
		m_geomprops.emplace_back(std::string(geomprop), port);
		return port;
	}

	NodeId MaterialGraphBuilder::AppendDef(NodeClass cls, NodeDefId defId, std::span<const Arg> args, std::string name, ColorSpace colorSpace) {
		const NodeDef& def = GetNodeDef(defId);
		for (const Arg& arg : args) {
			if (def.InputIndex(arg.name) == kInvalid) {
				Fail(def.name + ": no input " + std::string(arg.name) + (name.empty() ? "" : " (node " + name + ")"));
			}
		}
		std::vector<Input> inputs;
		for (const NodeDefInput& in : def.inputs) {
			const Arg* given = nullptr;
			for (const Arg& arg : args) {
				if (arg.name == in.name) {
					given = &arg;
				}
			}
			Input input;
			if (given) {
				const ResolvedArg r = ResolveArg(*given, in.type);
				if (r.connected) {
					input.source = InputSource::Connection;
					input.port = r.port;
				} else {
					input.literal = AddLiteral(r.literal);
				}
			} else if (!in.defaultGeomprop.empty()) {
				const Port p = Geomprop(in.defaultGeomprop);
				input.source = InputSource::Connection;
				input.port = p;
			} else {
				input.literal = AddLiteral(in.defaultValue);
			}
			inputs.push_back(input);
		}
		std::vector<ValueType> outputs;
		for (const NodeDefOutput& o : def.outputs) {
			outputs.push_back({ o.type, Space::None });
		}

		uint32_t external = kInvalid;
		if (cls == NodeClass::External) {
			ExternalDecl decl;
			decl.type = outputs.empty() ? ValueType{} : outputs[0];
			decl.colorSpace = colorSpace;
			decl.function = kInvalid;
			decl.node = static_cast<NodeId>(m_graph.body.nodes.size());
			const auto literalOf = [&](std::string_view input) -> const slab::mg::Value* {
				const uint32_t k = def.InputIndex(input);
				if (k == kInvalid || inputs[k].source != InputSource::Literal) {
					return nullptr;
				}
				return &m_graph.literals[inputs[k].literal];
			};
			switch (def.op) {
			case Op::BrListCount:
			case Op::BrListGet: {
				decl.origin = ExternalOrigin::Declared;
				decl.read = def.op == Op::BrListCount ? ExternalRead::ListCount : ExternalRead::ListField;
				const slab::mg::Value* n = literalOf("name");
				decl.name = n ? n->s : std::string();
				const slab::mg::Value* f = literalOf("field");
				decl.field = f ? f->s : std::string();
				const slab::mg::Value* missing = literalOf("missing");
				const std::string policy = missing ? missing->s : std::string("default");
				decl.missing = policy == "required" ? MissingPolicy::Required : (policy == "marker" ? MissingPolicy::Marker : MissingPolicy::Default);
				// A count of an unread list is 0; a field without a default input (a texture handle) is no texture.
				decl.fallback = decl.type.base == BaseType::Filename ? slab::mg::Value::Filename(std::string()) : slab::mg::Value::Of(decl.type.base);
				break;
			}
			case Op::BrExternal: {
				decl.origin = ExternalOrigin::Declared;
				const slab::mg::Value* n = literalOf("name");
				decl.name = n ? n->s : std::string();
				const slab::mg::Value* missing = literalOf("missing");
				const std::string policy = missing ? missing->s : std::string("default");
				decl.missing = policy == "required" ? MissingPolicy::Required : (policy == "marker" ? MissingPolicy::Marker : MissingPolicy::Default);
				if (const slab::mg::Value* s = literalOf("space")) {
					const std::optional<Space> space = ParseSpace(s->s);
					decl.type.space = space ? *space : Space::None;
				}
				break;
			}
			case Op::Geompropvalue:
			case Op::Geompropvalueuniform: {
				decl.origin = ExternalOrigin::GeomProp;
				const slab::mg::Value* g = literalOf("geomprop");
				decl.name = CanonicalGeompropName(g ? g->s : std::string());
				break;
			}
			default: {
				decl.origin = ExternalOrigin::Geometric;
				Space space = Space::None;
				if (const slab::mg::Value* s = literalOf("space")) {
					const std::optional<Space> parsed = ParseSpace(s->s);
					space = parsed ? *parsed : Space::None;
				}
				const slab::mg::Value* index = literalOf("index");
				decl.name = GeometricName(def.op, space, index ? index->i : 0);
				decl.type.space = space;
				decl.fallback = slab::mg::Value::Of(decl.type.base);
				break;
			}
			}
			m_graph.externals.push_back(std::move(decl));
			external = static_cast<uint32_t>(m_graph.externals.size() - 1);
		}
		return Append(cls, defId, std::move(name), std::move(inputs), std::move(outputs), colorSpace, external);
	}

	NodeId MaterialGraphBuilder::Node(std::string_view node, BaseType outputType, std::span<const Arg> args, std::string name) {
		std::vector<InputTypeQuery> query;
		for (const Arg& arg : args) {
			const BaseType t = ArgType(arg);
			if (t != BaseType::Invalid) {
				query.push_back({ arg.name, t });
			}
		}
		std::vector<BaseType> outputs;
		if (outputType != BaseType::Invalid) {
			outputs.push_back(outputType);
		}
		const NodeDefId def = ResolveNodeDef(node, outputs, query);
		if (def == kInvalid) {
			std::string message = "no definition of " + std::string(node) + " with output " + TypeName(outputType) + " and inputs";
			for (const InputTypeQuery& q : query) {
				message += " " + std::string(q.name) + ":" + TypeName(q.type);
			}
			if (!name.empty()) {
				message += " (node " + name + ")";
			}
			Fail(message);
		}
		return NodeByDef(def, args, std::move(name));
	}

	NodeId MaterialGraphBuilder::NodeByDef(NodeDefId def, std::span<const Arg> args, std::string name, ColorSpace colorSpace) {
		const NodeDef& d = GetNodeDef(def);
		NodeClass cls = NodeClass::Value;
		switch (d.op) {
		case Op::BrMix: cls = NodeClass::Mix; break;
		case Op::BrWeight: cls = NodeClass::Weight; break;
		case Op::BrLayer: cls = NodeClass::Layer; break;
		case Op::BrExternal:
		case Op::BrListCount:
		case Op::BrListGet: cls = NodeClass::External; break;
		case Op::BrSlab:
		case Op::BrFuzz: return Closure(d.node, args, std::move(name));
		case Op::BrMaterial: Fail("br_material is the graph's outputs (MaterialOutputs), not a node");
		default:
			if (d.cls == NodeDefClass::Provider) {
				cls = NodeClass::External;
			}
			break;
		}
		return AppendDef(cls, def, args, std::move(name), colorSpace);
	}

	Port MaterialGraphBuilder::Constant(slab::mg::Value v, std::string name) {
		const BaseType type = v.type;
		const Arg arg("value", std::move(v));
		return { Node("constant", type, std::span<const Arg>(&arg, 1), std::move(name)), 0 };
	}

	NodeId MaterialGraphBuilder::External(std::string declName, ValueType type, std::variant<Port, slab::mg::Value> defaultValue, MissingPolicy missing,
		ColorSpace colorSpace, std::string name) {
		const BaseType outputs[] = { type.base };
		const NodeDefId def = ResolveNodeDef("br_external", outputs, {});
		if (def == kInvalid) {
			Fail(std::string("br_external has no definition of type ") + TypeName(type.base));
		}
		std::vector<Arg> args;
		args.emplace_back("name", slab::mg::Value::String(declName));
		args.emplace_back("missing", slab::mg::Value::String(MissingPolicyName(missing)));
		if (const Port* p = std::get_if<Port>(&defaultValue)) {
			args.emplace_back("default", *p);
		} else {
			args.emplace_back("default", std::get<slab::mg::Value>(defaultValue));
		}
		if (GetNodeDef(def).InputIndex("space") != kInvalid) {
			args.emplace_back("space", slab::mg::Value::String(SpaceName(type.space)));
		}
		return AppendDef(NodeClass::External, def, args, name.empty() ? declName : std::move(name), colorSpace);
	}

	NodeId MaterialGraphBuilder::ListCount(std::string listName, MissingPolicy missing, std::string name) {
		const NodeDefId def = FindNodeDef("ND_br_list_count");
		std::vector<Arg> args;
		args.emplace_back("name", slab::mg::Value::String(listName));
		args.emplace_back("missing", slab::mg::Value::String(MissingPolicyName(missing)));
		return AppendDef(NodeClass::External, def, args, name.empty() ? listName + ".count" : std::move(name), kWorkingColorSpace);
	}

	NodeId MaterialGraphBuilder::ListGet(std::string listName, std::string field, BaseType type, std::variant<Port, int32_t> index,
		std::optional<std::variant<Port, slab::mg::Value>> defaultValue, MissingPolicy missing, ColorSpace colorSpace, std::string name) {
		const BaseType outputs[] = { type };
		const NodeDefId def = ResolveNodeDef("br_list_get", outputs, {});
		if (def == kInvalid) {
			Fail(std::string("br_list_get has no definition of type ") + TypeName(type));
		}
		std::vector<Arg> args;
		args.emplace_back("name", slab::mg::Value::String(listName));
		args.emplace_back("field", slab::mg::Value::String(field));
		if (const Port* p = std::get_if<Port>(&index)) {
			args.emplace_back("index", *p);
		} else {
			args.emplace_back("index", slab::mg::Value::Integer(std::get<int32_t>(index)));
		}
		args.emplace_back("missing", slab::mg::Value::String(MissingPolicyName(missing)));
		if (defaultValue) {
			if (const Port* p = std::get_if<Port>(&*defaultValue)) {
				args.emplace_back("default", *p);
			} else {
				args.emplace_back("default", std::get<slab::mg::Value>(*defaultValue));
			}
		}
		return AppendDef(NodeClass::External, def, args, name.empty() ? listName + "." + field : std::move(name), colorSpace);
	}

	NodeId MaterialGraphBuilder::GeomProp(std::string geomprop, BaseType type, std::variant<Port, slab::mg::Value> defaultValue, ColorSpace colorSpace,
		std::string name) {
		const BaseType outputs[] = { type };
		const NodeDefId def = ResolveNodeDef("geompropvalue", outputs, {});
		if (def == kInvalid) {
			Fail(std::string("geompropvalue has no definition of type ") + TypeName(type));
		}
		std::vector<Arg> args;
		args.emplace_back("geomprop", slab::mg::Value::String(geomprop));
		if (const Port* p = std::get_if<Port>(&defaultValue)) {
			args.emplace_back("default", *p);
		} else {
			args.emplace_back("default", std::get<slab::mg::Value>(defaultValue));
		}
		return AppendDef(NodeClass::External, def, args, name.empty() ? geomprop : std::move(name), colorSpace);
	}

	NodeId MaterialGraphBuilder::Closure(std::string_view kindNode, std::span<const Arg> args, std::string name) {
		const KindSchemaId id = FindKindSchema(kindNode);
		if (id == kInvalid) {
			Fail("no closure kind schema for node " + std::string(kindNode));
		}
		const KindSchema& schema = GetKindSchema(id);
		for (const Arg& arg : args) {
			if (schema.InputIndex(arg.name) == kInvalid) {
				Fail(schema.node + ": no input " + std::string(arg.name));
			}
		}
		std::vector<Input> inputs;
		for (const KindSchemaInput& in : schema.inputs) {
			const Arg* given = nullptr;
			for (const Arg& arg : args) {
				if (arg.name == in.name) {
					given = &arg;
				}
			}
			Input input;
			if (given) {
				const ResolvedArg r = ResolveArg(*given, in.type.base);
				if (r.connected) {
					input.source = InputSource::Connection;
					input.port = r.port;
				} else {
					input.literal = AddLiteral(r.literal);
				}
			} else if (in.geometricNormal) {
				input.source = InputSource::Connection;
				input.port = Geomprop("Nworld");
			} else {
				input.literal = AddLiteral(in.defaultValue);
			}
			inputs.push_back(input);
		}
		return Append(NodeClass::Closure, id, std::move(name), std::move(inputs), { { BaseType::Surface, Space::None } }, kWorkingColorSpace);
	}

	NodeId MaterialGraphBuilder::Extension(std::string_view extensionNode, Port in, std::span<const Arg> args, std::string name) {
		const ExtensionSchemaId id = FindExtensionSchema(extensionNode);
		if (id == kInvalid) {
			Fail("no extension schema for node " + std::string(extensionNode));
		}
		const ExtensionSchema& schema = GetExtensionSchema(id);
		for (const Arg& arg : args) {
			if (schema.InputIndex(arg.name) == kInvalid || arg.name == "in") {
				Fail(schema.node + ": no parameter " + std::string(arg.name));
			}
		}
		std::vector<Input> inputs;
		for (const KindSchemaInput& sin : schema.inputs) {
			Input input;
			if (sin.name == "in") {
				if (in.Valid()) {
					input.source = InputSource::Connection;
					input.port = in;
				} else {
					input.literal = AddLiteral(slab::mg::Value::EmptySurface());
				}
				inputs.push_back(input);
				continue;
			}
			const Arg* given = nullptr;
			for (const Arg& arg : args) {
				if (arg.name == sin.name) {
					given = &arg;
				}
			}
			if (given) {
				const ResolvedArg r = ResolveArg(*given, sin.type.base);
				if (r.connected) {
					input.source = InputSource::Connection;
					input.port = r.port;
				} else {
					input.literal = AddLiteral(r.literal);
				}
			} else {
				input.literal = AddLiteral(sin.defaultValue);
			}
			inputs.push_back(input);
		}
		return Append(NodeClass::Extension, id, std::move(name), std::move(inputs), { { BaseType::Surface, Space::None } }, kWorkingColorSpace);
	}

	NodeId MaterialGraphBuilder::Mix(Port bg, Port fg, std::variant<Port, double> mix, MixMode mode, std::string name) {
		std::vector<Arg> args;
		args.emplace_back("fg", fg);
		args.emplace_back("bg", bg);
		if (const Port* p = std::get_if<Port>(&mix)) {
			args.emplace_back("mix", *p);
		} else {
			args.emplace_back("mix", std::get<double>(mix));
		}
		args.emplace_back("mode", slab::mg::Value::String(mode == MixMode::Parameter ? "parameter" : "exact"));
		return AppendDef(NodeClass::Mix, FindNodeDef("ND_br_mix"), args, std::move(name), kWorkingColorSpace);
	}

	NodeId MaterialGraphBuilder::Weight(Port in, std::variant<Port, double> weight, std::string name) {
		std::vector<Arg> args;
		args.emplace_back("in", in);
		if (const Port* p = std::get_if<Port>(&weight)) {
			args.emplace_back("weight", *p);
		} else {
			args.emplace_back("weight", std::get<double>(weight));
		}
		return AppendDef(NodeClass::Weight, FindNodeDef("ND_br_weight"), args, std::move(name), kWorkingColorSpace);
	}

	NodeId MaterialGraphBuilder::Layer(Port top, Port base, std::variant<Port, double> thickness, std::variant<Port, double> darkening, std::string name) {
		std::vector<Arg> args;
		args.emplace_back("top", top);
		args.emplace_back("base", base);
		if (const Port* p = std::get_if<Port>(&thickness)) {
			args.emplace_back("thickness", *p);
		} else {
			args.emplace_back("thickness", std::get<double>(thickness));
		}
		if (const Port* p = std::get_if<Port>(&darkening)) {
			args.emplace_back("darkening", *p);
		} else {
			args.emplace_back("darkening", std::get<double>(darkening));
		}
		return AppendDef(NodeClass::Layer, FindNodeDef("ND_br_layer"), args, std::move(name), kWorkingColorSpace);
	}

	Port MaterialGraphBuilder::Parameter(std::string paramName, ValueType type, slab::mg::Value defaultValue, bool uniform, std::string defaultGeomprop) {
		const uint32_t index = static_cast<uint32_t>(m_parameters.size());
		m_parameters.push_back({ paramName, type, std::move(defaultValue), uniform, std::move(defaultGeomprop) });
		return { Append(NodeClass::Parameter, index, std::move(paramName), {}, { type }, kWorkingColorSpace), 0 };
	}

	uint32_t MaterialGraphBuilder::AddFunction(std::string defName, std::string node, MaterialGraphBuilder&& body,
		std::vector<std::pair<std::string, Port>> outputs) {
		MaterialGraph source = std::move(body.m_graph);
		const uint32_t literalBase = static_cast<uint32_t>(m_graph.literals.size());
		const uint32_t functionBase = static_cast<uint32_t>(m_graph.functions.size());
		const uint32_t customBase = static_cast<uint32_t>(m_graph.customDefs.size());
		const uint32_t externalBase = static_cast<uint32_t>(m_graph.externals.size());
		const uint32_t newFunction = functionBase + static_cast<uint32_t>(source.functions.size());
		const auto remapBody = [&](GraphBody& b) {
			for (Input& in : b.inputs) {
				if (in.source == InputSource::Literal && in.literal != kInvalid) {
					in.literal += literalBase;
				}
			}
			for (slab::mg::Node& n : b.nodes) {
				if (n.cls == NodeClass::Call || n.cls == NodeClass::Fold) {
					n.def += functionBase;
				} else if (n.cls == NodeClass::Custom) {
					n.def += customBase;
				}
				if (n.external != kInvalid) {
					n.external += externalBase;
				}
			}
		};
		for (GraphFunction& f : source.functions) {
			remapBody(f.body);
		}
		remapBody(source.body);
		for (slab::mg::Value& v : source.literals) {
			m_graph.literals.push_back(std::move(v));
		}
		for (ExternalDecl& e : source.externals) {
			e.function = e.function == kInvalid ? newFunction : e.function + functionBase;
			m_graph.externals.push_back(std::move(e));
		}
		for (GraphFunction& f : source.functions) {
			m_graph.functions.push_back(std::move(f));
		}
		for (CustomNodeDef& c : source.customDefs) {
			m_graph.customDefs.push_back(std::move(c));
		}
		GraphFunction f;
		f.name = std::move(defName);
		f.node = std::move(node);
		f.parameters = std::move(body.m_parameters);
		for (auto& [outName, port] : outputs) {
			FunctionOutput o;
			o.name = outName;
			o.port = port;
			o.type = source.OutputType(source.body, port);
			f.outputs.push_back(std::move(o));
		}
		f.body = std::move(source.body);
		m_graph.functions.push_back(std::move(f));
		return newFunction;
	}

	NodeId MaterialGraphBuilder::Call(uint32_t function, std::span<const Arg> args, std::string name) {
		if (function >= m_graph.functions.size()) {
			Fail("Call: no function " + std::to_string(function));
		}
		const GraphFunction& f = m_graph.functions[function];
		std::vector<Input> inputs;
		for (const Arg& arg : args) {
			if (std::none_of(f.parameters.begin(), f.parameters.end(), [&](const FunctionParameter& p) { return p.name == arg.name; })) {
				Fail(f.name + ": no parameter " + std::string(arg.name));
			}
		}
		for (const FunctionParameter& p : f.parameters) {
			const Arg* given = nullptr;
			for (const Arg& arg : args) {
				if (arg.name == p.name) {
					given = &arg;
				}
			}
			Input input;
			if (given) {
				const ResolvedArg r = ResolveArg(*given, p.type.base);
				if (r.connected) {
					input.source = InputSource::Connection;
					input.port = r.port;
				} else {
					input.literal = AddLiteral(r.literal);
				}
			} else if (!p.defaultGeomprop.empty()) {
				input.source = InputSource::Connection;
				input.port = Geomprop(p.defaultGeomprop);
			} else {
				input.literal = AddLiteral(p.defaultValue);
			}
			inputs.push_back(input);
		}
		std::vector<ValueType> outputs;
		for (const FunctionOutput& o : f.outputs) {
			outputs.push_back(o.type);
		}
		return Append(NodeClass::Call, function, std::move(name), std::move(inputs), std::move(outputs), kWorkingColorSpace);
	}

	NodeId MaterialGraphBuilder::Fold(uint32_t function, std::string listName, FoldCombine combine, int32_t max,
		std::variant<Port, slab::mg::Value> defaultValue, std::span<const Arg> args, std::string name) {
		const NodeId count = ListCount(listName, MissingPolicy::Default, (name.empty() ? listName : name) + ".count");
		return FoldOver(function, Out(count), combine, max, std::move(defaultValue), args, std::move(name));
	}

	NodeId MaterialGraphBuilder::FoldOver(uint32_t function, Port count, FoldCombine combine, int32_t max,
		std::variant<Port, slab::mg::Value> defaultValue, std::span<const Arg> args, std::string name) {
		if (function >= m_graph.functions.size()) {
			Fail("Fold: no function " + std::to_string(function));
		}
		const GraphFunction& f = m_graph.functions[function];
		if (std::none_of(f.parameters.begin(), f.parameters.end(), [](const FunctionParameter& p) { return p.name == "index"; })) {
			Fail(f.name + ": a fold's body has an integer parameter index");
		}
		for (const Arg& arg : args) {
			if (arg.name == "index" || std::none_of(f.parameters.begin(), f.parameters.end(), [&](const FunctionParameter& p) { return p.name == arg.name; })) {
				Fail(f.name + ": no fold argument " + std::string(arg.name));
			}
		}
		BaseType outType = BaseType::Invalid;
		for (const FunctionOutput& o : f.outputs) {
			if (o.name == "out") {
				outType = o.type.base;
			}
		}
		if (outType == BaseType::Invalid) {
			Fail(f.name + ": a fold's body has an output out");
		}
		std::vector<Input> inputs(kFoldInputArguments);
		inputs[kFoldInputCount].source = InputSource::Connection;
		inputs[kFoldInputCount].port = count;
		inputs[kFoldInputCombine].literal = AddLiteral(slab::mg::Value::String(FoldCombineName(combine)));
		inputs[kFoldInputMax].literal = AddLiteral(slab::mg::Value::Integer(max));
		{
			const Arg given = std::holds_alternative<Port>(defaultValue) ? Arg("default", std::get<Port>(defaultValue))
																		  : Arg("default", std::get<slab::mg::Value>(defaultValue));
			const ResolvedArg r = ResolveArg(given, outType);
			if (r.connected) {
				inputs[kFoldInputDefault].source = InputSource::Connection;
				inputs[kFoldInputDefault].port = r.port;
			} else {
				inputs[kFoldInputDefault].literal = AddLiteral(r.literal);
			}
		}
		for (const FunctionParameter& p : f.parameters) {
			const Arg* given = nullptr;
			for (const Arg& arg : args) {
				if (arg.name == p.name) {
					given = &arg;
				}
			}
			Input input;
			if (p.name == "index") {
				input.literal = AddLiteral(slab::mg::Value::Integer(0)); // the loop's
			} else if (given) {
				const ResolvedArg r = ResolveArg(*given, p.type.base);
				if (r.connected) {
					input.source = InputSource::Connection;
					input.port = r.port;
				} else {
					input.literal = AddLiteral(r.literal);
				}
			} else if (!p.defaultGeomprop.empty()) {
				input.source = InputSource::Connection;
				input.port = Geomprop(p.defaultGeomprop);
			} else {
				input.literal = AddLiteral(p.defaultValue);
			}
			inputs.push_back(input);
		}
		std::vector<ValueType> outputs;
		for (const FunctionOutput& o : f.outputs) {
			outputs.push_back(o.type);
		}
		return Append(NodeClass::Fold, function, std::move(name), std::move(inputs), std::move(outputs), kWorkingColorSpace);
	}

	uint32_t MaterialGraphBuilder::AddCustomDef(CustomNodeDef def) {
		m_graph.customDefs.push_back(std::move(def));
		return static_cast<uint32_t>(m_graph.customDefs.size() - 1);
	}

	NodeId MaterialGraphBuilder::Custom(uint32_t defIndex, std::span<const Arg> args, std::string name) {
		if (defIndex >= m_graph.customDefs.size()) {
			Fail("Custom: no custom definition " + std::to_string(defIndex));
		}
		const CustomNodeDef& def = m_graph.customDefs[defIndex];
		for (const Arg& arg : args) {
			if (std::none_of(def.inputs.begin(), def.inputs.end(), [&](const FunctionParameter& p) { return p.name == arg.name; })) {
				Fail(def.name + ": no input " + std::string(arg.name));
			}
		}
		std::vector<Input> inputs;
		for (const FunctionParameter& p : def.inputs) {
			const Arg* given = nullptr;
			for (const Arg& arg : args) {
				if (arg.name == p.name) {
					given = &arg;
				}
			}
			Input input;
			if (given) {
				const ResolvedArg r = ResolveArg(*given, p.type.base);
				if (r.connected) {
					input.source = InputSource::Connection;
					input.port = r.port;
				} else {
					input.literal = AddLiteral(r.literal);
				}
			} else {
				input.literal = AddLiteral(p.defaultValue);
			}
			inputs.push_back(input);
		}
		std::vector<ValueType> outputs;
		for (const FunctionOutput& o : def.outputs) {
			outputs.push_back(o.type);
		}
		return Append(NodeClass::Custom, defIndex, std::move(name), std::move(inputs), std::move(outputs), kWorkingColorSpace);
	}

	// --- Slices ---------------------------------------------------------------------------------------------------------

	namespace {
		bool IsSurfaceOperandInput(NodeClass cls, std::string_view input) {
			switch (cls) {
			case NodeClass::Mix: return input == "fg" || input == "bg";
			case NodeClass::Weight: return input == "in";
			case NodeClass::Layer: return input == "top" || input == "base";
			case NodeClass::Extension: return input == "in";
			default: return false;
			}
		}

		// Coordinate inputs of a node (language reference §3.1): an image node's texcoord, splitlr/splittb's texcoord,
		// heighttonormal's input, a custom node's passthrough or provided-rule inputs.
		bool IsCoordinateInput(const MaterialGraph& graph, const GraphBody& body, NodeId node, uint32_t k, const std::string& name) {
			const slab::mg::Node& n = body.nodes[node];
			if (n.cls == NodeClass::Value && n.def < NodeDefs().size()) {
				const NodeDef& def = GetNodeDef(n.def);
				if (def.cls == NodeDefClass::Texture) {
					return name == "texcoord" || (def.op == Op::Heighttonormal && name == "in");
				}
				return (def.op == Op::Splitlr || def.op == Op::Splittb) && name == "texcoord";
			}
			if (n.cls == NodeClass::Custom && n.def < graph.customDefs.size()) {
				const CustomNodeDef& c = graph.customDefs[n.def];
				if (c.derivative == DerivativeRule::Passthrough) {
					return name == c.derivativeInput;
				}
				if (c.derivative == DerivativeRule::Provided) {
					return k < c.inputs.size() && IsFloatValued(c.inputs[k].type.base);
				}
			}
			return false;
		}

		// What a function's calls read of it, per output: the slices, and whether the coverage slice reads the output's root
		// coverage (a surface output under a coverage-surface read). Seeding the body per output keeps a surface-only node out of
		// the coverage slice when only another output (an exported coverage) feeds it.
		struct FunctionSeeds {
			std::vector<uint32_t> outputs;
			std::vector<bool> coverageSurface;
			bool coordinate = false;
			bool operator==(const FunctionSeeds&) const = default;
		};

		// The reads of one port of a body's nodes: Calls need them per output.
		struct PortReads {
			std::map<std::pair<NodeId, uint32_t>, uint32_t> masks;
			std::set<std::pair<NodeId, uint32_t>> coverageSurface;
		};

		// What a function's body reads of each of its parameters, under the seeds its calls gave it: the slices, and whether the
		// coverage slice reads the parameter's root coverage (a surface parameter under a coverage-surface read). A call's argument
		// is read only as its parameter is (Materials_Cutover.md W110): an argument the body never reads is in no slice.
		struct ParameterReads {
			std::vector<std::vector<uint32_t>> masks;          // per function, per parameter
			std::vector<std::vector<bool>> coverageSurface;    // per function, per parameter
			bool operator==(const ParameterReads&) const = default;
		};

		// The parameter a call's or fold's input k passes (its index in the function's parameters), or kInvalid for another input
		// (a fold's count, combine, max and default).
		uint32_t ArgumentParameter(const MaterialGraph& graph, const slab::mg::Node& n, uint32_t k) {
			if (n.def >= graph.functions.size()) {
				return kInvalid;
			}
			if (n.cls == NodeClass::Call) {
				return k < graph.functions[n.def].parameters.size() ? k : kInvalid;
			}
			if (n.cls == NodeClass::Fold && k >= kFoldInputArguments) {
				const uint32_t p = k - kFoldInputArguments;
				return p < graph.functions[n.def].parameters.size() ? p : kInvalid;
			}
			return kInvalid;
		}

		// Backward propagation over one body. masks: slices per node (seeded); coverageSurface: surface nodes whose root
		// coverage the coverage slice reads; coordinate: coordinate-subgraph flags (seeded inside); ports: the body's seeds per
		// port. Calls collect seeds for their functions, per output, and read their arguments as the functions' bodies read their
		// parameters (`parameters`, from the last pass over the bodies).
		void Propagate(const MaterialGraph& graph, const GraphBody& body, std::vector<uint32_t>& masks, std::vector<bool>& coverageSurface,
			std::vector<bool>& coordinate, PortReads& ports, std::vector<FunctionSeeds>& functionSeeds, const ParameterReads& parameters) {
			for (size_t i = body.nodes.size(); i-- > 0;) {
				const NodeId id = static_cast<NodeId>(i);
				const slab::mg::Node& n = body.nodes[id];
				// A custom surface node has no coverage slice (OP7.2, LS2 open): its root coverage is 1, so the coverage slice reads
				// none of it.
				const bool customSurface = n.cls == NodeClass::Custom && n.def < graph.customDefs.size() && graph.customDefs[n.def].IsSurface();
				if (coverageSurface[id] && !customSurface && (n.cls == NodeClass::External || n.cls == NodeClass::Custom)) {
					// A field surface or a custom node's surface: its whole cone, conservatively. A function's surface is not: its body is
					// seeded per output below, and its arguments are read as its parameters are (W110).
					masks[id] |= kSliceCoverage;
				}
				if (n.cls == NodeClass::Call && n.def < graph.functions.size()) {
					FunctionSeeds& seeds = functionSeeds[n.def];
					const size_t outputs = graph.functions[n.def].outputs.size();
					seeds.outputs.resize(outputs, 0u);
					seeds.coverageSurface.resize(outputs, false);
					for (uint32_t o = 0; o < outputs; ++o) {
						if (const auto it = ports.masks.find({ id, o }); it != ports.masks.end()) {
							seeds.outputs[o] |= it->second;
						}
						if (ports.coverageSurface.contains({ id, o })) {
							seeds.coverageSurface[o] = true;
						}
					}
					if (coordinate[id]) {
						seeds.coordinate = true;
					}
				}
				// A fold (OP9.3): every output of the body feeds the combine, so each reads what the fold's outputs read. Its root
				// coverage is the weights' (Parameter) or the elements' surfaces' under them (Exact).
				bool foldSurfaceCoverage = false;
				if (n.cls == NodeClass::Fold && n.def < graph.functions.size()) {
					FunctionSeeds& seeds = functionSeeds[n.def];
					const GraphFunction& f = graph.functions[n.def];
					seeds.outputs.resize(f.outputs.size(), 0u);
					seeds.coverageSurface.resize(f.outputs.size(), false);
					const uint32_t kc = kFoldInputCombine;
					const bool exact = kc < n.inputCount && body.inputs[n.firstInput + kc].source == InputSource::Literal &&
						graph.literals[body.inputs[n.firstInput + kc].literal].s == "exact";
					foldSurfaceCoverage = coverageSurface[id];
					for (uint32_t o = 0; o < f.outputs.size(); ++o) {
						seeds.outputs[o] |= masks[id];
						if (foldSurfaceCoverage) {
							if (f.outputs[o].name == "weight") {
								seeds.outputs[o] |= kSliceCoverage;
							} else if (f.outputs[o].name == "out" && exact) {
								seeds.coverageSurface[o] = true;
							}
						}
					}
					if (foldSurfaceCoverage) {
						masks[id] |= kSliceCoverage;
					}
					if (coordinate[id]) {
						seeds.coordinate = true;
					}
				}
				// The canonical fold mix (br_fold_mix): its root coverage reads the element weights and the default's coverage.
				const bool foldMix = n.cls == NodeClass::Value && n.def < NodeDefs().size() && GetNodeDef(n.def).op == Op::BrFoldMix;
				const std::vector<std::string> names = InputNamesOf(graph, body, id);
				for (uint32_t k = 0; k < n.inputCount; ++k) {
					const Input& in = body.inputs[n.firstInput + k];
					if (in.source != InputSource::Connection || in.port.node >= id) {
						continue;
					}
					const NodeId src = in.port.node;
					const std::string& name = k < names.size() ? names[k] : std::string();
					// A call's or fold's argument: what the function's body reads of its parameter (W110).
					if (const uint32_t parameter = ArgumentParameter(graph, n, k); parameter != kInvalid) {
						const uint32_t mask = parameter < parameters.masks[n.def].size() ? parameters.masks[n.def][parameter] : 0u;
						masks[src] |= mask;
						ports.masks[{ src, in.port.output }] |= mask;
						if (parameter < parameters.coverageSurface[n.def].size() && parameters.coverageSurface[n.def][parameter]) {
							coverageSurface[src] = true;
							ports.coverageSurface.insert({ src, in.port.output });
						}
						if (coordinate[id]) {
							coordinate[src] = true;
						}
						continue;
					}
					masks[src] |= masks[id];
					ports.masks[{ src, in.port.output }] |= masks[id];
					if (coverageSurface[id]) {
						const bool foldOperand = (foldSurfaceCoverage || foldMix) && name == "default";
						const bool foldWeight = (foldSurfaceCoverage && name != "default") || (foldMix && (name == "index" || name == "weight"));
						if (IsSurfaceOperandInput(n.cls, name) || foldOperand) {
							coverageSurface[src] = true;
							ports.coverageSurface.insert({ src, in.port.output });
						} else if ((n.cls == NodeClass::Mix && name == "mix") || (n.cls == NodeClass::Weight && name == "weight") || foldWeight) {
							masks[src] |= kSliceCoverage;
							ports.masks[{ src, in.port.output }] |= kSliceCoverage;
						}
					}
					if (coordinate[id] || IsCoordinateInput(graph, body, id, k, name)) {
						coordinate[src] = true;
					}
				}
			}
		}

		SliceAnalysis AnalyzeSlicesWith(const MaterialGraph& graph, const ParameterReads& parameters, ParameterReads& read) {
			SliceAnalysis a;
			const size_t count = graph.body.nodes.size();
			a.nodeSlices.assign(count, 0u);
			a.coordinate.assign(count, false);
			std::vector<bool> coverageSurface(count, false);
			PortReads ports;
			const auto seed = [&](Port p, uint32_t mask) {
				if (p.Valid() && p.node < count) {
					a.nodeSlices[p.node] |= mask;
					ports.masks[{ p.node, p.output }] |= mask;
				}
			};
			const MaterialOutputs& o = graph.outputs;
			seed(o.surface, kSliceSurface);
			seed(o.occlusion, kSliceSurface);
			for (const BlendExport& e : o.blend) {
				seed(e.port, kSliceSurface);
			}
			seed(o.displacement, kSliceDisplacement);
			seed(o.alphaCutoff, kSliceCoverage);
			if (o.coverage.Valid()) {
				seed(o.coverage, kSliceCoverage);
			} else if (o.surface.Valid() && o.surface.node < count) {
				coverageSurface[o.surface.node] = true;
				ports.coverageSurface.insert({ o.surface.node, o.surface.output });
			}

			const size_t functions = graph.functions.size();
			std::vector<FunctionSeeds> functionSeeds(functions);
			Propagate(graph, graph.body, a.nodeSlices, coverageSurface, a.coordinate, ports, functionSeeds, parameters);

			a.functionSlices.resize(functions);
			a.functionCoordinate.resize(functions);
			// Functions only call earlier-defined functions or each other acyclically; iterate to a fixed point.
			bool changed = true;
			std::vector<std::optional<FunctionSeeds>> applied(functions);
			while (changed) {
				changed = false;
				for (size_t f = 0; f < functions; ++f) {
					if (applied[f] && *applied[f] == functionSeeds[f]) {
						continue;
					}
					applied[f] = functionSeeds[f];
					changed = true;
					const GraphBody& body = graph.functions[f].body;
					const FunctionSeeds& seeds = functionSeeds[f];
					std::vector<uint32_t> masks(body.nodes.size(), 0u);
					std::vector<bool> cover(body.nodes.size(), false);
					std::vector<bool> coord(body.nodes.size(), false);
					PortReads bodyPorts;
					const std::vector<FunctionOutput>& outputs = graph.functions[f].outputs;
					for (uint32_t k = 0; k < outputs.size(); ++k) {
						const Port port = outputs[k].port;
						if (!port.Valid() || port.node >= body.nodes.size()) {
							continue;
						}
						const uint32_t mask = k < seeds.outputs.size() ? seeds.outputs[k] : 0u;
						masks[port.node] |= mask;
						bodyPorts.masks[{ port.node, port.output }] |= mask;
						if (k < seeds.coverageSurface.size() && seeds.coverageSurface[k]) {
							cover[port.node] = true;
							bodyPorts.coverageSurface.insert({ port.node, port.output });
						}
						if (seeds.coordinate) {
							coord[port.node] = true;
						}
					}
					std::vector<FunctionSeeds> nestedSeeds(functions);
					Propagate(graph, body, masks, cover, coord, bodyPorts, nestedSeeds, parameters);
					// What the body reads of its parameters (a Parameter node's def is its parameter's index).
					for (NodeId id = 0; id < body.nodes.size(); ++id) {
						const slab::mg::Node& node = body.nodes[id];
						if (node.cls != NodeClass::Parameter || node.def >= read.masks[f].size()) {
							continue;
						}
						read.masks[f][node.def] |= masks[id];
						if (cover[id]) {
							read.coverageSurface[f][node.def] = true;
						}
					}
					a.functionSlices[f] = std::move(masks);
					a.functionCoordinate[f] = std::move(coord);
					for (size_t g = 0; g < functions; ++g) {
						FunctionSeeds& into = functionSeeds[g];
						const FunctionSeeds& from = nestedSeeds[g];
						into.outputs.resize(std::max(into.outputs.size(), from.outputs.size()), 0u);
						into.coverageSurface.resize(std::max(into.coverageSurface.size(), from.coverageSurface.size()), false);
						for (size_t o = 0; o < from.outputs.size(); ++o) {
							into.outputs[o] |= from.outputs[o];
						}
						for (size_t o = 0; o < from.coverageSurface.size(); ++o) {
							if (from.coverageSurface[o]) {
								into.coverageSurface[o] = true;
							}
						}
						into.coordinate = into.coordinate || from.coordinate;
					}
				}
			}
			for (size_t f = 0; f < functions; ++f) {
				if (a.functionSlices[f].empty()) {
					a.functionSlices[f].assign(graph.functions[f].body.nodes.size(), 0u);
					a.functionCoordinate[f].assign(graph.functions[f].body.nodes.size(), false);
				}
			}
			return a;
		}
	} // namespace

	SliceAnalysis AnalyzeSlices(const MaterialGraph& graph) {
		// Calls read their arguments as the functions' bodies read their parameters (W110), which the bodies' analysis gives: the
		// whole analysis runs again until those reads are stable (they only grow, so it ends).
		ParameterReads parameters;
		parameters.masks.resize(graph.functions.size());
		parameters.coverageSurface.resize(graph.functions.size());
		for (size_t f = 0; f < graph.functions.size(); ++f) {
			parameters.masks[f].assign(graph.functions[f].parameters.size(), 0u);
			parameters.coverageSurface[f].assign(graph.functions[f].parameters.size(), false);
		}
		for (;;) {
			ParameterReads read = parameters;
			SliceAnalysis a = AnalyzeSlicesWith(graph, parameters, read);
			if (read == parameters) {
				return a;
			}
			parameters = std::move(read);
		}
	}


	// --- Dump -----------------------------------------------------------------------------------------------------------

	namespace {
		void DumpBody(const MaterialGraph& graph, const GraphBody& body, std::ostringstream& out, const char* indent) {
			for (NodeId id = 0; id < body.nodes.size(); ++id) {
				const slab::mg::Node& n = body.nodes[id];
				out << indent << id << " " << NodeClassName(n.cls) << " ";
				switch (n.cls) {
				case NodeClass::Value:
				case NodeClass::External:
				case NodeClass::Mix:
				case NodeClass::Weight:
				case NodeClass::Layer: out << (n.def < NodeDefs().size() ? GetNodeDef(n.def).name : std::string("?")); break;
				case NodeClass::Closure: out << (n.def < KindSchemaCount() ? GetKindSchema(n.def).node : std::string("?")); break;
				case NodeClass::Call: out << (n.def < graph.functions.size() ? graph.functions[n.def].name : std::string("?")); break;
				case NodeClass::Custom: out << (n.def < graph.customDefs.size() ? graph.customDefs[n.def].name : std::string("?")); break;
				case NodeClass::Parameter: out << "#" << n.def; break;
				case NodeClass::Extension: out << (n.def < ExtensionSchemaCount() ? GetExtensionSchema(n.def).node : std::string("?")); break;
				case NodeClass::Fold: out << (n.def < graph.functions.size() ? graph.functions[n.def].name : std::string("?")); break;
				}
				out << " '" << n.name << "' ->";
				for (uint32_t k = 0; k < n.outputCount; ++k) {
					out << " " << FormatType(body.outputTypes[n.firstOutput + k]);
				}
				if (n.external != kInvalid) {
					out << " [decl " << n.external << "]";
				}
				if (n.colorSpace != kWorkingColorSpace) {
					out << " [" << ColorSpaceName(n.colorSpace) << "]";
				}
				out << "\n";
				const std::vector<std::string> names = InputNamesOf(graph, body, id);
				for (uint32_t k = 0; k < n.inputCount; ++k) {
					const Input& in = body.inputs[n.firstInput + k];
					out << indent << "    " << (k < names.size() ? names[k] : std::string("?")) << " = ";
					if (in.source == InputSource::Connection) {
						out << "node " << in.port.node << "." << in.port.output;
					} else if (in.literal < graph.literals.size()) {
						out << TypeName(graph.literals[in.literal].type) << " \"" << FormatValue(graph.literals[in.literal]) << "\"";
					}
					out << "\n";
				}
			}
		}
	} // namespace

	std::string DumpMaterialGraph(const MaterialGraph& graph) {
		std::ostringstream out;
		out << "material " << graph.name << "\n";
		DumpBody(graph, graph.body, out, "  ");
		for (size_t i = 0; i < graph.externals.size(); ++i) {
			const ExternalDecl& e = graph.externals[i];
			out << "  decl " << i << " '" << e.name << "' " << FormatType(e.type)
				<< (e.read == ExternalRead::ListCount ? " list count" : e.read == ExternalRead::ListField ? " list field '" + e.field + "'" : std::string())
				<< " missing=" << MissingPolicyName(e.missing) << " node "
				<< e.node << (e.function == kInvalid ? "" : " in function " + std::to_string(e.function)) << "\n";
		}
		for (size_t f = 0; f < graph.functions.size(); ++f) {
			const GraphFunction& fn = graph.functions[f];
			out << "  function " << f << " " << fn.name << " (" << fn.node << ")\n";
			for (const FunctionParameter& p : fn.parameters) {
				out << "    param " << p.name << " " << FormatType(p.type) << "\n";
			}
			DumpBody(graph, fn.body, out, "      ");
			for (const FunctionOutput& o : fn.outputs) {
				out << "    output " << o.name << " = node " << o.port.node << "." << o.port.output << "\n";
			}
		}
		const MaterialOutputs& o = graph.outputs;
		const auto port = [](Port p) { return p.Valid() ? "node " + std::to_string(p.node) + "." + std::to_string(p.output) : std::string("unset"); };
		out << "  outputs surface=" << port(o.surface) << " coverage=" << port(o.coverage) << " alpha=" << AlphaModeName(o.alphaMode)
			<< " cutoff=" << port(o.alphaCutoff) << " twoSided=" << (o.twoSided ? "true" : "false") << " displacement=" << port(o.displacement)
			<< " occlusion=" << port(o.occlusion);
		for (const BlendExport& e : o.blend) {
			out << " blend." << e.name << "=" << port(e.port);
		}
		out << "\n";
		return out.str();
	}

} // namespace slab::mg
