#pragma once

// The node definitions the material graph IR can hold (docs/material/Materials_Graph_IR.md §2): MaterialX's stdlib and pbrlib
// value nodes (primitives, geometric and application nodes, image nodes) and brlib's surface, external and material nodes,
// one row per MaterialX node definition with its signature. The rows are generated from the pinned MaterialX and brlib by
// Plugins/Materials/tools/mtlx_nodedef_table.py into src/MaterialNodeDefs.inc. A loader maps a document node to its row by the
// node definition MaterialX resolved for it (FindNodeDef by name); a builder resolves one from a node name and types
// (ResolveNodeDef), as MaterialX's getNodeDef does.
//
// Semantics are keyed by node name (Op): every definition of `add` is Op::Add, whatever its types. The node rules and CPU
// twins (MaterialReference.cpp) are written per Op and handle every signature of it.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "SlabCore/MaterialTypes.h"

namespace slab::mg {

	// One per node name. Primitives are the 96 names of Materials_Language_Primitives.md; providers are the geometric and
	// application nodes (plan §3.3); textures are the image nodes (ours, §4.3); brlib's nodes close the list.
	enum class Op : uint16_t {
		// Primitives.
		Absval, Acos, Add, And, ArtisticIor, Asin, Atan2, Blackbody, Burn, Ceil, Cellnoise2d, Cellnoise3d, ChiangHairAbsorptionFromColor,
		ChiangHairRoughness, Clamp, Combine2, Combine3, Combine4, Constant, Convert, Cos, Creatematrix, Crossproduct,
		DeonHairAbsorptionFromMelanin, Determinant, Difference, Disjointover, Divide, Dodge, Dot, Dotproduct, Exp, Extract, Flake2d, Flake3d,
		Floor, Fract, Fractal2d, Fractal3d, Hsvtorgb, Ifequal, Ifgreater, Ifgreatereq, In, Inside, Invert, Invertmatrix, Ln, Luminance,
		Magnitude, Mask, Matte, Max, Min, Minus, Mix, Modulo, Multiply, Noise2d, Noise3d, Normalize, Normalmap, Not, Or, Out, Outside, Over,
		Plus, Power, Premult, Ramplr, Ramptb, Remap, Rgbtohsv, Rotate2d, Rotate3d, RoughnessAnisotropy, RoughnessDual, Round, Screen, Sign,
		Sin, Smoothstep, Splitlr, Splittb, Sqrt, Subtract, Tan, Transformmatrix, Transformnormal, Transformpoint, Transformvector, Transpose,
		Unpremult, Worleynoise2d, Worleynoise3d,
		// Providers: geometric and application nodes.
		Position, Normal, Tangent, Bitangent, Texcoord, Geomcolor, Geompropvalue, Geompropvalueuniform, Time, Frame,
		// Textures.
		Image, Hextiledimage, Hextilednormalmap, Heighttonormal,
		// brlib.
		BrSlab, BrFuzz, BrMix, BrWeight, BrLayer, BrExternal, BrMaterial,
		// brlib record lists (OP9.2): externals whose value is a list (MaterialGraph.h ExternalRead).
		BrListCount, BrListGet,
		// brlib folds (OP9.3): the compiler's canonical form of a bounded fold over a record list (MaterialFold.h).
		BrFoldIndex, BrFoldSum, BrFoldArgmax, BrFoldMix,
		// brlib image nodes beyond 2D (CS3c, W103): a texture handle from data of type brtexture2darray, brtexture3d or
		// brtexturecube, sampled by the module (materialTextureDims.hlsli). Appended, so no earlier Op's value moves.
		BrImage2dArray, BrImage3d, BrImageCube,
		Count,
		Unknown = 0xffff,
	};
	inline constexpr uint32_t kPrimitiveOpCount = static_cast<uint32_t>(Op::Worleynoise3d) + 1;
	const char* OpName(Op op); // the MaterialX node name
	Op OpFromName(std::string_view node);
	inline bool IsPrimitiveOp(Op op) { return static_cast<uint32_t>(op) < kPrimitiveOpCount; }
	// brlib's external declarations: br_external and the record list reads (br_list_count, br_list_get).
	inline bool IsBrExternalOp(Op op) { return op == Op::BrExternal || op == Op::BrListCount || op == Op::BrListGet; }
	// The fold's combining nodes (br_fold_sum, br_fold_argmax, br_fold_mix): read per element, evaluated after the loop.
	inline bool IsBrFoldCombineOp(Op op) { return op == Op::BrFoldSum || op == Op::BrFoldArgmax || op == Op::BrFoldMix; }
	// brlib's image nodes of the handle types beyond 2D (W103): they sample a handle from data only, with no streaming feedback.
	inline bool IsBrImageDimsOp(Op op) { return op == Op::BrImage2dArray || op == Op::BrImage3d || op == Op::BrImageCube; }

