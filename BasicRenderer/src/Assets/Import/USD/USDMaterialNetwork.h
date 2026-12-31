#pragma once

// USD materials through the library (docs/material/Materials_Overhaul_Plan.md §11.5 OP9.6): the importer's reader of a UsdShade
// network into the material graph source (MaterialGraphSource, Material.h) its program is built from.
//
// What a material's surface becomes, in order:
//   - The surface output is the `mtlx` render context's (outputs:mtlx:surface, the UsdMtlx form) when it has one, else the
//     universal one.
//   - A surface shader whose implementation is a MaterialX document (info:implementationSource = sourceAsset,
//     info:mtlx:sourceAsset, and the material's name as info:mtlx:sourceAsset:subIdentifier) is a Document source: the materials
//     module's loader reads that document when the program is built (ORGMaterialsMtlx, owner Q1).
//   - A surface shader whose id is a standard surface shader's MaterialX definition (ND_open_pbr_surface_surfaceshader,
//     ND_gltf_pbr_surfaceshader, ND_UsdPreviewSurface_surfaceshader) or UsdPreviewSurface is a Network source: the shader and
//     every node upstream of it, as org::materials::graph::ProceduralGraph nodes, which org::materials::graph::BuildSurfaceNetwork walks through the node
//     table. A node whose id is a MaterialX definition (ND_*) is that node, its inputs the network's (a connection, an interface
//     input's value, or a value; a file input's colour space is its attribute's colorSpace, and a colour value is
//     converted from it). UsdPreviewSurface's own nodes are written as MaterialX's definitions implement them
//     (bxdf/usd_preview_surface.mtlx): UsdUVTexture is an image (its wrap modes, fallback, scale and bias) whose outputs are extracted
//     per channel; UsdPrimvarReader_* is a geompropvalue;
//     UsdTransform2d is scale, rotate2d and offset (MaterialX's IMP_UsdTransform2d), conjugated by the importer's flip of v.
//   - A displacement is not one of the network's nodes: a height texture with a scale and a bias (ReadMaterialNetworkDisplacement)
//     goes to the row's height map and range, which object Reyes bakes to its atlas, and the program reads the atlas. On a
//     mesh without an atlas the material is made from the row's description, with its parallax (GraphSourceRendersFromRow).
//   - Anything else keeps the description path (ParseMaterialGraph): another shader id, a node the reader does not map, a
//     network the walker refuses (CheckSurfaceNetwork), any other displacement (a constant, another channel, a node other than
//     UsdUVTexture), and every material that carries BRNifly's metadata (SARP's content: its
//     descriptions carry Skyrim's shader flags, decals, parallax and object Reyes, which no library function states; W139).

#include <optional>
#include <string>
#include <vector>

#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/shader.h>

#include "Assets/Import/AlphaCoverage.h"
#include "Assets/Import/ImageHeader.h"

#include <BasicRenderer/Assets/Material.h>

namespace USDLoader {

	// The material's network or document source (kind Network or Document; `row` and `textures` are left for the importer), or
	// nullopt when it keeps the description path, with the reason in `why` (empty for a material that never had a network to read,
	// such as an unknown shader id).
	std::optional<MaterialGraphSource> ReadMaterialNetwork(const pxr::UsdShadeMaterial& material, std::string* why = nullptr);

	// A network's displacement: scale * h + bias, h the red channel of a UsdUVTexture's file, the texture's own scale and bias
	// (times ND_displacement_float's scale) included. It is what the universal displacement output connects to (the texture, an
	// ND_displacement_float over it, or the UsdPreviewSurface, whose displacement input states it), else that input. nullopt with
	// an empty `why`: the material has none; with a reason: one that is not such a texture.
	struct MaterialNetworkDisplacement {
		std::string file;
		bool srgb = false;
		float scale = 1.0f; // above 0
		float bias = 0.0f;
	};
	std::optional<MaterialNetworkDisplacement> ReadMaterialNetworkDisplacement(const pxr::UsdShadeMaterial& material, std::string* why = nullptr);
	// Sets the row description's displacement range. Its height map and its parallax scale (heightMapScale) are
	// ReadUsdDisplacement's (USDMaterialShaders.h).
	void ApplyMaterialNetworkDisplacement(const MaterialNetworkDisplacement& displacement, MaterialDescription& row);

	// The images a network reads: each image node's `file` value, in node order, once each, and whether the node reads it as sRGB
	// Rec.709 (a colour tagged srgb_texture): the importer then loads it as an sRGB texture. The program decodes any other space.
	struct MaterialNetworkImage {
		std::string file;
		bool srgb = false;
		bool redOnly = false; // every read takes the red channel alone
		// The alpha a cut-out is tested against (AlphaCoverageReference, Assets/Texture.h), when ReadMaterialNetworkCutOut says that the
		// surface tests this image's alpha; 0 otherwise.
		std::uint8_t alphaCoverageReference = 0;
	};
	std::vector<MaterialNetworkImage> MaterialNetworkImages(const org::materials::graph::ProceduralGraph& network);

	// What an alpha tested network tests: a UsdPreviewSurface's opacity under its opacityThreshold, or a glTF PBR surface's alpha when its
	// mode is mask. Nothing for a surface that is not tested, or whose opacity is the same everywhere. The opacity is followed through
	// channels, products, sums and inversions with constants to one image, and that image's coordinates through offsets, scales and
	// rotations to one of the mesh's sets (BindNetworkUvSets).
	struct MaterialNetworkCutOut {
		std::string unread; // what of the network could not be followed; then `file` may still say which image is tested
		std::size_t node = 0; // the image's
		std::string file;
		std::uint8_t reference = 0; // br::import::CutOutTexture's, as the rest. 0: every texel passes, or none
		std::uint8_t channel = 3;
		bool drawnBelow = false;
		br::import::AlphaCoverage lookup;
	};
	std::optional<MaterialNetworkCutOut> ReadMaterialNetworkCutOut(const org::materials::graph::ProceduralGraph& network);

	// The geometric property names a network reads (geompropvalue's geomprop): the mesh's sets of those names are its streams.
	std::vector<std::string> MaterialNetworkStreams(const org::materials::graph::ProceduralGraph& network);

	// A two-component primvar read of one of the mesh's texture coordinate sets (`uvSetNames`, in set order: "st" and those the
	// description names) becomes that set's texcoord: texture sets are not named streams. The rest stay geompropvalue streams.
	void BindNetworkUvSets(org::materials::graph::ProceduralGraph& network, const std::vector<std::string>& uvSetNames);

	// UsdUVTexture's sourceColorSpace as UsdPreviewSurface states it: sRGB, raw, or auto: the file's own colour
	// space, else sRGB for an 8-bit image of three or four channels, raw otherwise (an unreadable file: its rgb output).
	// The header of the image a texture's logical path resolves to (a file, or bytes inside a package); cached per resolved path.
	std::optional<br::import::ImageHeaderInfo> ReadUsdImageHeader(const std::string& logicalPath, const pxr::UsdStageRefPtr& stage);
	// The file an asset-valued input names: the path USD resolved it to, against the layer that authored it (a relative path means
	// another file in another layer; inside a usdz it is package.usdz[file]), or the authored text where it resolves to nothing (the
	// loader's texture search roots may know it). Every cache that names a texture by its path takes this one.
	std::string UsdAssetFile(const pxr::SdfAssetPath& asset);
	bool UsdTextureReadsSrgb(const pxr::UsdShadeShader& uvTexture, const std::string& logicalPath, const pxr::UsdStageRefPtr& stage);

} // namespace USDLoader
