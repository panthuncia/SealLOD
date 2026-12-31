#pragma once

// A scene as a CLod cache holds it: everything the renderer needs to place a scene whose geometry is all in the cache,
// without opening the source. CLodCacheTool writes it into the scene manifest's "scene" section (SceneManifest.h);
// br::import::LoadImportedAsset loads a manifest that has one from the cache alone, reading only the files the scene's
// textures stream from.
//
// It is the importer's own intermediate form, not a copy of its output: the glTF importer describes a file into it and
// builds its renderables from it whether or not the description came from a cache, so a cached scene's materials and
// texture requests (and their cache keys) are the ones a live import makes.
//
// Paths are relative to the source scene's directory, so the cache and the source each move freely as long as the
// files the source references stay beside it.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <DirectXMath.h>

#include <ORGMaterials/Graph/MaterialLibrary.h>
#include <nlohmann/json_fwd.hpp>

#include "BasicRenderer/Assets/MaterialDescription.h"
#include <BasicRenderer/Assets/TextureTypes.h>

namespace br::import
{
	// Where an image's encoded bytes are.
	struct SceneCacheImage
	{
		enum class Kind : std::uint8_t {
			File,      // a file of its own (a glTF image URI)
			FileRange, // a range of a file (a .glb or .bin bufferView)
			Embedded,  // in memory (a data URI or an inline buffer): only a live import can read it
		};
		Kind kind = Kind::File;
		// File / FileRange: the file, relative to the source's directory, in generic form and UTF-8; empty is the source itself.
		std::string file;
		std::uint64_t offset = 0;
		std::uint64_t length = 0;
		// FileRange: the glTF bufferView and mime type, which name the image's texture identity.
		std::uint32_t bufferView = 0;
		std::string mimeType;
		// The bytes are KTX2, so they stream through the KTX2 provider (decided by the bytes, not the mime type).
		bool ktx2 = false;
		// The glTF image index (Embedded images are read through it).
		std::uint32_t sourceImage = 0;
	};

	// A material texture: an image, its sampler, and how the material uses it.
	struct SceneCacheTexture
	{
		std::uint32_t image = 0;
		// glTF sampler values (defaults when the texture names none).
		int wrapS = 10497;
		int wrapT = 10497;
		int minFilter = 9987;
		int magFilter = 9729;
		bool preferSRGB = false;
		TextureSemantic semantic = TextureSemantic::Unknown;
		bool preservePackedChannels = false;
		NormalMapConvention normalConvention = NormalMapConvention::DirectX;
		std::uint8_t alphaCoverageReference = 0; // TextureProcessingSettings::alphaCoverageReference
	};

	// The version of the materials a scene section holds. A section of another version loads from its source instead
	// (SceneCacheFromJson marks it not cacheable), so an importer that reads more of a material never serves a cache made
	// without it. 2: OpenPBR descriptions, the coat/fuzz slots and the glTF KHR_materials_* lowering (Slab_Implementation_Plan.md
	// P5.2). 3: glints as slab glint parameters (MaterialGlint, P5b.2). 4: registered closure kinds (MaterialExtensionKind,
	// P5b.5). 5: the material's source, the library's glTF arguments (Materials_Overhaul_Plan.md OP9.5), not a description.
	// 6: KHR_materials_iridescence and KHR_materials_anisotropy in those arguments (OP9.5b). 7: KHR_texture_procedurals (OP9.5c):
	// the material's procedural graphs, and the slots that read them. 8: a KHR_texture_transform per slot (CS2), not one
	// per material. 9: a procedural graph's image files as scene texture keys, with their colour spaces (CS3). 10:
	// KHR_materials_diffuse_transmission in those arguments (OP10.5). 11: ORG_materials_subsurface in those arguments (OP10.6).
	// 12: KHR_materials_transmission's texture, KHR_materials_volume's thickness and KHR_materials_dispersion in them (OP10.9).
	// 13: a cut-out's base colour texture states the alpha it is tested against (SceneCacheTexture::alphaCoverageReference).
	// 14: KHR_materials_ior's 0 as an infinite index (kGltfInfiniteIor), not 1; image files as decoded paths, not URIs.
	// 15: KHR_materials_volume's thicknessTexture. 16: what an alpha masked material lets through of its voxels, in the names of its
	// primitives' CLod entries.
	inline constexpr std::uint32_t kSceneCacheMaterialVersion = 16;

