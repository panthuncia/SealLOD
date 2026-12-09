#pragma once

// The MaterialX node functions imported by MaterialsNodeImport (Plugins/Materials/tools/MaterialsNodeImport.py; plan §4.3,
// OD17; Materials_Language_Primitives.md "MaterialsNodeImport"): one row per primitive node definition implemented by a
// genglsl function file, with the HLSL function in shaders/include/mxStdlib.hlsli and its parameters. The rows are generated
// into src/MaterialNodeImport.inc; MaterialsNodeImportCheck fails while they differ from the tool's output.
//
// A function takes the node definition's inputs in order, then its outputs as out parameters. An input whose screen
// gradients the body needs (texcoord of splitlr and splittb, through mx_aastep) is followed by two gradient parameters, its
// derivatives along the footprint's X and Y axes (Materials_Language_Reference.md §3.7). Generated code calls the
// function by name; the f64 reference and the WARP test call it by row index through EvaluateImported (the C++ twin, the
// same source compiled as C++) and mx_stdlib_dispatch (HLSL, shaders/include/mxStdlibDispatch.hlsli).

#include <cstdint>
#include <span>
#include <string_view>

namespace slab::mg {

	// A parameter's type as the function declares it (colour and vector types are both floatN).
	enum class ImportedType : uint8_t { Float, Integer, Boolean, Vector2, Vector3, Vector4, Matrix33, Matrix44 };
	// Input: a node definition input. GradientX, GradientY: the screen gradient of the input before it. Output: a node
	// definition output (an out parameter).
	enum class ImportedRole : uint8_t { Input, GradientX, GradientY, Output };

	struct ImportedParam {
		std::string_view port; // the node definition's input or output name (for gradients, the differentiated input's)
		std::string_view name; // the function's parameter name
		ImportedType type;
		ImportedRole role;
	};

	struct ImportedFunction {
		std::string_view nodedef;  // ND_noise2d_float
		std::string_view node;     // noise2d
		std::string_view function; // mx_noise2d_float, in mxStdlib.hlsli
		std::string_view file;     // the genglsl source, relative to MaterialX's libraries/
		uint32_t firstParam;
		uint32_t paramCount;
		uint32_t inWords;  // 32-bit words of the inputs and gradients, packed as EvaluateImported takes them
		uint32_t outWords; // of the outputs
		bool referenceF64; // the f64 reference evaluates this node by a rule of its own (smoothstep, creatematrix, transformmatrix)
	};

	// Words per value: floats are their bits, integers two's complement, booleans 0 or 1, matrices row by row.
	uint32_t ImportedTypeWords(ImportedType type);

	std::span<const ImportedFunction> ImportedFunctions();
	std::span<const ImportedParam> ImportedParams(const ImportedFunction& function);
	// By node definition name, or nullptr when the definition is not implemented by an imported function.
	const ImportedFunction* FindImportedFunction(std::string_view nodedef);
	uint32_t ImportedFunctionIndex(const ImportedFunction& function);
	// The most words any function takes and returns.
	uint32_t ImportedMaxInWords();
	uint32_t ImportedMaxOutWords();

	// Calls the C++ twin of row `index` (float32, the same source as the HLSL): `in` holds inWords words, `out` receives
	// outWords. False when the index is out of range or a span is too short.
	bool EvaluateImported(uint32_t index, std::span<const uint32_t> in, std::span<uint32_t> out);

} // namespace slab::mg
