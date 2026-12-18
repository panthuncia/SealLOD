#pragma once

// The material graph: the compiled side's IR (docs/material/Materials_Graph_IR.md, the description; Materials_Overhaul_Plan.md
// §3; Materials_Language_Reference.md). It is what a MaterialX document over stdlib, pbrlib and brlib loads into, node for
// node, after MaterialX's own flattening of node-graph definitions. It lives beside SlabGraph (SlabGraph.h), which keeps the
// render path until the OP5 cutover.
//
// Shape:
//   - A graph body is a node array in topological order (every connected input names a smaller node id), an input pool and
//     an output type pool. A node is a class, a definition and the slice of the pools it owns. Ids are indices.
//   - A node's inputs are its definition's inputs, in the definition's order, each a literal or a connection to one output
//     (a Port) of an earlier node. Unset inputs are filled with the definition's default by the builder; an input whose
//     definition names a defaultgeomprop gets the geometric node that supplies it. So nothing in a graph is implicit.
//   - Value nodes are MaterialX node definitions (MaterialNodeDefs.h). External values are declarations (ExternalDecl): a
//     br_external, a geompropvalue, or a standard geometric node; a provider satisfies them at link (MaterialProviders.h).
//   - Surface nodes are closure nodes (a registered kind schema, KindSchema below), the operators Mix, Weight and Layer,
//     with brlib's inputs, and extension nodes (a registered extension kind's schema, ExtensionSchema below), which apply an
//     extension to every eligible closure of their input surface. A surface value is the output of one of them (type
//     brsurface).
//   - Graph functions are bodies with typed parameters and outputs, called by Call nodes and inlined by the compiler. Custom
//     nodes are function providers (plan §3.3, §3.4): a definition with an HLSL implementation and its registration.
//   - A Fold node (OP9.3) calls a function once per element of a record list, its `index` parameter the element's index, and
//     combines what each call gives (FoldCombine; MaterialFold.h, Materials_Language_Reference.md §3.8).
//   - The material's named outputs (plan §3.6) are ports of the root body.
//
// No values fold here: a builder appends what it is told. Canonicalisation is the compiler's (plan §4.1 stage 2, OP2).

#include <array>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "SlabCore/MaterialNodeDefs.h"
#include "SlabCore/MaterialTypes.h"
#include "SlabCore/SlabKindIds.h"

namespace slab {
	class ClosureKindModel;   // SlabKinds.h
	class ExtensionKindModel; // SlabKinds.h
}

namespace slab::mg {

	using NodeId = uint32_t;

	// One output of one node: a value.
	struct Port {
		NodeId node = kInvalid;
		uint32_t output = 0;
		bool Valid() const { return node != kInvalid; }
		bool operator==(const Port&) const = default;
		auto operator<=>(const Port&) const = default;
	};

	enum class NodeClass : uint8_t {
		Value = 0, // a primitive or texture node definition (def: NodeDefId)
		External,  // an external value (def: NodeDefId of br_external, geompropvalue or a geometric node; external: its declaration)
		Closure,   // a closure kind (def: KindSchemaId)
		Mix,       // brlib br_mix (def: NodeDefId); inputs fg, bg, mix, mode
		Weight,    // brlib br_weight; inputs in, weight
		Layer,     // brlib br_layer; inputs top, base, thickness, darkening
		Call,      // a graph function call (def: index into MaterialGraph::functions)
		Custom,    // a custom node (def: index into MaterialGraph::customDefs)
		Parameter, // inside a function body: a parameter (def: its index); no inputs, one output
		Extension, // a registered extension kind (def: ExtensionSchemaId); inputs in (brsurface), then the kind's parameters
		Fold,      // a bounded fold (def: index into MaterialGraph::functions, the body); inputs count, combine, max, default, then the
		           // body's parameters (its `index` is the loop's); outputs the body's, combined (OP9.3)
	};
	const char* NodeClassName(NodeClass cls);

	enum class InputSource : uint8_t {
		Literal = 0,    // MaterialGraph::literals[literal]
		Connection = 1, // port
	};

	struct Input {
		InputSource source = InputSource::Literal;
		uint32_t literal = kInvalid;
		Port port;
	};

	struct Node {
		NodeClass cls = NodeClass::Value;
		uint32_t def = kInvalid;
		std::string name; // the document's node name: diagnostics name nodes by it
		uint32_t firstInput = 0;
		uint32_t inputCount = 0;
		uint32_t firstOutput = 0;
		uint32_t outputCount = 0;
		uint32_t external = kInvalid; // NodeClass::External: index into MaterialGraph::externals
		// The colour space of the data this node reads (image, geomcolor, geompropvalue, br_external): decoding to the working
		// space is part of the node (language reference §1.3). The working space for every other node.
		ColorSpace colorSpace = kWorkingColorSpace;
		// A conditional the compiler emits as an `if` (plan §3.2): the unselected side is not evaluated. Values are equal either way.
		bool branch = false;
	};