	struct SceneCacheMaterial
	{
		// The source's material index (the shared material cache's key).
		std::uint32_t sourceMaterial = 0;
		// The material as glTF states it (org::materials::graph::library::BuildGltfMaterial's arguments). Each present texture slot's file is
		// "#<index>", an index into SceneCacheDescription::textures; the realizer binds the requested texture under that key
		// (MaterialGraphSource).
		org::materials::graph::library::GltfMaterialArguments source;
	};

	// A scene texture's key in a material's texture slot, and the index a key names (-1 for a key that names none).
	inline std::string SceneCacheTextureKey(std::uint32_t index) { return "#" + std::to_string(index); }
	inline std::int64_t SceneCacheTextureIndex(const std::string& key)
	{
		if (key.size() < 2 || key.size() > 11 || key[0] != '#') return -1;
		std::int64_t index = 0;
		for (size_t i = 1; i < key.size(); ++i) {
			if (key[i] < '0' || key[i] > '9') return -1;
			index = index * 10 + (key[i] - '0');
		}
		return index;
	}

	// One primitive's CLod cache entry and the vertex format its mesh is made with.
	struct SceneCachePrimitive
	{
		std::uint32_t mesh = 0;
		std::uint32_t primitive = 0;
		std::string primPath;
		bool doubleSidedVoxelSourceNormals = false;
		std::uint32_t vertexFlags = 0;
		std::uint32_t vertexSize = 0;
		std::uint32_t skinningVertexSize = 0;
		std::uint32_t uvSetCount = 0;
		// The sets' names when one is not TEXCOORD_n (named attribute sets, OP8.3); empty otherwise.
		std::vector<std::string> uvSetNames;
		// Index into SceneCacheDescription::materials; -1 is the default material.
		std::int32_t material = -1;
		// Stage 6: MeshCacheIdentity::appearanceHash, set only by builds that weigh texture damage by colour (written only then).
		std::uint64_t clodAppearanceHash = 0;
	};

	// A placed mesh: a node of the source.
	struct SceneCachePart
	{
		std::string name;
		DirectX::XMFLOAT4X4 localMatrix{};
		// Empty: one placement at localMatrix. Otherwise each placement, localMatrix already applied.
		std::vector<DirectX::XMFLOAT4X4> instanceMatrices;
		// Indices into SceneCacheDescription::primitives, in the mesh's primitive order.
		std::vector<std::uint32_t> primitives;
	};

	struct SceneCacheDescription
	{
		std::string sourceIdentifier;
		std::vector<SceneCacheImage> images;
		std::vector<SceneCacheTexture> textures;
		std::vector<SceneCacheMaterial> materials;
		std::vector<SceneCachePrimitive> primitives;
		std::vector<SceneCachePart> parts;
		// Why the scene cannot load from the cache alone (embedded images, skins), or empty when it can.
		std::string notCacheableReason;
	};

	// The manifest's "scene" section. Materials are their glTF arguments, each texture slot naming a scene texture by key
	// (SceneCacheTextureKey).
	[[nodiscard]] nlohmann::json SceneCacheToJson(const SceneCacheDescription& scene);
	// Throws std::runtime_error naming what is wrong.
	[[nodiscard]] SceneCacheDescription SceneCacheFromJson(const nlohmann::json& section);

	// One graph of KHR_texture_procedurals' "procedurals" array (Materials_Overhaul_Plan.md OP9.5c), as glTF's JSON states it
	// (inputs and outputs as objects keyed by name, nodes an array, connections by node index, values as arrays, a scalar's also
	// bare), and back: the importer reads a file's graphs with it, the scene cache stores a material's in the same form.
	// Throws std::runtime_error naming what is wrong.
	[[nodiscard]] org::materials::graph::ProceduralGraph ReadGltfProcedural(const nlohmann::json& graph);
	[[nodiscard]] nlohmann::json WriteGltfProcedural(const org::materials::graph::ProceduralGraph& graph);
}
