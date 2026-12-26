// Importing a USD file by path: the assembly's cached material manifest (USDMaterialCache.h), the stage opened from the file, and
// the preprocess entry points. A converted NIF enters through LoadImportedAssetFromUsdBytes (USDStageEntryPoints.cpp) and runs none
// of this, so only the USD converter's fingerprint covers this file.
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <spdlog/spdlog.h>
#include <tracy/Tracy.hpp>

#include <pxr/usd/usd/stage.h>

#include <BasicRenderer/Assets/DefaultCLodSettings.h>
#include <BasicRenderer/Assets/Import/CLodCacheLoader.h>
#include <BasicRenderer/Assets/Import/USDMaterialCache.h>
#include <BasicRenderer/Assets/TexturePipeline.h>
#include <BasicRenderer/Assets/USD/USDLoader.h>
#include <BasicRenderer/Assets/USD/USDPreprocess.h>
#include <BasicRenderer/StaticImport/ImportedAssetLibrary.h>
#include "Assets/Import/USD/USDAssetAssembly.h"
#include "Assets/Import/USD/USDGeometryConversion.h"
#include "Assets/Import/USD/USDImportState.h"
#include "Assets/Import/USD/USDMaterialConversion.h"
#include "Assets/Import/USD/USDMaterialShaders.h"
#include "Assets/Import/USD/USDStageHelpers.h"
#include "Assets/Textures/Processing/TextureProcessingManager.h"
#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Scene/Animation/Skeleton.h"

namespace USDLoader {
	using namespace pxr;
	std::uint64_t ElapsedMs(std::chrono::steady_clock::time_point begin);

	namespace {
		// A cached entry's Community Shaders PBR record onto its description before its textures load (OP11.5b): the manifest keeps
		// it in the source's argument block, and LoadSourcePathTextures loads the record's packed maps with every channel kept.
		void RestoreSkyrimPbr(USDMaterialCache::AssemblyMaterialEntry& entry) {
			if (entry.source && entry.source->skyrim.pbr.Present() && !entry.material.skyrimPbr) {
				entry.material.skyrimPbr = std::make_shared<const org::materials::skyrim::CommunityShadersPbrInputs>(entry.source->skyrim.pbr);
			}
		}
	}

	std::optional<CachedAssemblyTextureStats> ConditionCachedAssemblyTexturesOnCpu(const InMemoryStageOptions& options) {
		ZoneScopedN("USDLoader::ConditionCachedAssemblyTexturesOnCpu");
		auto manifest = USDMaterialCache::LoadAssemblyMaterialManifest(options.sourceIdentifier);
		if (!manifest || manifest->empty()) return std::nullopt;

		loadingCache.textureSearchRoots = options.textureSearchRoots;
		if (!options.sourceDirectory.empty() &&
			std::find(loadingCache.textureSearchRoots.begin(), loadingCache.textureSearchRoots.end(), options.sourceDirectory) == loadingCache.textureSearchRoots.end()) {
			loadingCache.textureSearchRoots.push_back(options.sourceDirectory);
		}
		std::vector<std::shared_ptr<TextureAsset>> textures;
		std::unordered_set<std::string> seen;
		for (auto& entry : *manifest) {
			MaterialDescription& material = entry.material;
			RestoreSkyrimPbr(entry);
			LoadPackedOpacityTexture(material, {}, true);
			LoadSourcePathTextures(material, {}, true, entry.source && entry.source->kind == MaterialGraphSourceKind::Skyrim);
			for (const TextureAndConstant* binding : {
				&material.baseColor, &material.metallic, &material.roughness, &material.emissive, &material.opacity, &material.aoMap,
				&material.heightMap, &material.normal, &material.openPBRTextures.coatColor, &material.openPBRTextures.coatWeight,
				&material.openPBRTextures.coatRoughness, &material.openPBRTextures.fuzzColor, &material.openPBRTextures.fuzzWeight,
				&material.openPBRTextures.fuzzRoughness, &material.skyrimTextures.softLight, &material.skyrimTextures.environmentMask,
				&material.skyrimTextures.innerLayer, &material.skyrimTextures.backlight }) {
				if (binding->texture && seen.insert(binding->texture->PipelineCacheKey()).second) textures.push_back(binding->texture);
			}
			for (const auto& additional : material.additionalTextures) {
				const auto& texture = additional.binding.texture;
				if (texture && seen.insert(texture->PipelineCacheKey()).second) textures.push_back(texture);
			}
			if (entry.source) {
				MaterialGraphSource source = *entry.source;
				LoadMaterialGraphSourceTextures(source, {}, true);
				for (const auto& [file, texture] : source.textures) {
					if (texture && seen.insert(texture->PipelineCacheKey()).second) textures.push_back(texture);
				}
			}
		}
		loadingCache.Clear();

		CachedAssemblyTextureStats stats;
		stats.referenced = static_cast<std::uint32_t>(textures.size());
		for (const auto& texture : textures) {
			if (br::textures::ConditionTextureOnCpu(texture) == br::textures::TextureConditionResult::Built) ++stats.built;
		}
		return stats;
	}

