#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace br::import { struct ImportProfile; }
namespace br::textures { struct TextureSource; }

namespace USDLoader {

struct ImportSettings {
	bool enableDoubleSidedNameHeuristic = true;
	bool loadMaterialTextures = true;
	// BRNifly exposes Skyrim NIF skin metadata without authoring a UsdSkelSkeleton.
	// TREE imports opt into synthesizing that metadata into a procedural-wind
	// skeleton; ordinary uses of the same NIF remain static.
	bool enableNifTreeProceduralWind = false;
	std::uint32_t nifTessellationFactor = 1;
	std::vector<std::string> additionalTextureSearchRoots;
	// Optional VFS/archive resolver used by headless importers. The returned
	// path must name a materialized filesystem file for the duration of the
	// import. Loose-file and ordinary USD resolution remain the first choice.
	std::function<std::optional<std::string>(std::string_view)> resolveResourcePath;
	// Opens a texture that the import reads itself (an alpha tested material's, for its voxels) where the host keeps it, by the path the
	// material names; null when it has none. Unset: the search roots, then resolveResourcePath. NIF only, for now. Every process that
	// shares the cache must open the same texture for the same path, as the name of a mesh's entry states what was read.
	std::function<std::shared_ptr<const br::textures::TextureSource>(std::string_view)> openTexture;
	// Offline-only. Allows construction of the temporary geometry/material
	// recipe used to publish Reyes height-atlas variants.
	bool prepareObjectReyesAtlasRecipes = false;
	// Source vertices and indices of each part, kept for CPU-side consumers. Rendering
	// uses the CLod data, so an import nothing inspects can leave them out. Cached NIFs
	// only: a fresh import has to build this data to cache it.
	bool loadPrototypeGeometry = true;
	// Which copy of the source file this is, as the host's file lookup tells it without reading the file (an archive entry's
	// place, or a loose file's size and write time). NIF only, for now: a cached payload made from another copy is not used. Every
	// process that shares the cache must state the same version for the same file. Empty: an import measures the file it is given,
	// and a cache lookup, which has no file, takes the newest payload of the path.
	std::string sourceVersion;
	// What the scene's files do not say about themselves (br/Assets/Import/ImportProfile.h). glTF only, for now.
	std::shared_ptr<const br::import::ImportProfile> profile;
	// The source's CLod cache identity a scene cache was built from. A different one means the scene changed since, and
	// its primitives would all be rebuilt at load: the importer says so.
	std::string expectedSourceIdentifier;
};

} // namespace USDLoader

namespace br::import {
using ImportSettings = USDLoader::ImportSettings;
} // namespace br::import