	enum class NodeDefClass : uint8_t {
		Primitive = 0, // a value node the compiler implements
		Provider,      // a geometric or application node: an external value (plan §3.3)
		Texture,       // an image node: our sampling (§4.3)
		Brlib,         // brlib: surfaces, operators, external values, the material
	};

	// The generated rows (src/MaterialNodeDefs.inc).
	struct NodeDefInputRow {
		std::string_view name;
		std::string_view type;
		std::string_view value;
		bool uniform;
		std::string_view defaultGeomprop;
		std::string_view enumValues;
	};
	struct NodeDefOutputRow {
		std::string_view name;
		std::string_view type;
	};
	struct NodeDefRow {
		std::string_view name;
		std::string_view node;
		std::string_view group;
		std::string_view library;
		NodeDefClass cls;
		uint32_t firstInput;
		uint32_t inputCount;
		uint32_t firstOutput;
		uint32_t outputCount;
		std::string_view version;
		bool isDefaultVersion;
	};

	struct NodeDefInput {
		std::string name;
		BaseType type = BaseType::Invalid;
		Value defaultValue;          // the definition's value; Value::Of(type) with zero components when it has none
		bool uniform = false;        // MaterialX uniform: no connection (language reference §1.1 rules 5 and 6)
		std::string defaultGeomprop; // "UV0", "Nworld", "Pobject", ...: unset, the input reads this geometric property
		std::vector<std::string> enumValues;
	};
	struct NodeDefOutput {
		std::string name;
		BaseType type = BaseType::Invalid;
	};

	using NodeDefId = uint32_t;

	struct NodeDef {
		std::string name; // ND_add_float
		std::string node; // add
		std::string group;
		std::string library; // stdlib, pbrlib, brlib
		NodeDefClass cls = NodeDefClass::Primitive;
		Op op = Op::Unknown;
		std::vector<NodeDefInput> inputs;
		std::vector<NodeDefOutput> outputs;
		std::string version;
		bool isDefaultVersion = false;

		// The input's index, or kInvalid.
		uint32_t InputIndex(std::string_view input) const;
		uint32_t OutputIndex(std::string_view output) const;
	};

	// Every row, parsed once (thread-safe static initialisation).
	std::span<const NodeDef> NodeDefs();
	const NodeDef& GetNodeDef(NodeDefId id);
	// By node definition name (ND_...), or kInvalid.
	NodeDefId FindNodeDef(std::string_view nodedefName);

	// MaterialX's resolution: the first definition of `node` whose outputs have the given types (a single output's type for
	// most nodes) and that has an input of the given name and type for every given input. An empty `outputTypes` matches any.
	struct InputTypeQuery {
		std::string_view name;
		BaseType type = BaseType::Invalid;
	};
	NodeDefId ResolveNodeDef(std::string_view node, std::span<const BaseType> outputTypes, std::span<const InputTypeQuery> inputs);

	// A geometric property name of MaterialX's defaultgeomprop ("UV0", "Nworld", "Pobject", "Tworld", "Bworld") as the
	// geometric node that supplies it: the node, its space (for position, normal, tangent, bitangent) and index.
	struct GeompropSource {
		Op op = Op::Unknown;
		Space space = Space::None;
		int32_t index = 0;
	};
	GeompropSource ParseDefaultGeomprop(std::string_view geomprop);

} // namespace slab::mg