	struct GraphBody {
		std::vector<Node> nodes;
		std::vector<Input> inputs;
		std::vector<ValueType> outputTypes; // per node output, spaces inferred (InferOutputTypes)
	};

	// --- External values (plan §3.3) --------------------------------------------------------------------------------------

	enum class MissingPolicy : uint8_t {
		Default = 0,  // the declaration's default (OD16)
		Marker = 1,   // the default, shown by the debug view always
		Required = 2, // the material renders as its proxy and reports
	};
	const char* MissingPolicyName(MissingPolicy policy);

	enum class ExternalOrigin : uint8_t {
		Declared = 0,  // brlib br_external: any registered provider
		GeomProp = 1,  // MaterialX geompropvalue: a named mesh stream (language reference §1.5)
		Geometric = 2, // a standard geometric or application node: the host's built-in providers
	};

	// What a declaration reads (OP9.2): a single value, or a record list's length or one field of one of its records (brlib's
	// br_list_count and br_list_get; plan §11.5 "Record lists"). A list read binds only to a provider with a record schema
	// (ProviderRegistration::record).
	enum class ExternalRead : uint8_t {
		Value = 0,
		ListCount, // integer: the list's length at the sample; fallback 0
		ListField, // one field (`field`) of record `index` (the node's input); outside [0, count): the node's default
	};

	// A value the graph reads but does not compute. Its default is the declaring node's `default` input when it has one
	// (br_external, geompropvalue, br_list_get), else `fallback`.
	struct ExternalDecl {
		std::string name;        // the registered name: "snow.depth", a stream name, or a geometric node's canonical name
		ValueType type;          // with its space
		ColorSpace colorSpace = kWorkingColorSpace; // the space the provider's value is decoded from
		MissingPolicy missing = MissingPolicy::Default;
		ExternalOrigin origin = ExternalOrigin::Declared;
		ExternalRead read = ExternalRead::Value;
		std::string field; // ListField: the record field's name
		uint32_t function = kInvalid; // the body that declares it: kInvalid for the root, else a function index
		NodeId node = kInvalid;
		Value fallback;               // geometric nodes: MaterialX's value when the property is missing
	};

	// The canonical name of a geometric node's value (language reference §1.5): Pobject, Pworld, Pmodel, Nworld, ..., Tworld,
	// Tworld1 (UV set 1's frame), Bworld, uv0, uv1, color0, time, frame. geompropvalue names map through the same aliases
	// (UV0, TEXCOORD_1, COLOR_0, Nworld, ...).
	std::string GeometricName(Op op, Space space, int32_t index);
	std::string CanonicalGeompropName(std::string_view geomprop);

	// --- Closure kinds (plan §3.5) ----------------------------------------------------------------------------------------

	// What a kind's input means to the closure the reference builds (SlabParameters, SlabReference.h). A registered kind's own
	// parameters are Record inputs, encoded by its ClosureKindModel::EncodeRecord in recordIndex order.
	enum class KindInputRole : uint8_t {
		DiffuseAlbedo = 0, // a Fuzz's colour as well
		F0,
		F90,
		Roughness,
		DiffuseRoughness,
		Emission,
		Medium, // static boolean: the slab has an absorbing medium
		MediumTransmittance,
		MediumDistance,
		Glint, // static boolean: the Glint distribution variant
		GlintDensity,
		GlintMicroRoughness,
		GlintFilterWidth,
		Normal,
		Record,
		GlintTexcoord, // the glint lattice's coordinate; its screen derivatives are the footprint (a gradient consumer)
	};

	struct KindSchemaInput {
		std::string name;
		ValueType type;
		Value defaultValue;
		bool isStatic = false;      // uniform: selects structure (feature bits), never connected
		bool geometricNormal = false; // unset: the geometric normal (brlib's defaultgeomprop="Nworld")
		KindInputRole role = KindInputRole::Record;
		uint32_t recordIndex = 0;
	};

	// A closure kind's node: brlib publishes one per kind (ND_br_slab, ND_br_fuzz); a module registering a kind registers its
	// schema the same way (plan §8). The schema is the kind's named inputs; the Slab kind's parameter set is not special.
	struct KindSchema {
		std::string node;    // br_slab
		std::string nodedef; // ND_br_slab
		ClosureKind kind = ClosureKind::Slab;
		uint32_t version = 1; // enters program identity
		std::vector<KindSchemaInput> inputs;
		uint32_t InputIndex(std::string_view input) const;
	};
	using KindSchemaId = uint32_t;