	bool PreprocessImportUsdFile(const std::string& file, std::string& error, std::vector<std::shared_ptr<Material>>* materials) {
		// As CLodCacheTool imports a USD file: the runtime's key, options spelled as the runtime spells them.
		const std::string runtimeKey = br::staticimport::ImportedAssetLibrary::MakeAssetKey(file);
		InMemoryStageOptions options{};
		options.sourceIdentifier = runtimeKey;
		options.sourceDirectory = std::filesystem::path(runtimeKey).parent_path().string();
		options.layerIdentifierHint = std::filesystem::path(file).filename().string();
		std::string extension = std::filesystem::path(file).extension().string();
		std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		options.isUsdPackage = extension == ".usdz";
		try {
			if (const auto payload = LoadImportedAssetFromFile(runtimeKey, options, ImportSettings{})) {
				if (materials) {
					std::unordered_set<const Material*> seen;
					const auto collect = [&](const std::vector<std::shared_ptr<Mesh>>& meshes) {
						for (const auto& mesh : meshes) {
							if (mesh && mesh->material && seen.insert(mesh->material.get()).second) materials->push_back(mesh->material);
						}
					};
					collect(payload->meshes);
					for (const auto& part : payload->parts) collect(part.meshes);
				}
				return true;
			}
			error = "the import returned nothing";
		} catch (const std::exception& e) {
			error = e.what();
		}
		return false;
	}

