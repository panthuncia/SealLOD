#pragma once

// Library functions written in MaterialX (docs/material/Materials_Cutover.md stage 4d, §4 "Two paths for library functions").
// A brlib node definition implemented by a node graph of standard-library nodes (Plugins/Materials/libraries/brlib/brlib_ng.mtlx)
// is the source. The renderer and the preprocessor do not link MaterialX (OD14), so a build-time tool
// (Plugins/Materials/tools/MaterialsLibraryFunctions.cpp, through the MaterialX loader's LoadLibraryFunctions) writes each one as
// a table of nodes (src/MaterialLibraryFunctions.inc, checked in; the test MaterialsLibraryFunctionsCheck fails while it differs
// from the tool's output). LibraryFunction() rebuilds that body with the builder and adds it to a graph as a GraphFunction, which
// a Call node uses and the compiler inlines, as for any function. The MaterialX loader expands the same definitions in place, so
// a document and the C++ library get the same nodes.
//
// Colour spaces: MaterialX gives an image the colour space of the filename that reaches it, which for a function is the
// caller's argument. An image whose file is a filename parameter therefore takes the colour space the caller states for that
// parameter (FileColorSpace); without one it reads its data as is.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialNodeDefs.h"

namespace slab::mg::library {

	// br_object_triplanar (brlib_ng.mtlx): an image projected along the object's three axes, each plane read by the three-tap
	// stochastic read br_stochastic_image, blended by pow(|n|, 4). Inputs file, default, position (Pobject), normal (Nobject),
	// density; output color4.
	inline constexpr const char* kObjectTriplanarFunction = "ND_br_object_triplanar_color4";
	// br_object_triplanar_normal: a tangent-space normal map read the same way, each plane's texel decoded (channels, Z
	// reconstruction, sign) and turned into an object-space normal of its plane, blended, normalised and transformed to world.
	inline constexpr const char* kObjectTriplanarNormalFunction = "ND_br_object_triplanar_normal_vector3";

	struct FileColorSpace {
		std::string_view parameter; // a filename parameter of the function
		ColorSpace colorSpace = ColorSpace::Data;
	};

	// The names of the functions the table holds, in its order: brlib's, then MaterialX's stdlib definitions of values that a node
	// graph implements (ND_place2d_vector2, ND_tiledimage_color3, ND_checkerboard_color3, ...; W130), which the node table
	// (MaterialNodeDefs.h) has no row for.
	std::vector<std::string> LibraryFunctionNames();

	// A function's signature, as a node definition states one.
	struct LibraryFunctionPort {
		std::string_view name;
		BaseType type = BaseType::Invalid;
		bool uniform = false;       // an input that takes a value only
	};
	struct LibraryFunctionSignature {
		std::string_view definition;
		std::string_view node;      // the MaterialX node's name
		std::vector<LibraryFunctionPort> inputs;
		std::vector<LibraryFunctionPort> outputs;
		bool surface = false;       // an input or output is a surface
		bool images = false;        // it samples an image
	};
	// By definition name; nullptr for a definition the table does not hold.
	const LibraryFunctionSignature* FindLibraryFunction(std::string_view definition);
	// By node name, output types and stated inputs, the first definition whose outputs match and that has each input with its type
	// (ResolveNodeDef's rule); nullptr for none.
	const LibraryFunctionSignature* ResolveLibraryFunction(std::string_view node, std::span<const BaseType> outputTypes, std::span<const InputTypeQuery> inputs);

	// Adds the definition's function to `builder` (once per definition and colour spaces: a repeated call returns the same index)
	// and returns its index for Call. Throws std::invalid_argument for a definition the table does not hold.
	uint32_t LibraryFunction(MaterialGraphBuilder& builder, std::string_view definition, std::span<const FileColorSpace> colorSpaces = {});

} // namespace slab::mg::library