	// The registry starts with Slab (ND_br_slab's inputs) and Fuzz (ND_br_fuzz's). Registration throws std::invalid_argument
	// for a node name or kind id already registered and for an input without a type.
	KindSchemaId RegisterKindSchema(KindSchema schema);
	const KindSchema& GetKindSchema(KindSchemaId id);
	KindSchemaId FindKindSchema(std::string_view node);
	KindSchemaId FindKindSchema(ClosureKind kind); // at most one schema per kind id
	uint32_t KindSchemaCount();

	// --- Registered closure kinds' schemas (Materials_Cutover.md stage 4e) ---
	//
	// A registered kind's node definition is its schema. A document can declare it (the MaterialX loader) and a module registers
	// it with the kind (materials::RegisterClosureKind, from the model's RecordInputs). Both derive it the same way, so one kind
	// has one schema: inputs keep their declared order; an input's role comes from its name and type (RegisteredKindInputRole);
	// a normal input is in world space; the rest are Record inputs, numbered in order.

	// Role by name: diffuse_albedo, albedo or color (color3) DiffuseAlbedo; f0, f90 (color3); roughness, diffuse_roughness
	// (float); emission (color3); normal (vector3); everything else Record.
	KindInputRole RegisteredKindInputRole(std::string_view name, BaseType type);
	// Sets every input's role, the normal's space and the record indices from the inputs' names and types.
	void AssignRegisteredKindRoles(KindSchema& schema);
	// br_<name in lower case> for a kind name (EXTERNAL_DIFFUSE: br_external_diffuse); the loader's inverse.
	std::string RegisteredKindNodeName(std::string_view kindName);
	// The kind's node definition: the Slab inputs FromBase starts from (br_slab's diffuse_albedo, f0, f90, roughness,
	// diffuse_roughness, emission and normal, with br_slab's defaults; the normal is the geometric one when unset), then its
	// RecordInputs. Node RegisteredKindNodeName(Name()), definition ND_<node>.
	KindSchema RegisteredKindSchema(const ClosureKindModel& kind);
	// Equal names, types, roles, record indices, uniform and geometric-normal flags, and defaults (but a geometric normal's).
	bool SameKindSchema(const KindSchema& a, const KindSchema& b);
	// The record floats a closure of this schema carries for a material's parameters: parameter k is record component k; a
	// missing component takes its input's default; parameters past the schema's components are dropped.
	uint32_t KindRecordComponents(const KindSchema& schema);
	std::vector<double> KindRecordValues(const KindSchema& schema, std::span<const double> parameters);

	// --- Extension kinds' schemas (OP8.1) ---
	//
	// A registered extension kind's node (SlabKinds.h ExtensionKindModel): br_ext_<name in lower case>, definition ND_<node>,
	// input `in` (brsurface), the kind's ParameterInputs as Record inputs numbered in order, output brsurface. It applies the
	// extension, with the parameters' values, to every closure of `in` that can take it: an extension of any interface to every
	// closure with a specular lobe (not Fuzz); a closure that already carries kMaxExtensionsPerClosure extensions, or one of
	// this kind, keeps what it has and the compiler reports it (DiagnosticCode::Extension). The compiler pushes the node through
	// Mix, Weight and Layer to the closures (an extension node's `in` in the canonical graph is a closure, or another extension
	// node over one). The Glint extension has no node: br_slab's glint inputs author it (KindInputRole::Glint*). A module
	// registers the schema with the kind (materials::RegisterExtensionKind); a document can declare it (the MaterialX loader),
	// derived the same way, so one kind has one schema.
	struct ExtensionSchema {
		std::string node;    // br_ext_ripple
		std::string nodedef; // ND_br_ext_ripple
		ExtensionKind kind = ExtensionKind::Glint;
		uint32_t version = 1; // enters program identity
		std::vector<KindSchemaInput> inputs; // inputs[0] is `in` (brsurface); the rest are Record inputs
		uint32_t InputIndex(std::string_view input) const;
	};
	using ExtensionSchemaId = uint32_t;

