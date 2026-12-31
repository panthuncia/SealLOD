#include <BasicRenderer/Assets/TexturePipeline.h>
#include <spdlog/spdlog.h>
#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <filesystem>
#include <functional>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>
#include <cstring>
#include <cctype>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <cmath>
#include <chrono>
#include <queue>
#include <set>
#include <limits>

#include <nlohmann/json.hpp>
#include <tracy/Tracy.hpp>

#include <boost/functional/hash.hpp>

#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/ar/defaultResolver.h>
#include <pxr/usd/ar/resolverContextBinder.h>
#include <pxr/usd/ar/packageUtils.h>
//#include <pxr/usd/ar/packageResolver.h>

#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/primFlags.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdShade/connectableAPI.h>
#include <pxr/usd/usdShade/tokens.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/utils.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/gprim.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/primvar.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/xformCache.h>
#include <pxr/usd/usdSkel/skeleton.h>
#include <pxr/usd/usdSkel/animation.h>
#include <pxr/usd/usdSkel/bindingAPI.h>
#include <pxr/usd/usdSkel/skeletonQuery.h>
#include <pxr/usd/usdSkel/cache.h>
#include <pxr/usd/usdSkel/root.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/transform.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/plug/registry.h>


#include "BasicRenderer/Assets/Material.h"
#include "Utilities/Utilities.h"
#include <BasicRenderer/Assets/MaterialFlags.h>
#include <BasicRenderer/Pipeline/PSOFlags.h>
#include "BasicRenderer/Assets/Texture.h"
#include "Resources/Sampler.h"
#include "BasicRenderer/Assets/Import/Filetypes.h"
#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include <BasicRenderer/Assets/Import/ClusterLODUtilities.h>
#include "BasicRenderer/Scene/Animation/Skeleton.h"
#include "Assets/Cache/Skeleton/SkeletonArtifactCache.h"
#include "BasicRenderer/Scene/Components.h"
#include "Runtime/Settings/SettingsManager.h"
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include "Assets/Textures/Processing/TextureProcessingManager.h"

#include "BasicRenderer/Assets/USD/USDLoader.h"
#include <BasicRenderer/Assets/Import/USDMaterialCache.h>
#include <BasicRenderer/Assets/Import/CLodCacheLoader.h>
#include "Assets/GeometryProcessing/Reyes/ObjectReyesAtlasBaker.h"
#include <BasicRenderer/Assets/Import/USDGeometryExtractor.h>
#include <BasicRenderer/Assets/DefaultCLodSettings.h>
#include "BasicRenderer/Assets/Geometry/VertexLayout.h"
#include "BasicRenderer/Assets/Geometry/VertexLayout.h"

#include "Assets/Import/USD/USDImportState.h"
#include "Assets/Import/USD/USDMaterialConversion.h"
#include "Assets/Import/USD/USDMaterialShaders.h"

namespace USDLoader {
    using namespace pxr;
    using json = nlohmann::json;

	bool NormalTextureNeedsReconstructedZ(rhi::Format format)
	{
		switch (format) {
		case rhi::Format::BC5_UNorm:
		case rhi::Format::BC5_SNorm:
		case rhi::Format::R8G8_UNorm:
		case rhi::Format::R8G8_SNorm:
			return true;
		default:
			return false;
		}
	}

		std::string NormalizeObjectReyesWhitelistPath(std::string_view path)
		{
			std::string normalized;
			normalized.reserve(path.size());
			for (unsigned char ch : path) {
				char out = static_cast<char>(std::tolower(ch));
				if (out == '\\') {
					out = '/';
				}
				normalized.push_back(out);
			}
			while (!normalized.empty() && normalized.front() == '/') {
				normalized.erase(normalized.begin());
			}
			return normalized;
		}

		bool IsActiveTextureBinding(const TextureAndConstant& binding)
		{
			return binding.texture != nullptr || !binding.sourcePath.empty();
		}

		bool MaterialUsesWhitelistedTexture(
			const MaterialDescription& desc,
			const std::vector<std::string>& textureWhitelist)
		{
			if (textureWhitelist.empty()) {
				return false;
			}

			bool matched = false;
			ForEachMaterialTextureBinding(desc, [&](const TextureAndConstant& binding) {
				if (matched || binding.sourcePath.empty()) {
					return;
				}
				const std::string normalized = NormalizeObjectReyesWhitelistPath(binding.sourcePath);
				matched = std::find(textureWhitelist.begin(), textureWhitelist.end(), normalized) != textureWhitelist.end();
			});
			return matched;
		}

		std::optional<float> FindObjectReyesDisplacementScaleOverride(
			const MaterialDescription& desc,
			const std::unordered_map<std::string, float>& overrides)
		{
			if (overrides.empty()) {
				return std::nullopt;
			}

			std::optional<float> result;
			ForEachMaterialTextureBinding(desc, [&](const TextureAndConstant& binding) {
				if (result || binding.sourcePath.empty()) {
					return;
				}
				const auto it = overrides.find(NormalizeObjectReyesWhitelistPath(binding.sourcePath));
				if (it != overrides.end()) {
					result = it->second;
				}
			});
			return result;
		}

		void ApplyObjectReyesDisplacementScaleOverride(
			MaterialDescription& desc,
			const std::unordered_map<std::string, float>& overrides,
			std::string_view context)
		{
			const auto scale = FindObjectReyesDisplacementScaleOverride(desc, overrides);
			if (!scale) {
				return;
			}

			desc.heightMapScale = std::max(0.0f, *scale);
			desc.enableGeometricDisplacement = desc.heightMapScale > 0.0f;
			desc.geometricDisplacementMin = -0.5f * desc.heightMapScale;
			desc.geometricDisplacementMax = 0.5f * desc.heightMapScale;
			spdlog::info(
				"Object Reyes displacement scale override applied context='{}' material='{}' scale={}.",
				context,
				desc.name,
				desc.heightMapScale);
		}

		bool ObjectReyesAtlasBakedHeightNifListed(const InMemoryStageOptions& stageOptions)
		{
			if (stageOptions.objectReyesSurfaceSamplingMode != ObjectSurfaceSamplingMode::AtlasBakedHeight) {
				return true;
			}
			if (stageOptions.objectReyesBakedHeightMaterials.empty()) {
				return false;
			}
			return std::any_of(
				stageOptions.objectReyesBakedHeightMaterials.begin(),
				stageOptions.objectReyesBakedHeightMaterials.end(),
				[&](const ObjectReyesBakedHeightMaterialEntry& entry) {
					return entry.nifPath == stageOptions.objectReyesNifPath;
				});
		}

		bool SupportsObjectReyesGeometricDisplacementCandidate(const MaterialDescription& desc)
		{
			return desc.enableGeometricDisplacement &&
				!desc.heightMapFromBaseColorAlpha &&
				(desc.heightMap.texture != nullptr || !desc.heightMap.sourcePath.empty()) &&
				(desc.heightMap.channels.empty() || desc.heightMap.channels[0] == 0u);
		}

		bool SupportsPotentialObjectReyesHeightSidecar(const MaterialDescription& desc)
		{
			return !desc.heightMapFromBaseColorAlpha &&
				(desc.heightMap.channels.empty() || desc.heightMap.channels[0] == 0u) &&
				(!desc.baseColor.sourcePath.empty() || desc.baseColor.texture != nullptr);
		}

		void AppendTextureBindingSignature(
			std::string& signature,
			const char* slotName,
			const TextureAndConstant& binding)
		{
			signature += slotName;
			signature += '=';
			signature += NormalizeObjectReyesWhitelistPath(binding.sourcePath);
			signature += ";ch=";
			for (std::uint32_t channel : binding.channels) {
				signature += std::to_string(channel);
				signature += ',';
			}
			signature += '|';
		}

		std::string BuildMaterialTextureSignature(const MaterialDescription& desc)
		{
			std::string signature;
			signature.reserve(512);
			for (const auto& entry : kMaterialTextureBindings) {
				AppendTextureBindingSignature(signature, entry.inputName, desc.*(entry.binding));
			}
			for (const auto& entry : kOpenPBRTextureBindings) {
				AppendTextureBindingSignature(signature, entry.inputName, desc.openPBRTextures.*(entry.binding));
			}
			return signature;
		}