	std::optional<ImportedAssetPayload> LoadImportedAssetFromFile(
		const std::string& filePath,
		const InMemoryStageOptions& options,
		const ImportSettings& importSettings,
		ImportTimingStats* timingStats) {
		ZoneScopedN("USDLoader::LoadImportedAssetFromFile");
		ZoneText(filePath.data(), filePath.size());

		std::string canonicalFileKey = std::filesystem::absolute(filePath).lexically_normal().generic_string();
		std::transform(canonicalFileKey.begin(), canonicalFileKey.end(), canonicalFileKey.begin(),
			[](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
		static std::mutex fileLoadMutexTableGuard;
		static std::unordered_map<std::string, std::unique_ptr<std::mutex>> fileLoadMutexTable;
		std::mutex* fileLoadMutex = nullptr;
		{
			std::lock_guard tableLock(fileLoadMutexTableGuard);
			auto& entry = fileLoadMutexTable[canonicalFileKey];
			if (!entry) {
				entry = std::make_unique<std::mutex>();
			}
			fileLoadMutex = entry.get();
		}
		std::lock_guard fileLoadLock(*fileLoadMutex);

		auto tryLoadCachedMaterialAssembly = [&]() -> std::optional<ImportedAssetPayload> {
			auto manifest = USDMaterialCache::LoadAssemblyMaterialManifest(options.sourceIdentifier);
			if (!manifest || manifest->empty()) return std::nullopt;

			loadingCache.textureSearchRoots = options.textureSearchRoots;
			loadingCache.resolveResourcePath = importSettings.resolveResourcePath;
			if (!options.sourceDirectory.empty() &&
				std::find(loadingCache.textureSearchRoots.begin(), loadingCache.textureSearchRoots.end(), options.sourceDirectory) == loadingCache.textureSearchRoots.end()) {
				loadingCache.textureSearchRoots.push_back(options.sourceDirectory);
			}
			ImportedAssetPayload payload;
			RenderablePartPayload part;
			part.localMatrix = DirectX::XMMatrixIdentity();
			part.name = "__CachedMaterialCLodAssembly";
			for (auto& entry : *manifest) {
				auto prebuilt = org::clod::CLodCacheLoader::TryLoadPrebuilt(entry.identity);
				if (!prebuilt || prebuilt->assemblyInstances.empty()) {
					loadingCache.Clear();
					spdlog::warn("USD cached material assembly is incomplete for source '{}' material '{}'.", options.sourceIdentifier, entry.material.name);
					return std::nullopt;
				}
				RestoreSkyrimPbr(entry);
				LoadPackedOpacityTexture(entry.material, {}, importSettings.loadMaterialTextures);
				LoadSourcePathTextures(entry.material, {}, importSettings.loadMaterialTextures,
					entry.source && entry.source->kind == MaterialGraphSourceKind::Skyrim);
				std::shared_ptr<Material> material;
				if (entry.source) {
					// A network or document (OP9.6): the stored source, its sides with it, its row the stored description.
					MaterialGraphSource source = *entry.source;
					LoadMaterialGraphSourceTextures(source, {}, importSettings.loadMaterialTextures);
					source.row = std::make_shared<const MaterialDescription>(entry.material);
					material = Material::CreateFromGraphSource(source, MaterialSourceFamily::Usd);
				} else {
					material = Material::CreateShared(entry.material, MaterialSourceFamily::Usd);
				}
				const auto cachedJointCount = prebuilt->assemblySkeletonArtifact.jointCount;
				auto mesh = BuildMeshFromAssetAssemblyPrebuilt(std::move(prebuilt), material);
				if (!mesh) {
					loadingCache.Clear();
					return std::nullopt;
				}
				if (cachedJointCount != 0u) {
					spdlog::info(
						"USD cached material assembly skeleton restored: source='{}' material='{}' joints={} hasBaseSkin={} windEnabled={}.",
						options.sourceIdentifier, entry.material.name, cachedJointCount,
						mesh->HasBaseSkin(), mesh->HasBaseSkin() && mesh->GetBaseSkin()->HasWindSimulationGroups());
				}
				payload.meshes.push_back(mesh);
				part.meshes.push_back(std::move(mesh));
			}
			payload.parts.push_back(std::move(part));
			loadingCache.Clear();
			spdlog::info("USD cached material CLod assembly loaded without opening source: source='{}' buckets={}.", options.sourceIdentifier, payload.meshes.size());
			return payload;
		};
		if (auto cachedPayload = tryLoadCachedMaterialAssembly()) {
			return cachedPayload;
		}
		if (options.requireCachedAssembly) {
			spdlog::error("Required USD cached material CLod assembly is unavailable for '{}'; source USD will not be opened.", options.sourceIdentifier);
			return std::nullopt;
		}

		static std::mutex memoizedAssemblyGuard;
		struct MemoizedAssembly {
			org::clod::CLodCacheLoader::MeshCacheIdentity identity;
			std::vector<org::clod::CLodCacheLoader::SourceFile> sourceFiles;
		};
		static std::unordered_map<std::string, MemoizedAssembly> memoizedAssemblyIdentities;
		auto tryLoadMemoizedAssembly = [&]() -> std::optional<ImportedAssetPayload> {
			std::optional<MemoizedAssembly> memoized;
			{
				std::lock_guard memoLock(memoizedAssemblyGuard);
				if (const auto it = memoizedAssemblyIdentities.find(canonicalFileKey);
					it != memoizedAssemblyIdentities.end()) {
					memoized = it->second;
				}
			}
			if (!memoized) {
				return std::nullopt;
			}
			std::optional<org::clod::ClusterLODPrebuiltData> prebuilt;
			if (org::clod::CLodCacheLoader::AreSourceFilesCurrent(memoized->sourceFiles)) {
				prebuilt = org::clod::CLodCacheLoader::TryLoadPrebuilt(memoized->identity);
			}
			if (!prebuilt || prebuilt->assemblyInstances.empty()) {
				std::lock_guard memoLock(memoizedAssemblyGuard);
				memoizedAssemblyIdentities.erase(canonicalFileKey);
				return std::nullopt;
			}
			MeshIngestBuilder ingest(0u, 0u, 0u, org::clod::GetDefaultBuilderSettings());
			auto mesh = ingest.Build(
				Material::GetDefaultMaterial(), std::move(prebuilt), MeshCpuDataPolicy::ReleaseAfterUpload);
			if (!mesh) {
				return std::nullopt;
			}
			ImportedAssetPayload payload;
			payload.meshes.push_back(mesh);
			RenderablePartPayload part;
			part.meshes.push_back(std::move(mesh));
			part.localMatrix = DirectX::XMMatrixIdentity();
			part.name = "__CLodAssembly";
			payload.parts.push_back(std::move(part));
			spdlog::info("USD payload import reused memoized point-instancer CLod assembly for '{}'.", filePath);
			return payload;
		};
		if (auto memoizedPayload = tryLoadMemoizedAssembly()) {
			return memoizedPayload;
		}

		UsdStageRefPtr stage;
		{
			ZoneScopedN("USDLoader::LoadImportedAssetFromFile::UsdStageOpen");
			const auto begin = std::chrono::steady_clock::now();
			stage = UsdStage::Open(filePath);
			if (timingStats) {
				timingStats->stageOpenMs += ElapsedMs(begin);
			}
		}
		if (!stage) {
			spdlog::error("USD payload stage open failed for {}", filePath);
			return std::nullopt;
		}

		auto payload = LoadImportedAssetFromStage(stage, options, importSettings, timingStats);
		if (payload) {
			if (auto identity = BuildPointInstancerAssemblyIdentity(
				stage, options.sourceIdentifier, GetUsdGeometrySampleTime(stage));
				identity && org::clod::CLodCacheLoader::TryLoadPrebuilt(*identity).has_value()) {
				std::lock_guard memoLock(memoizedAssemblyGuard);
				memoizedAssemblyIdentities.insert_or_assign(
					canonicalFileKey, MemoizedAssembly{ std::move(*identity), org::clod::CLodCacheLoader::StageSourceFiles(stage) });
			}
		}
		return payload;
	}

}