	// The registry starts empty. Registration throws std::invalid_argument for a node name or kind id already registered, for an
	// input without a name or type, and when inputs[0] is not `in` of type brsurface.
	ExtensionSchemaId RegisterExtensionSchema(ExtensionSchema schema);
	const ExtensionSchema& GetExtensionSchema(ExtensionSchemaId id);
	ExtensionSchemaId FindExtensionSchema(std::string_view node);
	ExtensionSchemaId FindExtensionSchema(ExtensionKind kind);
	uint32_t ExtensionSchemaCount();
	// br_ext_<name in lower case> for a kind name (RIPPLE: br_ext_ripple); the loader's inverse.
	std::string RegisteredExtensionNodeName(std::string_view kindName);
	// The kind's node definition, from its ParameterInputs (at most kExtensionParameterFloats floats in all; throws otherwise).
	ExtensionSchema RegisteredExtensionSchema(const ExtensionKindModel& kind);
	// Equal node, kind, names, types, record indices and defaults.
	bool SameExtensionSchema(const ExtensionSchema& a, const ExtensionSchema& b);
	// The parameter floats an extension node of this schema passes to ExtensionKindModel::Encode for a material's parameters
	// (KindRecordValues' rule: a missing component takes its input's default).
	std::vector<double> ExtensionParameterValues(const ExtensionSchema& schema, std::span<const double> parameters);
	// The extensions a closure of `kind` carries (the rule extension nodes apply, shared by the compiler, the fit's shape and the
	// reference): its glint first, then `applied` in order (the extension nodes over it, inner first). One the closure cannot
	// take is skipped and its index into `applied` goes to `skipped`: a Distribution extension on a closure without a specular
	// lobe (Fuzz), a kind it already carries, one past kMaxExtensionsPerClosure.
	ExtensionKindList ClosureExtensions(ClosureKind kind, bool glint, std::span<const ExtensionKind> applied, std::vector<uint32_t>* skipped = nullptr);

	// --- Functions and custom nodes (plan §3.4) ---------------------------------------------------------------------------

	struct FunctionParameter {
		std::string name;
		ValueType type;
		Value defaultValue;
		bool uniform = false;
		// MaterialX's defaultgeomprop ("Pobject", "UV0", ...): an unset argument is the caller's geometric node for it, not
		// defaultValue (library functions written in MaterialX, MaterialLibraryFunctions.h).
		std::string defaultGeomprop;
	};
	struct FunctionOutput {
		std::string name;
		ValueType type;
		Port port; // in the function's body
	};

	// A MaterialX node graph with a typed interface, inlined by the compiler. Its body's Parameter nodes are its parameters.
	struct GraphFunction {
		std::string name; // the node definition it implements (ND_...)
		std::string node; // the node name calls use
		uint32_t version = 1;
		std::vector<FunctionParameter> parameters;
		std::vector<FunctionOutput> outputs;
		GraphBody body;
	};

	// The rule a custom node's outputs are differentiated by (language reference §3.7).
	enum class DerivativeRule : uint8_t {
		Unstated = 0, // no rule stated: an error in a coordinate subgraph
		None,         // outputs carry no gradient
		Passthrough,  // vector outputs take one input's gradient (derivativeInput)
		Provided,     // the function returns gradients
		Finite,       // three-point evaluation (pure nodes only)
	};

	// Slices of a program (plan §4.1 stage 5). SurfaceLite is the Surface slice fitted to one closure, so it reads what Surface
	// reads.
	enum SliceBits : uint32_t {
		kSliceCoverage = 1u << 0,
		kSliceDisplacement = 1u << 1,
		kSliceSurface = 1u << 2,
		kSliceAll = kSliceCoverage | kSliceDisplacement | kSliceSurface,
	};
	enum class Slice : uint8_t { Coverage = 0, Displacement = 1, Surface = 2 };
	inline constexpr uint32_t kSliceCount = 3;
	const char* SliceName(Slice slice);
	std::optional<uint32_t> ParseStages(std::string_view text); // "surface,coverage", "all"

	// One closure a custom surface node declares (OP7.2, Materials_Layered_Study.md §5): its kind and features.
	struct DeclaredClosure {
		ClosureKind kind = ClosureKind::Slab;
		bool glint = false; // the closure may carry a glint (the record reserves its words)
		bool operator==(const DeclaredClosure&) const = default;
	};
	// A custom surface node's static shape: the closures its function returns, which the compiler plans the record and the fit
	// against. Empty: the node has no surface output. This stage builds exactly one Slab closure, with or without a glint;
	// any other shape is refused with a diagnostic (Materials_Cutover.md W28).
	struct CustomSurfaceShape {
		std::vector<DeclaredClosure> closures;
		bool Empty() const { return closures.empty(); }
		uint32_t Glints() const;
		bool operator==(const CustomSurfaceShape&) const = default;
	};
	// "slab", "slab+glint" (MaterialX brshape); nullopt for anything else.
	std::optional<CustomSurfaceShape> ParseSurfaceShape(std::string_view text);
	std::string SurfaceShapeName(const CustomSurfaceShape& shape);
	// Empty when the shape is one this stage builds (one Slab closure, with or without a glint); else why not.
	std::string UnsupportedSurfaceShape(const CustomSurfaceShape& shape);

