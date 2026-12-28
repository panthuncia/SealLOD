#pragma once

#include <cstdint>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <filesystem>
#include <string>
#include <vector>

#include <BasicRenderer/Assets/ImportSettings.h>
#include <BasicRenderer/Assets/ImportedAsset.h>
#include <BasicRenderer/Assets/MaterialDescription.h>

class Material;

namespace NifLoader {

struct LoadTimingStats {
	bool cacheHit = false;
	bool payloadCacheHit = false;
	bool assetCacheWritten = false;
	std::uint64_t cacheProbeMs = 0;
	std::uint64_t brniflyMs = 0;
	std::uint64_t brniflyDescribeMs = 0;
	std::uint64_t brniflyConvertMs = 0;
	std::uint64_t brniflyClientPersistentStartMs = 0;
	std::uint64_t brniflyClientWriteRequestMs = 0;
	std::uint64_t brniflyClientWaitResponseMs = 0;
	std::uint64_t brniflyClientWaitFirstByteMs = 0;
	std::uint64_t brniflyClientWaitMoreResponseMs = 0;
	std::uint64_t brniflyClientReadResponseMs = 0;
	std::uint64_t brniflyClientResponseBytes = 0;
	std::uint64_t brniflyClientResponseChunks = 0;
	std::uint64_t brniflyClientSharedMemoryReadMs = 0;
	std::uint64_t brniflyClientParseJsonMs = 0;
	std::uint64_t brniflyChildLoadNiflyApiMs = 0;
	std::uint64_t brniflyChildNiflyLoadMs = 0;
	std::uint64_t brniflyChildGetGameNameMs = 0;
	std::uint64_t brniflyChildReadNodesMs = 0;
	std::uint64_t brniflyChildReadShapesMs = 0;
	std::uint64_t brniflyChildReadExtraDataMs = 0;
	std::uint64_t brniflyChildDestroyNifMs = 0;
	std::uint64_t brniflyChildConvertShapesToUsdMs = 0;
	std::uint64_t brniflyChildUsdExportToStringMs = 0;
	std::uint64_t brniflyChildHashAndResponseMs = 0;
	std::uint64_t brniflyChildSharedMemoryCreateMs = 0;
	std::uint64_t brniflyChildJsonDumpMs = 0;
	std::uint64_t assetWriteMs = 0;
	std::uint64_t usdLoadMs = 0;
	std::uint64_t usdOpenMs = 0;
	std::uint64_t usdExtractMs = 0;
	std::uint64_t meshBuildMs = 0;
	std::filesystem::path cachePath;
	std::string sourceIdentifier;
	std::string contentHash;
	std::string importFailureReason;
};

struct PreprocessResult {
	struct MaterialMetadata {
		MaterialDescription description;
		std::string partName;
		std::uint32_t skinnedShapeIndex = static_cast<std::uint32_t>(-1);
	};

	bool success = false;
	bool skipped = false;
	bool cacheHit = false;
	bool payloadCacheHit = false;
	bool assetCacheWritten = false;
	std::filesystem::path assetCachePath;
	std::string sourceIdentifier;
	std::string contentHash;
	std::string failureReason;
	std::uint64_t submeshes = 0;
	std::uint64_t clodCacheHits = 0;
	std::uint64_t clodCacheMisses = 0;
	std::uint64_t clodBuildMs = 0;
	std::uint64_t clodSaveMs = 0;
	std::uint64_t clodReloadMs = 0;
	std::vector<MaterialMetadata> materials;
};

std::optional<br::import::ImportedAssetPayload> TryLoadCachedImportedAsset(std::string cacheKey, const br::import::ImportSettings& settings = {}, LoadTimingStats* stats = nullptr);
std::optional<br::import::ImportedAssetPayload> LoadImportedAssetWithCacheKey(std::string filePath, std::string cacheKey, const br::import::ImportSettings& settings = {}, LoadTimingStats* stats = nullptr);
// Remember cached payloads' texture path resolutions for the rest of the process. For tools whose file tree does
// not change while they run (the offline preprocessor); off by default.
void SetMemoizeCachedTexturePaths(bool enabled);
// Keep every payload cache file this process opens mapped, so a later load of the same payload reads memory instead of
// reopening the file (the offline preprocessor's stages load the same payloads). A write drops the rewritten file's
// view; disabling releases them all. Off by default.
void SetRetainCachedPayloadFiles(bool enabled);
// The NIF converter's fingerprint (kNifConverterFingerprint): a payload another converter wrote is rebuilt, so a tool that relies on
// earlier payloads' contents records it.
std::uint64_t ConverterFingerprint();
PreprocessResult PreprocessNifWithCacheKey(std::string filePath, std::string cacheKey, const br::import::ImportSettings& settings = {}, LoadTimingStats* stats = nullptr);
bool FinalizeObjectReyesPayloadCache(
	const std::filesystem::path& cachePath,
	std::string cacheKey,
	std::string contentHash,
	std::uint64_t clodAssetSettingsHash,
	std::string* failureReason = nullptr,
	std::string stagingContentHash = {});

// A NIF material in the bytes a payload stores it in, for a merged mesh's palette (org::clod::CLodCache::SaveMaterial): its owner then has the
// material without the payload it came from. Decoding gives null for bytes of another payload version or damaged ones. textureSearchRoots:
// the folders its texture paths are relative to, for decoding with loadTextures. None when the paths are the host's own, which then loads
// the textures (SARP: game paths, resolved in its archives and mods).
std::vector<std::byte> EncodeMaterial(const Material& material, const std::vector<std::string>& textureSearchRoots = {});
std::shared_ptr<Material> DecodeMaterial(std::span<const std::byte> bytes, bool loadTextures);

} // namespace NifLoader