	bool IsBlack(const DirectX::XMFLOAT4& value) {
		return value.x == 0.0f && value.y == 0.0f && value.z == 0.0f;
	}

	static bool HasDriveLetter(std::string_view path)
	{
		return path.size() > 1 && path[1] == ':';
	}

	std::string NormalizeBrniflyTexturePath(std::string value)
	{
		for (char& ch : value) {
			if (ch == '/') {
				ch = '\\';
			}
		}
		if (HasDriveLetter(value)) {
			return value; // a file on disk (UsdAssetFile), not a path under the game's data folder
		}
		while (!value.empty() && (value.front() == '\\' || value.front() == '/')) {
			value.erase(value.begin());
		}
		std::string lower = value;
		std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) {
			return static_cast<char>(std::tolower(ch));
		});
		if (!lower.empty() && lower.rfind("textures\\", 0) != 0) {
			value = "textures\\" + value;
		}
		return value;
	}

	std::string NormalizeTextureRelativePath(std::string path)
	{
		for (char& ch : path) {
			if (ch == '/') {
				ch = '\\';
			}
		}
		while (!path.empty() && (path.front() == '\\' || path.front() == '/')) {
			path.erase(path.begin());
		}
		return path;
	}

	bool HasTextureExtension(std::string_view path)
	{
		const auto dot = path.find_last_of('.');
		const auto slash = path.find_last_of("\\/");
		if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) {
			return false;
		}

		std::string extension(path.substr(dot));
		std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char ch) {
			return static_cast<char>(std::tolower(ch));
		});
		return extension == ".dds" || extension == ".png" || extension == ".tga" ||
			extension == ".jpg" || extension == ".jpeg" || extension == ".bmp";
	}

	std::optional<std::string> MakeParallaxHeightSiblingPath(std::string_view diffusePath)
	{
		std::string normalized = NormalizeBrniflyTexturePath(std::string(diffusePath));
		if (!HasTextureExtension(normalized)) {
			return std::nullopt;
		}

		const auto slash = normalized.find_last_of("\\/");
		const auto dot = normalized.find_last_of('.');
		if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
			return std::nullopt;
		}

		std::string stem = normalized.substr(0, dot);
		std::string lowerStem = stem;
		std::transform(lowerStem.begin(), lowerStem.end(), lowerStem.begin(), [](unsigned char ch) {
			return static_cast<char>(std::tolower(ch));
		});
		if (lowerStem.ends_with("_p")) {
			return std::nullopt;
		}

		return stem + "_p" + normalized.substr(dot);
	}

	std::optional<std::string> MakeCommunityShadersPbrDisplacementPath(std::string_view diffusePath)
	{
		std::string normalized = NormalizeBrniflyTexturePath(std::string(diffusePath));
		if (HasDriveLetter(normalized) || !HasTextureExtension(normalized)) {
			return std::nullopt;
		}

		std::string lower = normalized;
		std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) {
			return static_cast<char>(std::tolower(ch));
		});
		if (lower.rfind("textures\\pbr\\", 0) == 0) {
			return MakeParallaxHeightSiblingPath(normalized);
		}

		const std::string texturePrefix = "textures\\";
		if (lower.rfind(texturePrefix, 0) == 0) {
			normalized.erase(0, texturePrefix.size());
			lower.erase(0, texturePrefix.size());
		}

		const auto slash = normalized.find_last_of("\\/");
		const auto dot = normalized.find_last_of('.');
		if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
			return std::nullopt;
		}

		std::string stem = normalized.substr(0, dot);
		std::string lowerStem = lower.substr(0, dot);
		for (const std::string_view suffix : { "_d", "_diffuse", "_color" }) {
			if (lowerStem.size() > suffix.size() &&
				lowerStem.compare(lowerStem.size() - suffix.size(), suffix.size(), suffix) == 0) {
				stem.resize(stem.size() - suffix.size());
				break;
			}
		}

		return "textures\\pbr\\" + stem + "_p" + normalized.substr(dot);
	}

	std::optional<std::filesystem::path> ResolveTexturePathFromSearchRoots(const std::string& texturePath)
	{
		if (texturePath.empty()) {
			return std::nullopt;
		}

		std::error_code ec;
		const std::filesystem::path input(texturePath);
		if (std::filesystem::is_regular_file(input, ec)) {
			auto canonical = std::filesystem::weakly_canonical(input, ec);
			return ec ? input : canonical;
		}

		const std::string normalizedRelative = NormalizeTextureRelativePath(texturePath);
		std::string withoutTexturesPrefix = normalizedRelative;
		std::string lower = normalizedRelative;
		std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) {
			return static_cast<char>(std::tolower(ch));
		});
		if (lower.rfind("textures\\", 0) == 0) {
			withoutTexturesPrefix = normalizedRelative.substr(std::string_view("textures\\").size());
		}

		for (const std::string& rootText : loadingCache.textureSearchRoots) {
			if (rootText.empty()) {
				continue;
			}

			const std::filesystem::path root(rootText);
			const std::array<std::filesystem::path, 4> candidates = {
				root / normalizedRelative,
				root / "textures" / withoutTexturesPrefix,
				root / "Assets" / normalizedRelative,
				root / "Assets" / "textures" / withoutTexturesPrefix
			};
			for (const auto& candidate : candidates) {
				ec.clear();
				if (std::filesystem::is_regular_file(candidate, ec)) {
					auto canonical = std::filesystem::weakly_canonical(candidate, ec);
					return ec ? candidate : canonical;
				}
			}
		}

		if (loadingCache.resolveResourcePath) {
			if (auto resolved = loadingCache.resolveResourcePath(normalizedRelative); resolved && !resolved->empty()) {
				const std::filesystem::path candidate(*resolved);
				ec.clear();
				if (std::filesystem::is_regular_file(candidate, ec)) {
					auto canonical = std::filesystem::weakly_canonical(candidate, ec);
					return ec ? candidate : canonical;
				}
			}
		}

		return std::nullopt;
	}

	void LogUnresolvedTextureOnce(const std::string& logicalPath)
	{
		static std::mutex mutex;
		static std::unordered_set<std::string> paths;
		std::string key = logicalPath;
		std::transform(key.begin(), key.end(), key.begin(), [](unsigned char ch) {
			return static_cast<char>(std::tolower(ch));
		});
		std::lock_guard lock(mutex);
		if (paths.insert(std::move(key)).second) {
			spdlog::warn("USDLoader: unable to resolve texture '{}'", logicalPath);
		}
		else {
			spdlog::debug("USDLoader: texture remains unresolved '{}'", logicalPath);
		}
	}

	void DisableModelSpaceNormalMap(MaterialDescription& result);

	// Whether BRNifly's shader JSON is a BSEffectShaderProperty's.
	bool IsBrniflyEffectShader(const json& shader)
	{
		const auto effect = shader.find("effectShader");
		return effect != shader.end() && effect->is_object();
	}

	// The slots are BSShaderTextureSet's. An effect shader has no texture set: nifly numbers its own textures, 0 the source, 1 the
	// normal map, 3 the greyscale palette, 4 the environment cubemap and 5 its mask. Nothing draws an effect's last three.
	void ApplyBrniflyTextureSlot(
		MaterialDescription& result,
		std::size_t slot,
		std::string path,
		bool effectShader)
	{
		if (path.empty() || (effectShader && slot > 1)) {
			return;
		}
		path = NormalizeBrniflyTexturePath(std::move(path));
		if (path.empty()) {
			return;
		}

		switch (slot) {
		case 0:
			result.baseColor.sourcePath = std::move(path);
			result.baseColor.channels = { 0, 1, 2, 3 };
			break;
		case 1:
			result.normal.sourcePath = std::move(path);
			if (result.brniflyModelSpaceNormals) {
				DisableModelSpaceNormalMap(result);
			} else {
				result.normal.channels = { 0, 1, 2 };
				result.negateNormals = false;
				result.invertNormalGreen = false;
			}
			break;
		case 2:
			// The NIF's slot 2 (BSShaderTextureSet order; D185, OP11.4a): the glow map, or the skin, detail or soft-light map of
			// other types. Bound as the emission texture here; the shader block clears it unless the type or flags say glow map
			// (ApplyBrniflyMaterialMetadata), which BRNifly writes after the textures.
			result.emissive.sourcePath = std::move(path);
			result.emissive.channels = { 0, 1, 2 };
			if (IsBlack(result.emissiveColor)) {
				result.emissiveColor = { 1.0f, 1.0f, 1.0f, 1.0f };
			}
			break;
		case 3:
			// The height map, drawn as parallax, as the engine draws it (W280, OP11.4b, provisional): not an object Reyes
			// candidate, which stays the host's choice (a host opts a height into displacement, as SARP's whitelist does). Slot 4
			// (the environment cubemap) binds nothing (Q7: the renderer's own lighting reflects). The map wins over the diffuse's
			// alpha, which the shader metadata (read first) chose for the parallax flags when no map was bound yet: W280's cause.
			result.heightMap.sourcePath = std::move(path);
			result.heightMap.channels = { 0 };
			result.heightMapFromBaseColorAlpha = false;
			break;
		case 5:
			// The environment mask (skyrim_envmap's specular weight, OP11.4b). D185: slots 4 and 5 were read as height and
			// emission in the engine's TXST numbering before OP11.4a.
			result.skyrimTextures.environmentMask.sourcePath = std::move(path);
			result.skyrimTextures.environmentMask.channels = { 0 };
			break;
		case 6:
			// The inner layer (skyrim_multilayer_parallax, OP11.5a) or a tint mask; read only by the multilayer parallax type.
			result.skyrimTextures.innerLayer.sourcePath = std::move(path);
			result.skyrimTextures.innerLayer.channels = { 0, 1, 2 };
			break;
		case 7:
			// A skin's specular map, or a back-lit shape's back-light mask (OP11.5a).
			result.skyrimTextures.backlight.sourcePath = std::move(path);
			result.skyrimTextures.backlight.channels = { 0 };
			break;
		default:
			break;
		}
	}

	void ApplyBrniflyTextureMetadata(MaterialDescription& result, const json& metadata, bool effectShader)
	{
		const json* textures = nullptr;
		if (metadata.contains("textures") && metadata["textures"].is_array()) {
			textures = &metadata["textures"];
		} else if (metadata.is_array()) {
			textures = &metadata;
		}
		if (!textures) {
			return;
		}

		for (std::size_t slot = 0; slot < textures->size(); ++slot) {
			const auto& entry = (*textures)[slot];
			if (entry.is_string()) {
				ApplyBrniflyTextureSlot(result, slot, entry.get<std::string>(), effectShader);
			}
		}
	}

    std::vector<std::string> CollectReferencedUvSetNames(const MaterialDescription& desc) {
        std::vector<std::string> names;
        auto appendIfValid = [&](const TextureAndConstant& binding) {
            if (!binding.uvSetName.empty() &&
                std::find(names.begin(), names.end(), binding.uvSetName) == names.end()) {
                names.push_back(binding.uvSetName);
            }
        };

			ForEachMaterialTextureBinding(desc, appendIfValid);
        return names;
    }

	void MarkDisplacementEnabled(MaterialDescription& result, float displacementScale)
	{
		result.enableGeometricDisplacement = true;
		result.heightMapScale = displacementScale;
		result.geometricDisplacementMin = std::min(result.geometricDisplacementMin, 0.0f);
		result.geometricDisplacementMax = std::max(result.geometricDisplacementMax, displacementScale);
	}

	void ApplyTestReyesAnyHeight(MaterialDescription& desc)
	{
		if (TestReyesAnyHeight() && desc.enableGeometricDisplacement && HasMaterialHeightBinding(desc) &&
			!desc.heightMapFromBaseColorAlpha && desc.objectSurfaceSamplingMode == ObjectSurfaceSamplingMode::None &&
			(desc.heightMap.channels.empty() || desc.heightMap.channels[0] == 0u)) {
			desc.objectSurfaceSamplingMode = ObjectSurfaceSamplingMode::AtlasBakedHeight;
			desc.heightMap.uvSetName = "__object_reyes_atlas_height";
			desc.geometricDisplacementOptIn = true;
		}
	}

	void DisableModelSpaceNormalMap(MaterialDescription& result)
	{
		result.brniflyModelSpaceNormals = true;
		result.normal.texture.reset();
		result.normal.channels.clear();
		result.negateNormals = false;
		result.invertNormalGreen = false;
	}

	bool TryGetCustomString(const UsdPrim& prim, const TfToken& key, std::string& out)
	{
		const VtValue value = prim.GetCustomDataByKey(key);
		if (!value.IsHolding<std::string>()) {
			return false;
		}
		out = value.UncheckedGet<std::string>();
		return !out.empty();
	}

	void ApplyBrniflyMaterialMetadata(MaterialDescription& result, const json& metadata)
	{
		const json* shader = nullptr;
		const json* alpha = nullptr;
		if (metadata.contains("shader") && metadata["shader"].is_object()) {
			shader = &metadata["shader"];
		} else if (metadata.contains("shaderFlags1") || metadata.contains("shaderFlags2") || metadata.contains("lightingShader")) {
			shader = &metadata;
		}
		if (metadata.contains("alpha") && metadata["alpha"].is_object()) {
			alpha = &metadata["alpha"];
		} else if (metadata.contains("flags") && metadata.contains("threshold")) {
			alpha = &metadata;
		}

		if (shader) {
			const uint32_t shaderFlags1 = shader->value("shaderFlags1", 0u);
			const uint32_t shaderFlags2 = shader->value("shaderFlags2", 0u);
			result.brniflyVertexAlpha = result.brniflyVertexAlpha || ((shaderFlags1 & (1u << 3)) != 0u);
			const bool hasParallax = !IsBrniflyEffectShader(*shader) && // an effect has no height
				((shaderFlags1 & (1u << 11)) != 0u ||
				(shaderFlags1 & (1u << 28)) != 0u ||
				(shaderFlags2 & (1u << 24)) != 0u);
			if (hasParallax && result.heightMap.sourcePath.empty()) {
				result.heightMapFromBaseColorAlpha = true;
				MarkDisplacementEnabled(result, result.heightMapScale);
			}
			if ((shaderFlags1 & (1u << 12)) != 0u) {
				DisableModelSpaceNormalMap(result);
			}
			result.brniflyDecal = result.brniflyDecal || ((shaderFlags1 & (1u << 26)) != 0u);
			result.brniflyDynamicDecal = result.brniflyDynamicDecal || ((shaderFlags1 & (1u << 27)) != 0u);
			if (shader->contains("shaderFlags2")) {
				result.brniflyZBufferWrite = (shaderFlags2 & 1u) != 0u;
			}
			if ((shaderFlags2 & (1u << 4)) != 0u) {
				result.forceDoubleSided = true;
			}
			// Slot 2 is drawn as emission only by a glow map: the GLOWMAP type or the glow-map flag (D185). On a soft-, rim- or
			// back-lit shape it is the soft-light map (OP11.4b, Q8's transmission colour), kept in the Skyrim slots.
			const bool glowMap = shader->value("shaderType", 0u) == 2u || (shaderFlags2 & (1u << 6)) != 0u;
			// On FACE and SKINTINT slot 2 is the skin's subsurface map (skyrim_skin's subsurface colour, OP11.5a), kept in the same
			// Skyrim slot.
			const uint32_t shaderType = shader->value("shaderType", 0u);
			const bool softLit = (shaderFlags2 & ((1u << 25) | (1u << 26) | (1u << 27))) != 0u || shaderType == 4u || shaderType == 5u;
			if (shader->contains("shaderFlags2") && !glowMap && softLit && !result.emissive.sourcePath.empty()) {
				result.skyrimTextures.softLight.sourcePath = result.emissive.sourcePath;
				result.skyrimTextures.softLight.channels = { 0, 1, 2 };
			}
			if (shader->contains("shaderFlags2") && !glowMap && !result.emissive.sourcePath.empty()) {
				result.emissive.sourcePath.clear();
				result.emissive.texture.reset();
				result.emissive.channels.clear();
				result.emissiveColor = { 0.0f, 0.0f, 0.0f, 1.0f };
			}
			if (shader->contains("lightingShader") && (*shader)["lightingShader"].is_object()) {
				const auto& lighting = (*shader)["lightingShader"];
				if (lighting.contains("alpha") && lighting["alpha"].is_number()) {
					const float alphaValue = lighting["alpha"].get<float>();
					result.opacity.factor = alphaValue;
					if (alphaValue < 1.0f) {
						result.blendState = BlendState::BLEND_STATE_BLEND;
					}
				}
			}
		}

		if (shader) {
			for (const char* kind : { "lightingShader", "effectShader" }) {
				const auto attributes = shader->find(kind);
				if (attributes == shader->end() || !attributes->is_object()) continue;
				const auto mode = attributes->find("textureClampMode");
				if (mode != attributes->end() && mode->is_number_unsigned() && mode->get<std::uint64_t>() <= 3u) {
					result.textureClampMode = mode->get<std::uint8_t>();
				}
			}
		}

		if (alpha) {
			const uint32_t alphaFlags = alpha->value("flags", 0u);
			const bool alphaBlend = (alphaFlags & 0x0001u) != 0u;
			const bool alphaTest = (alphaFlags & 0x0200u) != 0u;
			if (alphaTest) {
				result.blendState = BlendState::BLEND_STATE_MASK;
				result.alphaCutoff = std::clamp(alpha->value("threshold", 128u) / 255.0f, 0.0f, 1.0f);
			} else if (alphaBlend) {
				result.blendState = BlendState::BLEND_STATE_BLEND;
			}
		}
	}

	std::optional<org::materials::skyrim::ShaderInputs> ReadBrniflySkyrimShader(const UsdPrim& prim)
	{
		namespace skyrim = org::materials::skyrim;
		const auto parse = [&](const char* key) -> std::optional<json> {
			std::string text;
			if (!TryGetCustomString(prim, TfToken(key), text)) return std::nullopt;
			try {
				return json::parse(text);
			}
			catch (const std::exception&) {
				return std::nullopt; // ApplyBrniflyMaterialMetadata reports it
			}
		};
		const std::optional<json> shader = parse("brnifly:shader");
		const std::optional<json> alpha = parse("brnifly:alphaProperty");
		if ((!shader || !shader->is_object()) && (!alpha || !alpha->is_object())) return std::nullopt;
		skyrim::ShaderInputs in;
		in.property = skyrim::ShaderProperty::None;
		const auto number = [](const json& object, const char* key, double fallback) {
			return object.contains(key) && object[key].is_number() ? object[key].get<double>() : fallback;
		};
		const auto array = [](const json& object, const char* key, auto& out) {
			if (!object.contains(key) || !object[key].is_array()) return;
			const json& values = object[key];
			for (size_t i = 0; i < out.size() && i < values.size(); ++i) {
				if (values[i].is_number()) out[i] = values[i].get<double>();
			}
		};
		if (shader && shader->is_object()) {
			const json& s = *shader;
			in.flags1 = s.value("shaderFlags1", 0u);
			in.flags2 = s.value("shaderFlags2", 0u);
			if (s.contains("lightingShader") && s["lightingShader"].is_object()) {
				in.property = skyrim::ShaderProperty::Lighting;
				const uint32_t type = s.value("shaderType", 0u);
				in.type = type < static_cast<uint32_t>(skyrim::ShaderType::Count) ? static_cast<skyrim::ShaderType>(type) : skyrim::ShaderType::Default;
				const json& l = s["lightingShader"];
				skyrim::LightingAttributes& a = in.lighting;
				array(l, "uvOffset", a.uvOffset);
				array(l, "uvScale", a.uvScale);
				array(l, "emissiveColor", a.emissiveColor);
				a.emissiveMultiple = number(l, "emissiveMult", a.emissiveMultiple);
				a.environmentMapScale = number(l, "environmentMapScale", a.environmentMapScale);
				a.alpha = number(l, "alpha", a.alpha);
				a.glossiness = number(l, "glossiness", a.glossiness);
				array(l, "specularColor", a.specularColor);
				a.specularStrength = number(l, "specularStrength", a.specularStrength);
				a.refractionStrength = number(l, "refractionStrength", a.refractionStrength);
				a.softLighting = number(l, "softLighting", a.softLighting);
				a.rimLightPower = number(l, "rimLightPower", a.rimLightPower);
				a.backLightPower = number(l, "backLightPower", a.backLightPower);
				a.subsurfaceRolloff = number(l, "subsurfaceRolloff", a.subsurfaceRolloff);
				array(l, "skinTintColor", a.skinTintColor);
				array(l, "hairTintColor", a.hairTintColor);
				a.parallaxInnerLayerThickness = number(l, "parallaxInnerLayerThickness", a.parallaxInnerLayerThickness);
				a.parallaxRefractionScale = number(l, "parallaxRefractionScale", a.parallaxRefractionScale);
				array(l, "parallaxInnerLayerTextureScale", a.parallaxInnerLayerTextureScale);
				a.parallaxEnvmapStrength = number(l, "parallaxEnvmapStrength", a.parallaxEnvmapStrength);
				a.eyeCubemapScale = number(l, "eyeCubemapScale", a.eyeCubemapScale);
			} else if (s.contains("effectShader") && s["effectShader"].is_object()) {
				in.property = skyrim::ShaderProperty::Effect;
			}
		}
		if (alpha && alpha->is_object()) {
			in.alphaProperty = true;
			in.alphaFlags = alpha->value("flags", 0u);
			in.alphaThreshold = alpha->value("threshold", 0u);
		}
		if (const std::optional<json> textures = parse("brnifly:textures"); textures && textures->is_array()) {
			for (size_t i = 0; i < in.textures.size() && i < textures->size(); ++i) {
				if ((*textures)[i].is_string()) in.textures[i] = (*textures)[i].get<std::string>();
			}
		}
		return in;
	}

	void ApplyBrniflyMaterialMetadata(MaterialDescription& result, const UsdPrim& prim)
	{
		auto applyCustomJson = [&](const TfToken& key) {
			std::string metadataJson;
			if (!TryGetCustomString(prim, key, metadataJson)) {
				return;
			}
			try {
				ApplyBrniflyMaterialMetadata(result, json::parse(metadataJson));
			}
			catch (const std::exception& ex) {
				spdlog::warn(
					"Failed to parse BRNifly material metadata '{}' on '{}': {}",
					key.GetString(),
				prim.GetPath().GetString(),
				ex.what());
			}
		};
		// The textures are applied before a mesh's shader block, and what a slot holds depends on the block's kind.
		const auto isEffect = [&] {
			for (const char* key : { "brnifly:shader", "brnifly:material" }) {
				std::string text;
				if (!TryGetCustomString(prim, TfToken(key), text)) continue;
				const json metadata = json::parse(text, nullptr, false); // damaged text is reported where it is applied
				const auto shader = metadata.find("shader"); // the material's key holds the block, the mesh's JSON is the block
				if (IsBrniflyEffectShader(shader != metadata.end() ? *shader : metadata)) return true;
			}
			return false;
		};
		auto applyTextureJson = [&] {
			std::string metadataJson;
			if (!TryGetCustomString(prim, TfToken("brnifly:textures"), metadataJson)) {
				return;
			}
			try {
				ApplyBrniflyTextureMetadata(result, json::parse(metadataJson), isEffect());
			}
			catch (const std::exception& ex) {
				spdlog::warn(
					"Failed to parse BRNifly texture metadata on '{}': {}",
					prim.GetPath().GetString(),
					ex.what());
			}
		};
		applyCustomJson(TfToken("brnifly:material"));
		applyTextureJson();
		applyCustomJson(TfToken("brnifly:shader"));
		applyCustomJson(TfToken("brnifly:alphaProperty"));
		ApplyBrniflyCommunityShadersPbr(result, prim);
	}

	std::optional<org::materials::skyrim::CommunityShadersPbrInputs> ReadBrniflyCommunityShadersPbr(const UsdPrim& prim)
	{
		namespace skyrim = org::materials::skyrim;
		std::string text;
		if (!TryGetCustomString(prim, TfToken("brnifly:communityShadersPbr"), text)) return std::nullopt;
		json record;
		try {
			record = json::parse(text);
		}
		catch (const std::exception& ex) {
			spdlog::warn("Failed to parse BRNifly Community Shaders PBR record on '{}': {}", prim.GetPath().GetString(), ex.what());
			return std::nullopt;
		}
		if (!record.is_object()) return std::nullopt;
		const auto number = [](const json& object, const char* key, double fallback) {
			return object.contains(key) && object[key].is_number() ? object[key].get<double>() : fallback;
		};
		const auto flag = [](const json& object, const char* key, bool fallback) {
			return object.contains(key) && object[key].is_boolean() ? object[key].get<bool>() : fallback;
		};
		const auto color = [](const json& object, const char* key, std::array<double, 3>& out) {
			if (!object.contains(key) || !object[key].is_array()) return;
			for (size_t i = 0; i < out.size() && i < object[key].size(); ++i) {
				if (object[key][i].is_number()) out[i] = object[key][i].get<double>();
			}
		};
		const auto glint = [&](const json& object, const char* key, skyrim::CommunityShadersGlint& out) {
			if (!object.contains(key) || !object[key].is_object()) return;
			const json& g = object[key];
			out.enabled = flag(g, "enabled", true);
			out.screenSpaceScale = number(g, "screenSpaceScale", out.screenSpaceScale);
			out.logMicrofacetDensity = number(g, "logMicrofacetDensity", out.logMicrofacetDensity);
			out.microfacetRoughness = number(g, "microfacetRoughness", out.microfacetRoughness);
			out.densityRandomization = number(g, "densityRandomization", out.densityRandomization);
		};
		skyrim::CommunityShadersPbrInputs p;
		p.record = record.value("record", std::string("textureSet")) == "nifTexture" ? skyrim::CommunityShadersRecord::NifTexture
																					 : skyrim::CommunityShadersRecord::TextureSet;
		p.roughnessScale = number(record, "roughnessScale", p.roughnessScale);
		p.displacementScale = number(record, "displacementScale", p.displacementScale);
		p.specularLevel = number(record, "specularLevel", p.specularLevel);
		// Where the record leaves the subsurface out, SARP's defaults (CommunityShadersPBR.h): a NIF patch's is white and all thickness.
		const bool nifPatch = p.record == skyrim::CommunityShadersRecord::NifTexture;
		if (nifPatch) p.subsurfaceColor = { 1.0, 1.0, 1.0 };
		color(record, "subsurfaceColor", p.subsurfaceColor);
		p.subsurfaceOpacity = number(record, "subsurfaceOpacity", nifPatch ? 1.0 : p.subsurfaceOpacity);
		color(record, "coatColor", p.coatColor);
		p.coatStrength = number(record, "coatStrength", p.coatStrength);
		p.coatRoughness = number(record, "coatRoughness", p.coatRoughness);
		p.coatSpecularLevel = number(record, "coatSpecularLevel", p.coatSpecularLevel);
		p.innerLayerDisplacementOffset = number(record, "innerLayerDisplacementOffset", p.innerLayerDisplacementOffset);
		color(record, "fuzzColor", p.fuzzColor);
		p.fuzzWeight = number(record, "fuzzWeight", p.fuzzWeight);
		p.emissive = flag(record, "emissive", p.emissive);
		p.parallax = flag(record, "parallax", p.parallax);
		// Without the flag a texture set draws the subsurface it states an opacity for.
		p.subsurface = flag(record, "subsurface", !nifPatch && record.contains("subsurfaceOpacity"));
		p.subsurfaceFoliage = flag(record, "subsurfaceFoliage", p.subsurfaceFoliage);
		glint(record, "glint", p.glint);
		if (record.contains("materialObject") && record["materialObject"].is_object()) {
			const json& m = record["materialObject"];
			p.materialObject = true;
			color(m, "baseColorScale", p.baseColorScale);
			p.materialRoughness = number(m, "roughness", p.materialRoughness);
			p.materialSpecularLevel = number(m, "specularLevel", p.materialSpecularLevel);
			glint(m, "glint", p.materialGlint);
		}
		return p;
	}

	void ApplyBrniflyCommunityShadersPbr(MaterialDescription& result, const UsdPrim& prim)
	{
		const auto record = ReadBrniflyCommunityShadersPbr(prim);
		if (!record) return;
		// The texture set's slots as Community Shaders' PBR shader reads them (provisional, OP11.5b): 2 emissive, 3 displacement,
		// 5 RMAOS, 7 feature map 0 (the coat's or subsurface's colour and weight), 6 feature map 1 (the fuzz's, or the coat's normal
		// and roughness); skyrim_pbr takes feature map 0 at the coat's slots and 1 at the fuzz's, whichever they hold.
		// ApplyBrniflyTextureSlot bound 5, 6 and 7 as the legacy maps, and the shader block moved slot 2 to the soft-light map.
		std::string text;
		std::array<std::string, 9> slots;
		if (TryGetCustomString(prim, TfToken("brnifly:textures"), text)) {
			try {
				const json textures = json::parse(text);
				for (size_t i = 0; textures.is_array() && i < slots.size() && i < textures.size(); ++i) {
					if (textures[i].is_string()) slots[i] = NormalizeBrniflyTexturePath(textures[i].get<std::string>());
				}
			}
			catch (const std::exception&) {
			}
		}
		result.skyrimTextures = {};
		const auto bind = [](TextureAndConstant& binding, const std::string& path, std::vector<uint32_t> channels, float factor) {
			binding.sourcePath = path;
			binding.texture.reset();
			binding.channels = std::move(channels);
			binding.factor = factor;
		};
		if (!slots[5].empty()) {
			bind(result.roughness, slots[5], { 0 }, static_cast<float>((std::max)(record->roughnessScale, 0.0)));
			bind(result.metallic, slots[5], { 1 }, 1.0f);
			bind(result.aoMap, slots[5], { 2 }, 1.0f);
		}
		if (!slots[7].empty()) {
			bind(result.openPBRTextures.coatColor, slots[7], { 0, 1, 2 }, 1.0f);
			bind(result.openPBRTextures.coatWeight, slots[7], { 3 }, 1.0f);
		}
		if (!slots[6].empty()) {
			bind(result.openPBRTextures.fuzzColor, slots[6], { 0, 1, 2 }, 1.0f);
			bind(result.openPBRTextures.fuzzWeight, slots[6], { 3 }, 1.0f);
		}
		if (!slots[2].empty() && (record->record == org::materials::skyrim::CommunityShadersRecord::TextureSet || record->emissive)) {
			bind(result.emissive, slots[2], { 0, 1, 2 }, 1.0f);
		}
		result.materialModel = MaterialModel::OpenPBR;
		result.openPBR = TranslateLegacyMaterialDescriptionToOpenPBR(result);
		result.skyrimPbr = std::make_shared<const org::materials::skyrim::CommunityShadersPbrInputs>(*record);
	}

	std::string BuildUsdTextureCacheKey(const std::string& logicalPath, TextureSemantic semantic, bool preferSRGB, NormalMapConvention normalConvention,
		bool preservePackedChannels, bool keepNormalAlpha, std::uint8_t alphaCoverageReference, std::uint8_t textureClampMode)
	{
		return logicalPath + "|semantic:" + std::to_string(static_cast<uint32_t>(semantic)) +
			(preferSRGB ? "|srgb" : "|linear") +
			"|normalconv:" + std::to_string(static_cast<uint32_t>(normalConvention)) + (preservePackedChannels ? "|packed" : "") +
			(keepNormalAlpha ? "|normalalpha" : "") +
			(alphaCoverageReference != 0u ? "|coverage:" + std::to_string(alphaCoverageReference) : std::string()) +
			(textureClampMode != 3u ? "|clamp:" + std::to_string(textureClampMode) : std::string());
	}

	std::optional<br::textures::TextureSource> OpenUsdTextureSource(const std::string& logicalPath, const UsdStageRefPtr& stage)
	{
		auto& resolver = ArGetResolver();
		auto ctx = stage ? stage->GetPathResolverContext() : ArResolverContext{};
		ArResolverContextBinder binder(ctx);

		ArResolvedPath resolved = resolver.Resolve(logicalPath);
		std::string resolvedPath = resolved.GetPathString();
		if (resolvedPath.empty()) {
			if (auto fallback = ResolveTexturePathFromSearchRoots(logicalPath)) {
				resolvedPath = fallback->string();
				resolved = ArResolvedPath(resolvedPath);
			}
		}
		if (resolvedPath.empty()) {
			return std::nullopt;
		}
		if (std::error_code ec; !std::filesystem::is_regular_file(resolvedPath, ec)) {
			if (std::shared_ptr<ArAsset> arAsset = resolver.OpenAsset(resolved)) {
				// An image inside a package (usdz): its bytes, versioned by their content.
				const auto* first = reinterpret_cast<const std::uint8_t*>(arAsset->GetBuffer().get());
				auto bytes = std::make_shared<const std::vector<std::uint8_t>>(first, first + arAsset->GetSize());
				std::uint64_t hash = 1469598103934665603ull;
				for (const auto byte : *bytes) hash = (hash ^ byte) * 1099511628211ull;
				br::textures::TextureSource source;
				source.identity = resolvedPath;
				source.version = std::to_string(hash);
				source.formatHint = std::filesystem::path(resolvedPath).extension().string();
				source.data = br::textures::MemoryTextureSource{ std::move(bytes) };
				return source;
			}
		}
		return br::textures::MakeFileTextureSource(resolvedPath);
	}

	std::shared_ptr<TextureAsset> LoadUsdTextureAsset(
		const std::string& logicalPath,
		const UsdStageRefPtr& stage,
		TextureSemantic semantic,
		bool preferSRGB,
		NormalMapConvention normalConvention,
		bool preservePackedChannels,
		bool keepNormalAlpha,
		std::uint8_t alphaCoverageReference,
		std::uint8_t textureClampMode)
	{
		if (logicalPath.empty()) {
			return nullptr;
		}

		const std::string cacheKey = BuildUsdTextureCacheKey(logicalPath, semantic, preferSRGB, normalConvention, preservePackedChannels,
			keepNormalAlpha, alphaCoverageReference, textureClampMode);
		if (auto it = loadingCache.textureCache.find(cacheKey); it != loadingCache.textureCache.end()) {
			return it->second;
		}
		if (loadingCache.unresolvedTextureCache.contains(cacheKey)) {
			return nullptr;
		}

		std::optional<br::textures::TextureSource> source = OpenUsdTextureSource(logicalPath, stage);
		if (!source) {
			loadingCache.unresolvedTextureCache.insert(cacheKey);
			LogUnresolvedTextureOnce(logicalPath);
			return nullptr;
		}

		br::textures::TextureRequest request;
		request.processing = MakeMaterialTextureProcessingSettings(semantic, preferSRGB, {}, preservePackedChannels, normalConvention);
		request.processing.keepNormalAlpha = keepNormalAlpha;
		request.processing.alphaCoverageReference = alphaCoverageReference;
		request.preferSRGB = preferSRGB;
		request.sampler = TextureClampModeSampler(textureClampMode);
		request.debugName = logicalPath;
		request.source = std::move(*source);
		auto tex = br::textures::RequestTexture(std::move(request));
		loadingCache.textureCache[cacheKey] = tex;
		return tex;
	}

	void LoadSourcePathTextureBinding(
		TextureAndConstant& binding,
		std::uint8_t textureClampMode,
		const UsdStageRefPtr& stage,
		TextureSemantic semantic,
		bool preferSRGB,
		NormalMapConvention normalConvention,
		bool keepNormalAlpha = false)
	{
		if (binding.texture || binding.sourcePath.empty()) {
			return;
		}

		if (binding.sourceColorSpace != TextureSourceColorSpace::Default) {
			preferSRGB = binding.sourceColorSpace == TextureSourceColorSpace::Srgb;
		}
		binding.texture = LoadUsdTextureAsset(binding.sourcePath, stage, semantic, preferSRGB, normalConvention, false, keepNormalAlpha, 0,
			textureClampMode);
	}

	void KeepCutOutCoverage(MaterialDescription& result, const UsdStageRefPtr& stage)
	{
		const std::uint8_t reference = AlphaCoverageReference(result.blendState == BlendState::BLEND_STATE_MASK, result.alphaCutoff,
			result.diffuseColor.w * result.opacity.factor.Get());
		if (reference == 0u || !result.baseColor.texture || result.baseColor.sourcePath.empty()) {
			return;
		}
		const bool srgb = result.baseColor.sourceColorSpace != TextureSourceColorSpace::Raw;
		if (auto texture = LoadUsdTextureAsset(result.baseColor.sourcePath, stage, TextureSemantic::BaseColor, srgb, NormalMapConvention::DirectX,
				false, false, reference, MaterialTextureClampMode(result))) {
			result.baseColor.texture = std::move(texture);
		}
	}

	void LoadSourcePathTextures(MaterialDescription& result, const UsdStageRefPtr& stage, bool loadMaterialTextures, bool skyrim)
	{
		if (!loadMaterialTextures) {
			return;
		}

		const std::uint8_t clampMode = MaterialTextureClampMode(result);
		// A Community Shaders PBR material's packed maps (OP11.5b, ApplyBrniflyCommunityShadersPbr), loaded as SARP's MaterialBridge
		// loads them: the RMAOS as metallic-roughness and the feature maps as colour, every channel kept and linear, so each
		// binding's channel reads the packed texel (a per-semantic load would keep one channel and read 0 for the others).
		if (result.skyrimPbr) {
			for (TextureAndConstant* packed : { &result.roughness, &result.metallic, &result.aoMap }) {
				if (!packed->texture && !packed->sourcePath.empty()) {
					packed->texture = LoadUsdTextureAsset(packed->sourcePath, stage, TextureSemantic::MetallicRoughness, false, NormalMapConvention::DirectX, true,
						false, 0, clampMode);
				}
			}
			for (TextureAndConstant* packed : { &result.openPBRTextures.coatColor, &result.openPBRTextures.coatWeight, &result.openPBRTextures.fuzzColor,
					 &result.openPBRTextures.fuzzWeight }) {
				if (!packed->texture && !packed->sourcePath.empty()) {
					packed->texture = LoadUsdTextureAsset(packed->sourcePath, stage, TextureSemantic::OpenPBRColor, false, NormalMapConvention::DirectX, true, false, 0,
						clampMode);
				}
			}
		}

		LoadSourcePathTextureBinding(result.baseColor, clampMode, stage, TextureSemantic::BaseColor, true, NormalMapConvention::DirectX);
		KeepCutOutCoverage(result, stage);
		LoadSourcePathTextureBinding(result.metallic, clampMode, stage, TextureSemantic::Metallic, false, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.roughness, clampMode, stage, TextureSemantic::Roughness, false, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.emissive, clampMode, stage, TextureSemantic::Emissive, true, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.opacity, clampMode, stage, TextureSemantic::Opacity, false, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.aoMap, clampMode, stage, TextureSemantic::AO, false, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.heightMap, clampMode, stage, TextureSemantic::Height, false, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.normal, clampMode, stage, TextureSemantic::Normal, false, NormalMapConvention::DirectX, skyrim);
		LoadSourcePathTextureBinding(result.openPBRTextures.coatColor, clampMode, stage, TextureSemantic::OpenPBRColor, true, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.openPBRTextures.coatWeight, clampMode, stage, TextureSemantic::OpenPBRScalar, false, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.openPBRTextures.coatRoughness, clampMode, stage, TextureSemantic::Roughness, false, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.openPBRTextures.fuzzColor, clampMode, stage, TextureSemantic::OpenPBRColor, true, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.openPBRTextures.fuzzWeight, clampMode, stage, TextureSemantic::OpenPBRScalar, false, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.openPBRTextures.fuzzRoughness, clampMode, stage, TextureSemantic::Roughness, false, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.skyrimTextures.softLight, clampMode, stage, TextureSemantic::OpenPBRColor, true, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.skyrimTextures.environmentMask, clampMode, stage, TextureSemantic::OpenPBRScalar, false, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.skyrimTextures.innerLayer, clampMode, stage, TextureSemantic::OpenPBRColor, true, NormalMapConvention::DirectX);
		LoadSourcePathTextureBinding(result.skyrimTextures.backlight, clampMode, stage, TextureSemantic::OpenPBRScalar, false, NormalMapConvention::DirectX);
		for (auto& additional : result.additionalTextures) {
			LoadSourcePathTextureBinding(additional.binding, clampMode, stage,
				additional.color ? TextureSemantic::OpenPBRColor : TextureSemantic::OpenPBRScalar, additional.color, NormalMapConvention::DirectX);
		}

		if (result.normal.texture) {
			if (NormalTextureNeedsReconstructedZ(result.normal.texture->Format())) {
				result.normal.channels = { 0u, 1u, 4u };
			}
			result.negateNormals =
				result.normal.texture->Meta().fileType == ImageFiletype::DDS ||
				(result.normal.texture->Meta().isProcessingCacheArtifact &&
					result.normal.texture->Meta().processing.semantic == TextureSemantic::Normal);
			result.invertNormalGreen = false;
		}
	}

	bool PromoteParallaxHeightSourceFromBaseColor(MaterialDescription& result, const UsdStageRefPtr& stage, bool loadMaterialTextures)
	{
		if (result.baseColor.sourcePath.empty() ||
			(result.heightMap.texture && !result.heightMapFromBaseColorAlpha) ||
			(!result.heightMap.sourcePath.empty() && !result.heightMapFromBaseColorAlpha)) {
			return false;
		}

		std::vector<std::string> candidates;
		auto appendCandidate = [&](std::optional<std::string> candidate) {
			if (!candidate || candidate->empty()) {
				return;
			}
			const std::string normalized = NormalizeBrniflyTexturePath(*candidate);
			if (std::find(candidates.begin(), candidates.end(), normalized) == candidates.end()) {
				candidates.push_back(normalized);
			}
		};
		appendCandidate(MakeCommunityShadersPbrDisplacementPath(result.baseColor.sourcePath));
		appendCandidate(MakeParallaxHeightSiblingPath(result.baseColor.sourcePath));

		for (const std::string& candidate : candidates) {
			if (!ResolveTexturePathFromSearchRoots(candidate)) {
				continue;
			}

			result.heightMap.sourcePath = candidate;
			result.heightMap.channels = { 0 };
			result.heightMap.uvSetIndex = result.baseColor.uvSetIndex;
			result.heightMap.uvSetName = result.baseColor.uvSetName;
			result.heightMapFromBaseColorAlpha = false;
			MarkDisplacementEnabled(result, result.heightMapScale);
			if (loadMaterialTextures) {
				result.heightMap.texture = LoadUsdTextureAsset(
					candidate,
					stage,
					TextureSemantic::Height,
					false,
					NormalMapConvention::DirectX,
					false,
					false,
					0,
					MaterialTextureClampMode(result));
			}

			spdlog::info(
				"USDLoader: promoted parallax height '{}' from base color '{}'.",
				candidate,
				result.baseColor.sourcePath);
			return true;
		}

		return false;
	}

	bool PromoteParallaxHeightSourcePathFromBaseColor(MaterialDescription& result)
	{
		if (result.baseColor.sourcePath.empty() ||
			(result.heightMap.texture && !result.heightMapFromBaseColorAlpha) ||
			(!result.heightMap.sourcePath.empty() && !result.heightMapFromBaseColorAlpha)) {
			return false;
		}

		std::vector<std::string> candidates;
		auto appendCandidate = [&](std::optional<std::string> candidate) {
			if (!candidate || candidate->empty()) {
				return;
			}
			const std::string normalized = NormalizeBrniflyTexturePath(*candidate);
			if (std::find(candidates.begin(), candidates.end(), normalized) == candidates.end()) {
				candidates.push_back(normalized);
			}
		};
		appendCandidate(MakeCommunityShadersPbrDisplacementPath(result.baseColor.sourcePath));
		appendCandidate(MakeParallaxHeightSiblingPath(result.baseColor.sourcePath));

		for (const std::string& candidate : candidates) {
			if (!ResolveTexturePathFromSearchRoots(candidate)) {
				continue;
			}

			result.heightMap.sourcePath = candidate;
			result.heightMap.channels = { 0 };
			result.heightMap.uvSetIndex = result.baseColor.uvSetIndex;
			result.heightMap.uvSetName = result.baseColor.uvSetName;
			result.heightMapFromBaseColorAlpha = false;
			MarkDisplacementEnabled(result, result.heightMapScale);
			return true;
		}

		return false;
	}

	namespace {

		bool CarriesBrniflyMetadata(UsdPrim prim) {
			for (; prim && !prim.IsPseudoRoot(); prim = prim.GetParent()) {
				// BRNifly writes its keys with SetCustomDataByKey("brnifly:..."), a key path USD stores as the nested dictionary
				// `brnifly` (D188); flat `brnifly:` keys are accepted too.
				for (const auto& [key, value] : prim.GetCustomData()) {
					if (key == "brnifly" || key.rfind("brnifly:", 0) == 0) return true;
				}
			}
			return false;
		}

		// A material as BRNifly writes one: its metadata, and a UsdPreviewSurface with at most a constant opacity. Everything else
		// about it is in the metadata. Every material of a converted NIF is one (BRNifly main.cpp, which the NIF converter's
		// fingerprint covers), so no NIF reaches USDMaterialShaders.cpp, which that fingerprint does not cover. `opacity` is the
		// constant.
		bool IsBrniflyPreviewMaterial(const UsdShadeMaterial& material, std::optional<float>& opacity) {
			if (!CarriesBrniflyMetadata(material.GetPrim())) return false;
			if (material.GetDisplacementOutput(UsdShadeTokens->universalRenderContext)) return false;
			const UsdShadeOutput surface = material.GetSurfaceOutput(UsdShadeTokens->universalRenderContext);
			if (!surface) return false;
			const auto sources = surface.GetConnectedSources();
			if (sources.empty()) return false;
			const UsdShadeShader shader(sources[0].source.GetPrim());
			TfToken id;
			if (!shader || !shader.GetIdAttr().Get(&id) || id != TfToken("UsdPreviewSurface")) return false;
			for (const UsdShadeInput& input : shader.GetInputs()) {
				float value = 0.0f;
				if (input.GetBaseName() != TfToken("opacity") || !input.GetConnectedSources().empty() || !input.Get(&value)) return false;
				opacity = value;
			}
			return true;
		}

		MaterialDescription ParseBrniflyMaterial(const UsdShadeMaterial& material, std::optional<float> opacity, const UsdStageRefPtr& stage,
			bool loadMaterialTextures) {
			MaterialDescription result;
			result.name = material.GetPrim().GetName().GetString();
			result.invertNormalGreen = false;
			result.negateNormals = false;
			result.alphaCutoff = 0.0f;
			if (opacity) result.opacity.factor = *opacity;
			ApplyBrniflyMaterialMetadata(result, material.GetPrim());
			PromoteParallaxHeightSourceFromBaseColor(result, stage, loadMaterialTextures);
			LoadSourcePathTextures(result, stage, loadMaterialTextures, true);
			ForEachMaterialTextureBinding(result, [](TextureAndConstant& binding) {
				if (binding.texture && !binding.factor.HasValue()) {
					binding.factor = 1.0f;
				}
			});
			// The preview surface's default ior, 1.5 (ParseUsdShadeMaterial).
			const float f = (1.5f - 1.0f) / (1.5f + 1.0f);
			result.resolvedSpecularF0 = { f * f, f * f, f * f };
			return result;
		}

	} // namespace

	void ProcessMaterial(
		const pxr::UsdShadeMaterial& material,
		const pxr::UsdStageRefPtr& stage,
		const InMemoryStageOptions& stageOptions,
		bool isUSDZ,
		const std::string& directory,
		bool loadMaterialTextures)
	{
		ZoneScopedN("USDLoader::ProcessMaterial");
		if (!material) {
			return;
		}

		const auto materialPath = material.GetPrim().GetPath().GetString();
		ZoneText(materialPath.data(), materialPath.size());
		if (loadingCache.materialTemplateCache.contains(material.GetPrim().GetPath().GetString())) {
			spdlog::debug("Material {} already processed, skipping.", material.GetPrim().GetPath().GetString());
			return; // Already processed
		}

		spdlog::debug("Processing material: {}", material.GetPrim().GetPath().GetString());

		std::optional<float> brniflyOpacity;
		const bool brniflyMaterial = IsBrniflyPreviewMaterial(material, brniflyOpacity);
		MaterialDescription materialDesc;
		{
			ZoneScopedN("USDLoader::ProcessMaterial::ParseMaterialGraph");
			materialDesc = brniflyMaterial ? ParseBrniflyMaterial(material, brniflyOpacity, stage, loadMaterialTextures)
				: ParseUsdShadeMaterial(material, directory, stage, isUSDZ, loadMaterialTextures);
		}
        MaterialTemplateRecord record;
        record.desc = std::move(materialDesc);
        record.loadTextures = loadMaterialTextures;
		{
			ZoneScopedN("USDLoader::ProcessMaterial::CollectReferencedUvSetNames");
			record.referencedUvSetNames = CollectReferencedUvSetNames(record.desc);
		}
		if (!brniflyMaterial) {
			ReadUsdMaterialSource(material, stage, loadMaterialTextures, record);
		}
		// After the source: a host's override replaces the range a network states.
		ApplyObjectReyesDisplacementScaleOverride(
			record.desc,
			stageOptions.objectReyesDisplacementScaleOverrides,
			materialPath);
		loadingCache.materialTemplateCache[material.GetPrim().GetPath().GetString()] = std::move(record);
	}

    uint32_t ResolveUvSetIndexForBinding(const TextureAndConstant& binding, const std::vector<MeshUvSetData>& uvSets, const std::string& materialPath, const char* slotName) {
        if (binding.uvSetName.empty()) {
            return binding.uvSetIndex;
        }

        for (uint32_t uvSetIndex = 0; uvSetIndex < uvSets.size(); ++uvSetIndex) {
            if (uvSets[uvSetIndex].name == binding.uvSetName) {
                return uvSetIndex;
            }
        }

        spdlog::error("USD material '{}' references missing UV set '{}' for slot '{}'. Falling back to UV set 0.", materialPath, binding.uvSetName, slotName);
        return 0;
    }

	std::vector<MeshUvSetData> BuildMaterialUvSetDescriptors(const UsdShadeMaterial& material)
	{
		std::vector<MeshUvSetData> uvSets;
		auto appendUnique = [&](const std::string& uvSetName) {
			if (uvSetName.empty()) {
				return;
			}
			const auto existing = std::find_if(
				uvSets.begin(),
				uvSets.end(),
				[&](const MeshUvSetData& uvSet) { return uvSet.name == uvSetName; });
			if (existing == uvSets.end()) {
				uvSets.push_back(MeshUvSetData{ .name = uvSetName });
			}
		};

		if (!material) {
			appendUnique("st");
			return uvSets;
		}

		const auto templateIt = loadingCache.materialTemplateCache.find(material.GetPrim().GetPath().GetString());
		if (templateIt == loadingCache.materialTemplateCache.end()) {
			appendUnique("st");
			return uvSets;
		}

		for (const std::string& uvSetName : templateIt->second.referencedUvSetNames) {
			appendUnique(uvSetName);
		}
		appendUnique("st");
		// The network's streams after the UV sets (W93's USD half): set 0 stays the texture set.
		for (const std::string& streamName : templateIt->second.referencedStreamNames) {
			appendUnique(streamName);
		}
		return uvSets;
	}

    std::string BuildResolvedMaterialCacheKey(const std::string& materialPath, const MaterialDescription& resolvedDesc) {
        return materialPath + "|" +
            std::to_string(resolvedDesc.baseColor.uvSetIndex) + "|" +
            std::to_string(resolvedDesc.normal.uvSetIndex) + "|" +
            std::to_string(resolvedDesc.metallic.uvSetIndex) + "|" +
            std::to_string(resolvedDesc.roughness.uvSetIndex) + "|" +
            std::to_string(resolvedDesc.emissive.uvSetIndex) + "|" +
            std::to_string(resolvedDesc.aoMap.uvSetIndex) + "|" +
            std::to_string(resolvedDesc.heightMap.uvSetIndex) + "|" +
            std::to_string(resolvedDesc.opacity.uvSetIndex) + "|" +
			std::to_string(resolvedDesc.openPBRTextures.coatColor.uvSetIndex) + "|" +
			std::to_string(resolvedDesc.openPBRTextures.coatWeight.uvSetIndex) + "|" +
			std::to_string(resolvedDesc.openPBRTextures.coatRoughness.uvSetIndex) + "|" +
			std::to_string(resolvedDesc.openPBRTextures.fuzzColor.uvSetIndex) + "|" +
			std::to_string(resolvedDesc.openPBRTextures.fuzzWeight.uvSetIndex) + "|" +
			std::to_string(resolvedDesc.openPBRTextures.fuzzRoughness.uvSetIndex) + "|" +
            std::to_string(resolvedDesc.forceDoubleSided ? 1 : 0) + "|" +
			std::to_string(static_cast<int>(resolvedDesc.blendState)) + "|" +
			std::to_string(resolvedDesc.alphaCutoff) + "|" +
			std::to_string(resolvedDesc.opacity.factor.Get()) + "|" +
			std::to_string(resolvedDesc.brniflyVertexAlpha ? 1 : 0) + "|" +
			std::to_string(resolvedDesc.brniflyZBufferWrite ? 1 : 0) + "|" +
			std::to_string(resolvedDesc.brniflyDecal ? 1 : 0) + "|" +
			std::to_string(resolvedDesc.brniflyDynamicDecal ? 1 : 0) + "|" +
			std::to_string(resolvedDesc.brniflyModelSpaceNormals ? 1 : 0) + "|" +
			std::to_string(resolvedDesc.textureClampMode) + "|" +
			std::to_string(resolvedDesc.geometricDisplacementOptIn ? 1 : 0) + "|" +
			std::to_string(static_cast<std::uint32_t>(resolvedDesc.objectSurfaceSamplingMode)) + "|" +
			std::to_string(resolvedDesc.objectSurfaceUseTriplanarProjection ? 1 : 0) + "|" +
			std::to_string(resolvedDesc.objectSurfaceUseTripleTapStochastic ? 1 : 0) + "|" +
			std::to_string(resolvedDesc.objectSurfaceTexelDensity) + "|" +
			resolvedDesc.staticTextureOverrideSourceName;
    }

    std::shared_ptr<Material> ResolveDefaultUsdMaterial(bool forceDoubleSided) {
        MaterialDescription desc = {};
        desc.name = forceDoubleSided ? "UsdDefaultPreviewMaterial" : "UsdDefaultMaterial";
        desc.forceDoubleSided = forceDoubleSided;
        const std::string cacheKey = BuildResolvedMaterialCacheKey(desc.name, desc);
        auto resolvedIt = loadingCache.resolvedMaterialCache.find(cacheKey);
        if (resolvedIt != loadingCache.resolvedMaterialCache.end()) {
            return resolvedIt->second;
        }

        auto runtimeMaterial = Material::CreateShared(desc, MaterialSourceFamily::Usd);
        loadingCache.resolvedMaterialCache[cacheKey] = runtimeMaterial;
        return runtimeMaterial;
    }

}