	// A custom node: a node definition with an HLSL implementation (MaterialX implementation target brhlsl) and the
	// registration terms of plan §3.4 (language reference §3.7: brpure, brderivative, brrequires, brstages).
	//
	// A custom surface node (OP7.2) has one output, of type surface, and a declared shape (`surface`). Its function is
	//   bool Fn(MaterialsHostSample s, <inputs as a value node's>, out MaterialsClosure c)
	// returning false where the node has no surface (the leaf's weight is then 0, as a field surface's). It has no coverage or
	// displacement slice (coverage 1) and needs no CPU twin (Materials_Codegen.md, "Custom surface nodes").
	struct CustomNodeDef {
		std::string name; // ND_fixture_brick
		std::string node; // fixture_brick
		uint32_t version = 1;
		std::vector<FunctionParameter> inputs;
		std::vector<FunctionOutput> outputs; // port unused
		std::string hlslFile;     // empty: a registered function provider of this definition's name supplies it
		std::string hlslFunction;
		bool pure = false;
		DerivativeRule derivative = DerivativeRule::Unstated;
		std::string derivativeInput; // Passthrough
		std::vector<std::string> requirements; // brrequires: requirement names (MaterialProviders.h ParseRequirement)
		uint32_t stages = kSliceAll;
		CustomSurfaceShape surface; // brshape: the declared shape of a surface output (empty for value nodes)
		// Some output is a surface (validation requires it to be the only output).
		bool IsSurface() const {
			for (const FunctionOutput& o : outputs) {
				if (o.type.base == BaseType::Surface) {
					return true;
				}
			}
			return false;
		}
	};

	// --- Outputs (plan §3.6) ----------------------------------------------------------------------------------------------

	enum class AlphaMode : uint8_t { Opaque = 0, Mask = 1, Blend = 2 };
	const char* AlphaModeName(AlphaMode mode);

	struct BlendExport {
		std::string name; // "height" for blend.height (brlib's blend_height)
		Port port;
	};

	// br_material's inputs as the graph's named outputs. Each is compiled only into the slices that need it.
	struct MaterialOutputs {
		Port surface;
		Port coverage; // invalid: the root coverage of `surface`
		AlphaMode alphaMode = AlphaMode::Opaque;
		Port alphaCutoff; // a material constant (or per-frame dynamic), not static (language reference §1.1)
		bool twoSided = false;
		Port displacement; // float along the normal, or vector3 in the tangent frame
		Port occlusion;
		std::vector<BlendExport> blend;
	};

	struct MaterialGraph {
		std::string name;
		GraphBody body;
		std::vector<Value> literals; // shared by the root and every function body
		// Numeric literals the compiler keeps static on an input that would make them slots (a fold of static values, a
		// declaration's fallback). The compiler's canonical graph lists them, so recompiling it gives the same program. Builders
		// and loaders leave it empty.
		std::vector<uint32_t> staticLiterals;
		std::vector<ExternalDecl> externals;
		std::vector<GraphFunction> functions;
		std::vector<CustomNodeDef> customDefs;
		MaterialOutputs outputs;

		const GraphBody& Body(uint32_t function) const { return function == kInvalid ? body : functions[function].body; }
		GraphBody& Body(uint32_t function) { return function == kInvalid ? body : functions[function].body; }
		std::span<const Input> InputsOf(const GraphBody& b, NodeId node) const { return { b.inputs.data() + b.nodes[node].firstInput, b.nodes[node].inputCount }; }
		ValueType OutputType(const GraphBody& b, Port port) const;
		ValueType OutputType(Port port) const { return OutputType(body, port); }
		ValueType InputType(const GraphBody& b, const Input& input) const;
	};

	// The node's input names, in order, whatever its class.
	std::vector<std::string> InputNamesOf(const MaterialGraph& graph, const GraphBody& body, NodeId node);
	uint32_t InputIndexOf(const MaterialGraph& graph, const GraphBody& body, NodeId node, std::string_view input);
	// The declared output types (without the inferred spaces) of a node.
	std::vector<ValueType> DeclaredOutputTypes(const MaterialGraph& graph, const GraphBody& body, NodeId node);

	// The output types of node `node` with spaces inferred from its inputs (MaterialGraph.cpp: SpaceRule): geometric nodes
	// take their space input, transforms their tospace, a closure normal is world, element-wise operations carry their
	// operands' common space. Returns false and fills `error` when operand spaces conflict.
	bool InferOutputTypes(const MaterialGraph& graph, const GraphBody& body, NodeId node, std::vector<ValueType>& types, std::string& error);

	// --- Diagnostics ------------------------------------------------------------------------------------------------------

	enum class Severity : uint8_t { Note = 0, Warning = 1, Error = 2 };

