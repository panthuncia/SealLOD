#pragma once

#include <memory>
#include <optional>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <DirectXMath.h>

#include <pxr/usd/usd/stage.h>

#include <BasicRenderer/Assets/ImportSettings.h>
#include <BasicRenderer/Assets/Import/RenderablePrototypeGeometry.h>
#include <BasicRenderer/Assets/ImportedAsset.h>
#include <BasicRenderer/Assets/Import/ObjectReyesAtlasCache.h>
#include "BasicRenderer/Assets/MaterialDescription.h"

class Mesh;

namespace USDLoader {
	struct ObjectReyesBakedHeightMaterialEntry {
		std::string nifPath;
		std::vector<std::string> materialTexturePaths;
	};

	using ImportSettings = br::import::ImportSettings;

	struct InMemoryStageOptions {
		std::string sourceIdentifier;
		std::string sourceDirectory;
		std::vector<std::string> textureSearchRoots;
		std::string layerIdentifierHint = "in_memory.usda";
		std::string objectReyesNifPath;
		std::string objectReyesConfigHash;
		std::vector<std::string> objectReyesTexturePaths;
		std::vector<std::string> objectReyesSurfaceSamplingTexturePaths;
		std::vector<std::string> objectReyesTriplanarProjectionTexturePaths;
		std::vector<std::string> objectReyesTripleTapStochasticTexturePaths;
		std::unordered_map<std::string, float> objectReyesDisplacementScaleOverrides;
		// Read a mesh's source geometry even when its CLod entry is cached. An importer that stores what it imported needs it: skipping
		// the read leaves out the prototype geometry, the UV set names and the vertex format, so what it stores would depend on whether
		// the entry was already there. The CLod entry itself is still reused.
		bool readCachedMeshGeometry = false;
		bool objectReyesNifMatched = false;
		bool objectReyesSurfaceSamplingEnabled = false;
		ObjectSurfaceSamplingMode objectReyesSurfaceSamplingMode = ObjectSurfaceSamplingMode::None;
		bool objectReyesSurfaceSamplingIncludeSelected = false;
		bool objectReyesSurfaceSamplingNifMatched = false;
		bool objectReyesTriplanarProjectionIncludeSelected = false;
		bool objectReyesTriplanarProjectionNifMatched = false;
		bool objectReyesTripleTapStochasticIncludeSelected = false;
		bool objectReyesTripleTapStochasticNifMatched = false;
		float objectReyesBoundaryBlendStripWidthObjectUnits = 8.0f;
		std::uint32_t objectReyesAtlasBakeResolution = 4096;
		std::uint32_t objectReyesAtlasBakePaddingTexels = 8;
		std::string objectReyesHeightAtlasStorage = "r8_unorm";
		std::vector<ObjectReyesBakedHeightMaterialEntry> objectReyesBakedHeightMaterials;
		bool isUsdPackage = false;
		bool requireCachedAssembly = false;
		// Import the stage as whole-asset assemblies where its meshes allow it. An importer whose payloads several programs write under
		// one key (NIFs: the preprocessor and the renderer) turns it off, so the payload does not depend on which of them wrote it.
		bool allowWholeAssetAssembly = true;
		// Offline preprocessing requires a durable material-bucket assembly. When
		// enabled, assembly discovery/build failures must not fall through to the
		// ordinary expanded payload, because that would report a cache build as
		// successful without publishing anything the runtime can reopen.
		bool requireWholeAssetAssembly = false;
		// A discovered assembly that fails to build normally falls back to a plain import, which skips PointInstancers.
		// That suits a running game. A tool writing a cache must report it instead, because the result is incomplete.
		bool failIfAssemblyBuildFails = false;
		// Give the voxel builder the drawn texels of alpha tested materials (Assets/Import/AlphaCoverage.h).
		bool voxelsFollowAlphaTest = false;
	};

	using RenderablePartPayload = br::import::RenderablePartPayload;
	using ImportedAssetPayload = br::import::ImportedAssetPayload;

	struct ImportTimingStats {
		std::uint64_t layerImportMs = 0;
		std::uint64_t stageOpenMs = 0;
		std::uint64_t meshPreprocessMs = 0;
		std::uint64_t payloadParseMs = 0;
	};

	struct CachedAssemblyTextureStats {
		std::uint32_t referenced = 0;
		std::uint32_t built = 0;
	};

	// Writes the processed cache entry of every texture a published material assembly names, on the calling
	// thread with no GPU, so a cache built offline needs no texture work at load. Empty when the asset
	// published no assembly. Throws if a texture cannot be conditioned.
	std::optional<CachedAssemblyTextureStats> ConditionCachedAssemblyTexturesOnCpu(const InMemoryStageOptions& options);

	std::optional<ImportedAssetPayload> LoadImportedAssetFromFile(
		const std::string& filePath,
		const InMemoryStageOptions& options,
		const ImportSettings& settings = {},
		ImportTimingStats* timingStats = nullptr);
	std::optional<ImportedAssetPayload> LoadImportedAssetFromStage(
		const pxr::UsdStageRefPtr& stage,
		const InMemoryStageOptions& options,
		const ImportSettings& settings = {},
		ImportTimingStats* timingStats = nullptr);
	std::optional<ImportedAssetPayload> LoadImportedAssetFromUsdBytes(
		const std::string& usdText,
		const InMemoryStageOptions& options,
		const ImportSettings& settings = {},
		ImportTimingStats* timingStats = nullptr);
}