	enum class DiagnosticCode : uint16_t {
		// Structure and types (validation).
		InvalidReference = 0, // a node, port, literal or definition id out of range, or a cycle
		InputCount,
		TypeMismatch,          // an input's type differs from its definition's
		UniformConnected,      // a uniform (static) input is connected
		SpaceMismatch,         // operand or input spaces conflict
		UnknownNode,
		KindSchema,            // a closure's inputs do not match its kind schema
		ParameterStructure,    // Mix in Parameter mode over sides of different closure structure
		BadOutput,             // a material output of the wrong type
		BadExternal,           // a declaration without a name, or whose type differs from its node's
		StageViolation,        // a node or input is read by a slice its stages exclude
		ImpureCoordinate,      // an impure custom node without a derivative rule in a coordinate subgraph
		NotImplemented,        // valid IR the reference does not evaluate yet
		// Link (plan §3.3, the compile row).
		MissingProvider,       // no provider is registered under the name: the default
		RequiredMissing,       // a `required` declaration has no provider: the proxy
		ProviderTypeMismatch,  // the provider's type differs: an error, and the default
		ProviderSpaceMismatch, // the provider's space differs: the default
		ProviderStageExcluded, // the provider's stages or domain exclude a slice that reads it: the default in that slice
		ColorConversion,       // the provider's colour space differs: the link converts
		CustomUnresolved,      // a custom node with no implementation and no registered function provider
		DeferredStream,        // a geometry stream: presence is checked at instance registration
		// Provider registration.
		ProviderInvalid,
		ProviderDuplicate,
		// Reference.
		ReferenceValue,        // a value the reference had to replace (non-finite at the closure boundary, a fixture missing)
		// Loading a document (Plugins/Materials' MaterialX loader, MaterialsMtlx.h).
		LoadFailed,        // the document does not read, or a material cannot be mapped: the proxy
		UnknownColorSpace, // a colour space name outside the specification's table: the proxy (language reference §1.3)
		UnknownVersion,    // a node or shader version the pinned library does not have: the proxy (§1.7)
		ImageUnresolved,   // a texture name that cannot resolve (UDIM, a sequence, an unknown host attribute): the image's default (§1.6)
		UnitConversion,    // a unit that does not convert (unknown unit or unit type): the value as written
		// Custom surface nodes (OP7.2).
		SurfaceShape, // a custom surface node whose declared shape this stage does not build: the proxy (W28)
		// Extensions (OP8.1).
		Extension, // an extension a closure cannot take (no specular lobe, already two, one of its kind): skipped
	};
	const char* DiagnosticCodeName(DiagnosticCode code);

	struct Diagnostic {
		Severity severity = Severity::Error;
		DiagnosticCode code = DiagnosticCode::InvalidReference;
		uint32_t function = kInvalid; // kInvalid: the root body
		NodeId node = kInvalid;
		uint32_t input = kInvalid;
		std::string nodeName; // the document's name for the node, or the declaration's name
		std::string message;
	};
	bool HasErrors(std::span<const Diagnostic> diagnostics);
	std::string FormatDiagnostic(const Diagnostic& d);
	std::string FormatDiagnostics(std::span<const Diagnostic> diagnostics);

	// --- Builder ----------------------------------------------------------------------------------------------------------

	// An argument: a connection, a literal, or (for convenience) a number broadcast to the input's float type.
	struct Arg {
		std::string_view name;
		std::variant<Port, Value, double> value;
		Arg(std::string_view n, Port p) : name(n), value(p) {}
		Arg(std::string_view n, Value v) : name(n), value(std::move(v)) {}
		Arg(std::string_view n, double v) : name(n), value(v) {}
	};

	enum class MixMode : uint8_t { Exact = 0, Parameter = 1 };

	// --- Folds (OP9.3; plan §11.5, Materials_Layered_Study.md §4, LS4) ---------------------------------------------------------
	//
	// fold(list, body, combine, max): the body (a graph function with an integer parameter `index`) is called for the elements
	// i < n = min(max(count, 0), max) of a record list, count the list's br_list_count at the sample, and its outputs combined:
	//   Sum        outputs {out}: default + the sum of out over the elements (float, colour and vector types).
	//   Argmax     outputs {out, key}: out of the first element with the largest key, and that key; n = 0: default, key 0.
	//   Parameter  outputs {out (a surface of one closure), weight}: the elements' closures at coefficients c_i = max(w_i, 0) /
	//              max(1, W) and the default at fill = max(0, 1 - W) / max(1, W), W the sum of the clamped weights (a partition of
	//              unity that fills with the default and normalises over 1), merged as a chain of parameter-mode merges: element
	//              i at c_i / C_i (C_i the coefficients so far), the default last at fill. An empty default weights the merge of
	//              the elements by min(1, W) instead. weight is W.
	//   Exact      outputs {out (any surface), weight}: the same coefficients and chain mixed exactly, every element's closures
	//              kept: the static shape is the body's times max (bounded by the budget's closure count, 4).
	// max is a uniform integer in [1, kFoldMaxLimit]; it enters program identity, the list's contents do not.
	enum class FoldCombine : uint8_t { Sum = 0, Argmax = 1, Parameter = 2, Exact = 3 };
	const char* FoldCombineName(FoldCombine combine); // "sum", "argmax", "parameter", "exact"
	std::optional<FoldCombine> ParseFoldCombine(std::string_view text);
	inline constexpr int32_t kFoldMaxLimit = 64;
	inline constexpr int32_t kFoldExactMaxLimit = 4; // an Exact fold's max: at most the high budget's closures (LS4)
	// A Fold node's inputs before the body's parameters.
	inline constexpr uint32_t kFoldInputCount = 0, kFoldInputCombine = 1, kFoldInputMax = 2, kFoldInputDefault = 3, kFoldInputArguments = 4;

	// Appends nodes in topological order and fills every unset input. Throws std::invalid_argument for an unknown node, an
	// argument the definition does not have, or a signature no definition matches; the message names the node. Type rules
	// beyond resolution, and spaces, are validation's (ValidateGraph), so a builder can construct invalid graphs for tests.
	class MaterialGraphBuilder {
	public:
		explicit MaterialGraphBuilder(std::string name = {});

		// A value node by MaterialX node name. outputType picks the signature together with the arguments' types; Invalid lets
		// the arguments alone decide (for nodes with one definition per input type, e.g. magnitude).
		NodeId Node(std::string_view node, BaseType outputType, std::span<const Arg> args, std::string name = {});
		NodeId Node(std::string_view node, BaseType outputType, std::initializer_list<Arg> args, std::string name = {}) {
			return Node(node, outputType, std::span<const Arg>(args.begin(), args.size()), std::move(name));
		}
		// By definition: what a loader calls once MaterialX resolved the definition.
		NodeId NodeByDef(NodeDefId def, std::span<const Arg> args, std::string name = {}, ColorSpace colorSpace = kWorkingColorSpace);
		Port Constant(slab::mg::Value v, std::string name = {}); // a constant node
		Port Float(double v) { return Constant(slab::mg::Value::Float(v)); }
		Port Color(double r, double g, double b) { return Constant(slab::mg::Value::Color3(r, g, b)); }
		Port Vec3(double x, double y, double z) { return Constant(slab::mg::Value::Vector3(x, y, z)); }

		// br_external: a declaration of `type`, defaulting to `defaultValue` (a literal or a port; Surface: a surface port or
		// the empty surface).
		NodeId External(std::string declName, ValueType type, std::variant<Port, slab::mg::Value> defaultValue, MissingPolicy missing = MissingPolicy::Default,
			ColorSpace colorSpace = kWorkingColorSpace, std::string name = {});
		// Record lists (OP9.2): br_list_count, and br_list_get of one field of record `index` (a filename field takes no default:
		// absent, it is no texture).
		NodeId ListCount(std::string listName, MissingPolicy missing = MissingPolicy::Default, std::string name = {});
		NodeId ListGet(std::string listName, std::string field, BaseType type, std::variant<Port, int32_t> index,
			std::optional<std::variant<Port, slab::mg::Value>> defaultValue = std::nullopt, MissingPolicy missing = MissingPolicy::Default,
			ColorSpace colorSpace = kWorkingColorSpace, std::string name = {});
		// geompropvalue.
		NodeId GeomProp(std::string geomprop, BaseType type, std::variant<Port, slab::mg::Value> defaultValue, ColorSpace colorSpace = kWorkingColorSpace,
			std::string name = {});

		NodeId Closure(std::string_view kindNode, std::span<const Arg> args, std::string name = {});
		NodeId Closure(std::string_view kindNode, std::initializer_list<Arg> args, std::string name = {}) {
			return Closure(kindNode, std::span<const Arg>(args.begin(), args.size()), std::move(name));
		}
		// An extension node (br_ext_*) over `in`; unset parameters take their defaults.
		NodeId Extension(std::string_view extensionNode, Port in, std::span<const Arg> args, std::string name = {});
		NodeId Extension(std::string_view extensionNode, Port in, std::initializer_list<Arg> args, std::string name = {}) {
			return Extension(extensionNode, in, std::span<const Arg>(args.begin(), args.size()), std::move(name));
		}
		// Unset surface operands are the empty surface; an unset darkening is 1.
		NodeId Mix(Port bg, Port fg, std::variant<Port, double> mix, MixMode mode = MixMode::Exact, std::string name = {});
		NodeId Weight(Port in, std::variant<Port, double> weight, std::string name = {});
		NodeId Layer(Port top, Port base, std::variant<Port, double> thickness, std::variant<Port, double> darkening = 1.0, std::string name = {});

		// Functions: a body built by another builder whose Parameter nodes (AddParameter) are the interface. The body's
		// literals, externals and functions move into this graph. Returns the function index. A parameter with a defaultGeomprop
		// that a Call leaves unset reads the caller's geometric node for it (Geomprop).
		Port Parameter(std::string paramName, ValueType type, slab::mg::Value defaultValue, bool uniform = false, std::string defaultGeomprop = {});
		uint32_t AddFunction(std::string defName, std::string node, MaterialGraphBuilder&& body, std::vector<std::pair<std::string, Port>> outputs);
		NodeId Call(uint32_t function, std::span<const Arg> args, std::string name = {});
		NodeId Call(uint32_t function, std::initializer_list<Arg> args, std::string name = {}) {
			return Call(function, std::span<const Arg>(args.begin(), args.size()), std::move(name));
		}
		// A fold of `function` over record list `listName` (a br_list_count node is appended for its count). The function has an
		// integer parameter `index` (the element's index, never an argument) and the outputs the combine needs (FoldCombine);
		// `defaultValue` has the type of its `out`. Throws std::invalid_argument for a function without `index`.
		NodeId Fold(uint32_t function, std::string listName, FoldCombine combine, int32_t max, std::variant<Port, slab::mg::Value> defaultValue,
			std::span<const Arg> args, std::string name = {});
		NodeId Fold(uint32_t function, std::string listName, FoldCombine combine, int32_t max, std::variant<Port, slab::mg::Value> defaultValue,
			std::initializer_list<Arg> args, std::string name = {}) {
			return Fold(function, std::move(listName), combine, max, std::move(defaultValue), std::span<const Arg>(args.begin(), args.size()), std::move(name));
		}
		// The same over a count port the caller built (the MaterialX loader: a br_list_count it appended).
		NodeId FoldOver(uint32_t function, Port count, FoldCombine combine, int32_t max, std::variant<Port, slab::mg::Value> defaultValue,
			std::span<const Arg> args, std::string name = {});

		uint32_t AddCustomDef(CustomNodeDef def);
		NodeId Custom(uint32_t def, std::span<const Arg> args, std::string name = {});
		NodeId Custom(uint32_t def, std::initializer_list<Arg> args, std::string name = {}) {
			return Custom(def, std::span<const Arg>(args.begin(), args.size()), std::move(name));
		}

		// The geometric node that supplies a defaultgeomprop ("UV0", "Nworld", ...), created once per property per body. Throws for
		// a name ParseDefaultGeomprop does not know.
		Port Geomprop(std::string_view geomprop);

		MaterialOutputs& Outputs() { return m_graph.outputs; }
		void SetBranch(NodeId node, bool branch) { m_graph.body.nodes[node].branch = branch; }

		static Port Out(NodeId node, uint32_t output = 0) { return { node, output }; }
		const MaterialGraph& Graph() const { return m_graph; }
		MaterialGraph Build() { return std::move(m_graph); }

	private:
		struct ResolvedArg {
			bool connected = false;
			Port port;
			slab::mg::Value literal;
		};
		ResolvedArg ResolveArg(const Arg& arg, BaseType inputType) const;
		BaseType ArgType(const Arg& arg) const;
		uint32_t AddLiteral(slab::mg::Value v);
		// Appends a node with its inputs (in definition order) and its declared output types; infers spaces.
		NodeId Append(NodeClass cls, uint32_t def, std::string name, std::vector<Input> inputs, std::vector<ValueType> outputs, ColorSpace colorSpace,
			uint32_t external = kInvalid);
		NodeId AppendDef(NodeClass cls, NodeDefId def, std::span<const Arg> args, std::string name, ColorSpace colorSpace);

		MaterialGraph m_graph;
		std::vector<std::pair<std::string, Port>> m_geomprops;
		std::vector<FunctionParameter> m_parameters;
	};

	// --- Slices and coordinate subgraphs -----------------------------------------------------------------------------------

	// For each node of the root body, the slices that read it; for each function, the union over its calls. The coverage
	// slice reads the coverage output, or (when it is unconnected) the Mix and Weight weights of the surface tree, which are
	// what the root coverage depends on. The displacement slice reads the displacement output; the surface slice everything
	// the other outputs read.
	struct SliceAnalysis {
		std::vector<uint32_t> nodeSlices;                  // root body
		std::vector<std::vector<uint32_t>> functionSlices; // per function, per body node
		// Nodes in a coordinate subgraph (language reference §3.1): the backward cone of an image node's texcoord and of a
		// custom node input that takes a gradient. Root body only; functions are analysed through their calls.
		std::vector<bool> coordinate;
		std::vector<std::vector<bool>> functionCoordinate;
	};
	SliceAnalysis AnalyzeSlices(const MaterialGraph& graph);

	// Human-readable dump: nodes with their inputs and types, declarations, functions, outputs. Stable for tests and tools.
	std::string DumpMaterialGraph(const MaterialGraph& graph);

} // namespace slab::mg
