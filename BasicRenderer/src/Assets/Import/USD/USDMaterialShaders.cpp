// The USD materials a NIF never has: UsdShade networks (textures, primvar readers, OpenPBR surfaces, displacement), and the
// network and document sources (USDMaterialNetwork.h). Only the USD converter's fingerprint covers this file, so nothing here
// may change a converted NIF's payload (USDMaterialConversion.cpp IsBrniflyPreviewMaterial). The headless extractor reads its
// materials here too (USDMaterialCache.cpp), into the material manifest, which carries the USD converter's fingerprint.
#include "Assets/Import/USD/USDMaterialShaders.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <spdlog/spdlog.h>
#include <tracy/Tracy.hpp>

#include <pxr/base/gf/vec3f.h>
#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/ar/resolverContextBinder.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdShade/connectableAPI.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdShade/tokens.h>
#include <pxr/usd/usdShade/utils.h>

#include <BasicRenderer/Assets/TexturePipeline.h>
#include "Assets/Import/ImageHeader.h"
#include "Assets/Import/USD/USDMaterialConversion.h"
#include "Assets/Import/USD/USDMaterialNetwork.h"
#include "Integrations/Materials/MaterialDescriptionGraph.h"
#include "Utilities/Utilities.h"

namespace USDLoader {
    using namespace pxr;

	static std::vector<uint32_t> SwizzleToIndices(const std::string& swizzle) {
		std::vector<uint32_t> indices;
		// skip leading dot if present
		size_t start = (!swizzle.empty() && swizzle[0] == '.') ? 1 : 0;
		indices.reserve(swizzle.size() - start);

		for (size_t i = start; i < swizzle.size(); ++i) {
			char c = static_cast<char>(std::tolower(swizzle[i]));
			switch (c) {
			case 'r': case 'x': case 'u':
				indices.push_back(0);
				break;
			case 'g': case 'y': case 'v':
				indices.push_back(1);
				break;
			case 'b': case 'z': case 'w':
				indices.push_back(2);
				break;
			case 'a': case 'q': case 't':
				indices.push_back(3);
				break;
			default:
				spdlog::warn("SwizzleToIndices: unknown component '{}', defaulting to 0", c);
				indices.push_back(0);
				break;
			}
		}
		return indices;
	}

	struct ResolvedProducer {
		pxr::UsdShadeShader shader;
		pxr::TfToken        outputName;
	};

	using ResolveCacheKey = std::pair<pxr::SdfPath, pxr::TfToken>;
	struct ResolveCacheKeyHash {
		size_t operator()(ResolveCacheKey const& k) const noexcept {
			return TfHash()(k.first) ^ TfHash()(k.second);
		}
	};

	inline std::optional<ResolvedProducer>
		ResolveToShaderOutput(pxr::UsdShadeConnectableAPI c,
			pxr::TfToken outName,
			std::unordered_map<ResolveCacheKey, ResolvedProducer, ResolveCacheKeyHash>* cache = nullptr)
	{
		ResolveCacheKey key{ c.GetPrim().GetPath(), outName };
		if (cache) {
			auto it = cache->find(key);
			if (it != cache->end()) return it->second;
		}

		if (c.GetPrim().IsA<pxr::UsdShadeShader>()) {
			ResolvedProducer r{ pxr::UsdShadeShader(c.GetPrim()), outName };
			if (cache) (*cache)[key] = r;
			return r;
		}

		if (c.GetPrim().IsA<pxr::UsdShadeNodeGraph>()) {
			pxr::UsdShadeNodeGraph ng(c.GetPrim());
			pxr::UsdShadeOutput ngOut = ng.GetOutput(outName);
			if (!ngOut) return std::nullopt;

			auto sources = ngOut.GetConnectedSources();
			if (sources.empty()) return std::nullopt;

			// Only support single source for now
			const auto& s = sources[0];
			auto next = ResolveToShaderOutput(
				pxr::UsdShadeConnectableAPI(s.source.GetPrim()),
				s.sourceName,
				cache);
			if (next && cache) (*cache)[key] = *next;
			return next;
		}

		return std::nullopt;
	}

	std::string ProcessUVReader(std::optional<ResolvedProducer>& r) {
		std::string varnameStr;
		UsdShadeInput varnameInput = r->shader.GetInput(TfToken("varname"));
		auto attrs = UsdShadeUtils::GetValueProducingAttributes(varnameInput);
		if (!attrs.empty()) {
			auto& attr = attrs[0];
			bool success = attr.Get< std::string >(&varnameStr);
			if (!success) {
				TfToken t;
				if (attr.Get<TfToken>(&t)) {
					varnameStr = t.GetString();
				}
				else {
					spdlog::warn("UsdPrimvarReader_float2 varname input is not a string or token: {}", attr.GetName().GetString());
				}
			}
		}
        return varnameStr;
	}

		TextureAndConstant* FindTextureBinding(MaterialDescription& result, const TfToken& name) {
			for (const auto& entry : kMaterialTextureBindings) {
				if (name == TfToken(entry.inputName)) {
					return &(result.*(entry.binding));
				}
			}

			std::string normalized;
			normalized.reserve(name.GetString().size());
			for (unsigned char ch : name.GetString()) {
				if (std::isalnum(ch)) {
					normalized.push_back(static_cast<char>(std::tolower(ch)));
				}
			}
			for (const auto& entry : kOpenPBRTextureBindings) {
				if (normalized == entry.inputName) {
					return &(result.openPBRTextures.*(entry.binding));
				}
			}

			return nullptr;
		}

	std::string NormalizeUsdIdentifier(std::string value) {
		std::string normalized;
		normalized.reserve(value.size());
		for (unsigned char ch : value) {
			if (std::isalnum(ch)) {
				normalized.push_back(static_cast<char>(std::tolower(ch)));
			}
		}

		return normalized;
	}

	bool IsUsdPreviewSurfaceShaderId(const pxr::TfToken& id) {
		return NormalizeUsdIdentifier(id.GetString()) == "usdpreviewsurface";
	}

	bool IsOpenPBRShaderId(const pxr::TfToken& id) {
		return NormalizeUsdIdentifier(id.GetString()).find("openpbr") != std::string::npos;
	}

	std::optional<float> ReadFloatInputValue(const pxr::UsdShadeInput& input) {
		float floatValue = 0.0f;
		if (input.Get(&floatValue)) {
			return floatValue;
		}

		double doubleValue = 0.0;
		if (input.Get(&doubleValue)) {
			return static_cast<float>(doubleValue);
		}

		int intValue = 0;
		if (input.Get(&intValue)) {
			return static_cast<float>(intValue);
		}

		return std::nullopt;
	}

	std::optional<DirectX::XMFLOAT3> ReadFloat3InputValue(const pxr::UsdShadeInput& input) {
		pxr::GfVec3f vec3fValue;
		if (input.Get(&vec3fValue)) {
			return DirectX::XMFLOAT3(vec3fValue[0], vec3fValue[1], vec3fValue[2]);
		}

		pxr::GfVec3d vec3dValue;
		if (input.Get(&vec3dValue)) {
			return DirectX::XMFLOAT3(
				static_cast<float>(vec3dValue[0]),
				static_cast<float>(vec3dValue[1]),
				static_cast<float>(vec3dValue[2]));
		}

		return std::nullopt;
	}

	std::optional<bool> ReadBoolInputValue(const pxr::UsdShadeInput& input) {
		bool boolValue = false;
		if (input.Get(&boolValue)) {
			return boolValue;
		}

		int intValue = 0;
		if (input.Get(&intValue)) {
			return intValue != 0;
		}

		return std::nullopt;
	}

	std::optional<pxr::TfToken> MapOpenPBRInputToLegacyTextureSlot(const pxr::TfToken& name) {
		const std::string normalized = NormalizeUsdIdentifier(name.GetString());
		if (normalized == "basecolor") {
			return pxr::TfToken("diffuseColor");
		}
		if (normalized == "basemetalness") {
			return pxr::TfToken("metallic");
		}
		if (normalized == "specularroughness") {
			return pxr::TfToken("roughness");
		}
		if (normalized == "geometryopacity") {
			return pxr::TfToken("opacity");
		}
		if (normalized == "emissioncolor") {
			return pxr::TfToken("emissiveColor");
		}
		if (normalized == "geometrynormal" || normalized == "normal") {
			return pxr::TfToken("normal");
		}
		if (normalized == "displacement") {
			return pxr::TfToken("displacement");
		}
		if (normalized == "ambientocclusion") {
			return pxr::TfToken("ambientOcclusion");
		}
		if (normalized == "coatcolor") {
			return pxr::TfToken("basecoatcolor");
		}
		if (normalized == "coatweight") {
			return pxr::TfToken("basecoatweight");
		}
		if (normalized == "coatroughness") {
			return pxr::TfToken("basecoatroughness");
		}
		if (normalized == "fuzzcolor") {
			return pxr::TfToken("fuzzcolor");
		}
		if (normalized == "fuzzweight") {
			return pxr::TfToken("fuzzweight");
		}
		if (normalized == "fuzzroughness") {
			return pxr::TfToken("fuzzroughness");
		}

		return std::nullopt;
	}

	bool ApplyOpenPBRConstantInput(MaterialDescription& result, const pxr::UsdShadeInput& input) {
		const std::string normalized = NormalizeUsdIdentifier(input.GetBaseName().GetString());

		if (normalized == "baseweight") {
			if (const auto value = ReadFloatInputValue(input)) {
				result.openPBR.baseWeight = std::clamp(*value, 0.0f, 1.0f);
			}
			return true;
		}
		if (normalized == "basecolor") {
			if (const auto value = ReadFloat3InputValue(input)) {
				result.openPBR.baseColor = *value;
				result.diffuseColor.x = value->x;
				result.diffuseColor.y = value->y;
				result.diffuseColor.z = value->z;
			}
			return true;
		}
		if (normalized == "basemetalness") {
			if (const auto value = ReadFloatInputValue(input)) {
				result.openPBR.baseMetalness = std::clamp(*value, 0.0f, 1.0f);
				result.metallic.factor = result.openPBR.baseMetalness;
			}
			return true;
		}
		if (normalized == "specularweight") {
			if (const auto value = ReadFloatInputValue(input)) {
				result.openPBR.specularWeight = std::clamp(*value, 0.0f, 1.0f);
			}
			return true;
		}
		if (normalized == "specularcolor") {
			if (const auto value = ReadFloat3InputValue(input)) {
				result.openPBR.specularColor = *value;
			}
			return true;
		}
		if (normalized == "specularroughness") {
			if (const auto value = ReadFloatInputValue(input)) {
				result.openPBR.specularRoughness = std::clamp(*value, 0.0f, 1.0f);
				result.roughness.factor = result.openPBR.specularRoughness;
			}
			return true;
		}
		if (normalized == "specularior") {
			if (const auto value = ReadFloatInputValue(input)) {
				result.openPBR.specularIor = std::max(*value, 1.0f);
			}
			return true;
		}
		if (normalized == "coatweight") {
			if (const auto value = ReadFloatInputValue(input)) {
				result.openPBR.coatWeight = std::clamp(*value, 0.0f, 1.0f);
			}
			return true;
		}
		if (normalized == "coatcolor") {
			if (const auto value = ReadFloat3InputValue(input)) {
				result.openPBR.coatColor = *value;
			}
			return true;
		}
		if (normalized == "coatroughness") {
			if (const auto value = ReadFloatInputValue(input)) {
				result.openPBR.coatRoughness = std::clamp(*value, 0.0f, 1.0f);
			}
			return true;
		}
		if (normalized == "coatior") {
			if (const auto value = ReadFloatInputValue(input)) {
				result.openPBR.coatIor = std::max(*value, 1.0f);
			}
			return true;
		}
		if (normalized == "coatdarkening") {
			if (const auto value = ReadFloatInputValue(input)) {
				result.openPBR.coatDarkening = std::clamp(*value, 0.0f, 1.0f);
			}
			return true;
		}
		if (normalized == "fuzzweight") {
			if (const auto value = ReadFloatInputValue(input)) {
				result.openPBR.fuzzWeight = std::clamp(*value, 0.0f, 1.0f);
			}
			return true;
		}
		if (normalized == "fuzzcolor") {
			if (const auto value = ReadFloat3InputValue(input)) {
				result.openPBR.fuzzColor = *value;
			}
			return true;
		}
		if (normalized == "fuzzroughness") {
			if (const auto value = ReadFloatInputValue(input)) {
				result.openPBR.fuzzRoughness = std::clamp(*value, 0.0f, 1.0f);
			}
			return true;
		}
		if (normalized == "emissioncolor") {
			if (const auto value = ReadFloat3InputValue(input)) {
				result.openPBR.emissionColor = *value;
				result.emissiveColor = { value->x, value->y, value->z, 1.0f };
			}
			return true;
		}
		if (normalized == "emissionluminance") {
			if (const auto value = ReadFloatInputValue(input)) {
				result.openPBR.emissionLuminance = std::max(*value, 0.0f);
				result.emissive.factor = result.openPBR.emissionLuminance;
			}
			return true;
		}
		if (normalized == "geometryopacity") {
			if (const auto value = ReadFloatInputValue(input)) {
				result.openPBR.geometryOpacity = std::clamp(*value, 0.0f, 1.0f);
				result.opacity.factor = result.openPBR.geometryOpacity;
			}
			return true;
		}
		if (normalized == "geometrythinwalled") {
			if (const auto value = ReadBoolInputValue(input)) {
				result.openPBR.geometryThinWalled = *value;
			}
			return true;
		}

		// Lengths in the stage's units, stored as the points are, in metres (orgm_transmission_thickness is this library's input).
		struct Length { const char* name; float OpenPBRMaterialParameters::*field; };
		static constexpr Length kLengths[] = {
			{ "orgmtransmissionthickness", &OpenPBRMaterialParameters::transmissionThickness },
			{ "transmissiondepth", &OpenPBRMaterialParameters::transmissionDepth },
			{ "subsurfaceradius", &OpenPBRMaterialParameters::subsurfaceRadius },
		};
		const float metres = static_cast<float>(pxr::UsdGeomGetStageMetersPerUnit(input.GetPrim().GetStage()));
		for (const Length& length : kLengths) {
			if (normalized == length.name) {
				if (const auto value = ReadFloatInputValue(input)) result.openPBR.*(length.field) = std::max(*value, 0.0f) * metres;
				return true;
			}
		}
		// The radius's default is one unit of the stage.
		if (normalized == "subsurfaceweight" && !pxr::UsdShadeShader(input.GetPrim()).GetInput(TfToken("subsurface_radius"))) {
			result.openPBR.subsurfaceRadius = metres;
		}

		// The optical inputs: the description path lowers them as the open_pbr_surface mapping does (MaterialDescriptionGraph's
		// OpticalArguments, D161); what it cannot (over a registered kind's base, or no registered extension) it reports as
		// optical_inputs_ignored (D131), so a material that needs them is visible as a fallback rather than silently plain.
		struct Scalar { const char* name; float OpenPBRMaterialParameters::*field; };
		static constexpr Scalar kRecordedScalars[] = {
			{ "subsurfaceweight", &OpenPBRMaterialParameters::subsurfaceWeight },
			{ "subsurfacescatteranisotropy", &OpenPBRMaterialParameters::subsurfaceScatterAnisotropy },
			{ "transmissionweight", &OpenPBRMaterialParameters::transmissionWeight },
			{ "transmissionscatteranisotropy", &OpenPBRMaterialParameters::transmissionScatterAnisotropy },
			{ "transmissiondispersionscale", &OpenPBRMaterialParameters::transmissionDispersionScale },
			{ "transmissiondispersionabbenumber", &OpenPBRMaterialParameters::transmissionDispersionAbbeNumber },
			{ "thinfilmweight", &OpenPBRMaterialParameters::thinFilmWeight },
			{ "thinfilmthickness", &OpenPBRMaterialParameters::thinFilmThickness },
			{ "thinfilmior", &OpenPBRMaterialParameters::thinFilmIor },
			{ "specularroughnessanisotropy", &OpenPBRMaterialParameters::specularRoughnessAnisotropy },
			{ "coatroughnessanisotropy", &OpenPBRMaterialParameters::coatRoughnessAnisotropy },
		};
		for (const Scalar& scalar : kRecordedScalars) {
			if (normalized == scalar.name) {
				if (const auto value = ReadFloatInputValue(input)) result.openPBR.*(scalar.field) = *value;
				return true;
			}
		}
		struct Color { const char* name; DirectX::XMFLOAT3 OpenPBRMaterialParameters::*field; };
		static constexpr Color kRecordedColors[] = {
			{ "subsurfacecolor", &OpenPBRMaterialParameters::subsurfaceColor },
			{ "subsurfaceradiusscale", &OpenPBRMaterialParameters::subsurfaceRadiusScale },
			{ "transmissioncolor", &OpenPBRMaterialParameters::transmissionColor },
			{ "transmissionscatter", &OpenPBRMaterialParameters::transmissionScatter },
		};
		for (const Color& color : kRecordedColors) {
			if (normalized == color.name) {
				if (const auto value = ReadFloat3InputValue(input)) result.openPBR.*(color.field) = *value;
				return true;
			}
		}

		return false;
	}

	TextureSemantic GetTextureSemanticForUsdInput(const TfToken& name)
	{
		if (name == TfToken("diffuseColor") || name == TfToken("baseColor") || name == TfToken("coatColor") || name == TfToken("fuzzColor")) {
			return TextureSemantic::BaseColor;
		}
		if (name == TfToken("emissiveColor")) {
			return TextureSemantic::Emissive;
		}
		if (name == TfToken("normal")) {
			return TextureSemantic::Normal;
		}
		if (name == TfToken("displacement") || name == TfToken("height") || name == TfToken("heightMap")) {
			return TextureSemantic::Height;
		}
		if (name == TfToken("ambientOcclusion") || name == TfToken("occlusion")) {
			return TextureSemantic::AO;
		}
		if (name == TfToken("opacity")) {
			return TextureSemantic::Opacity;
		}
		if (name == TfToken("metallic") || name == TfToken("metalness") || name == TfToken("coatWeight") || name == TfToken("fuzzWeight")) {
			return TextureSemantic::Metallic;
		}
		if (name == TfToken("roughness") || name == TfToken("coatRoughness") || name == TfToken("fuzzRoughness")) {
			return TextureSemantic::Roughness;
		}
		return TextureSemantic::Unknown;
	}

	std::string UsdAssetFile(const SdfAssetPath& asset)
	{
		return asset.GetResolvedPath().empty() ? asset.GetAssetPath() : asset.GetResolvedPath();
	}

	// The header of the image a texture's logical path resolves to (a file, or bytes inside a package), once per resolved path.
	std::optional<br::import::ImageHeaderInfo> ReadUsdImageHeader(const std::string& logicalPath, const UsdStageRefPtr& stage)
	{
		if (logicalPath.empty()) {
			return std::nullopt;
		}
		auto& resolver = ArGetResolver();
		ArResolverContextBinder binder(stage ? stage->GetPathResolverContext() : ArResolverContext{});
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
		static std::mutex mutex;
		static std::unordered_map<std::string, std::optional<br::import::ImageHeaderInfo>> headers;
		{
			std::lock_guard lock(mutex);
			if (const auto found = headers.find(resolvedPath); found != headers.end()) return found->second;
		}
		std::optional<br::import::ImageHeaderInfo> header;
		if (std::error_code ec; std::filesystem::is_regular_file(resolvedPath, ec)) {
			header = br::import::ReadImageHeader(std::filesystem::path(resolvedPath));
		}
		else if (std::shared_ptr<ArAsset> asset = resolver.OpenAsset(resolved)) {
			const auto* first = reinterpret_cast<const std::uint8_t*>(asset->GetBuffer().get());
			if (first) {
				header = br::import::ReadImageHeader(std::span<const std::uint8_t>(first, (std::min<size_t>)(asset->GetSize(), 256 * 1024)),
					std::filesystem::path(resolvedPath).extension().string());
			}
		}
		std::lock_guard lock(mutex);
		headers.emplace(resolvedPath, header);
		return header;
	}

	bool UsdTextureReadsSrgb(const UsdShadeShader& uvTexture, const std::string& logicalPath, const UsdStageRefPtr& stage)
	{
		std::string space = "auto";
		if (UsdShadeInput in = uvTexture.GetInput(TfToken("sourceColorSpace"))) {
			VtValue value;
			if (in.Get(&value)) {
				if (value.IsHolding<TfToken>() && !value.UncheckedGet<TfToken>().IsEmpty()) space = value.UncheckedGet<TfToken>().GetString();
				else if (value.IsHolding<std::string>() && !value.UncheckedGet<std::string>().empty()) space = value.UncheckedGet<std::string>();
			}
		}
		std::transform(space.begin(), space.end(), space.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (space == "srgb") return true;
		if (space == "raw") return false;
		if (const std::optional<br::import::ImageHeaderInfo> header = ReadUsdImageHeader(logicalPath, stage)) {
			if (const std::optional<bool> srgb = br::import::AutoColorSpaceIsSrgb(*header)) return *srgb;
		}
		// An unreadable header: the texture's declared output, rgb as colour (the rule before CS2).
		return uvTexture.GetPrim().HasAttribute(TfToken("outputs:rgb"));
	}

	// Whether an opacity slot of these channels reads one that an opacity map does not keep (it is compressed to its red).
	bool OpacityReadsPackedChannel(const std::vector<uint32_t>& channels)
	{
		return !channels.empty() && channels[0] != 0u;
	}

	void LoadPackedOpacityTexture(MaterialDescription& result, const UsdStageRefPtr& stage, bool loadMaterialTextures)
	{
		TextureAndConstant& opacity = result.opacity;
		if (!loadMaterialTextures || opacity.texture || opacity.sourcePath.empty() || !OpacityReadsPackedChannel(opacity.channels)) {
			return;
		}
		opacity.texture = LoadUsdTextureAsset(opacity.sourcePath, stage, TextureSemantic::Opacity,
			opacity.sourceColorSpace == TextureSourceColorSpace::Srgb, NormalMapConvention::DirectX, true);
	}

	void ProcessTexture(
		MaterialDescription& result,
		const UsdShadeConnectionSourceInfo& src,
		const UsdStageRefPtr& stage,
		const TfToken& name,
		const UsdShadeMaterial& material,
		bool loadMaterialTextures)
	{
		if (auto srcShader = UsdShadeShader(src.source)) {
			TfToken srcId;
			srcShader.GetIdAttr().Get(&srcId);

			if (srcId == TfToken("UsdUVTexture")) {
				// load the texture and stash it
				SdfAssetPath asset;
				srcShader.GetInput(TfToken("file")).Get(&asset);
				// Resolve asset path
				std::string logicalPath = UsdAssetFile(asset);

				// sourceColorSpace as UsdPreviewSurface states it: sRGB, raw, or auto from the file.
				const bool preferSRGB = UsdTextureReadsSrgb(srcShader, logicalPath, stage);
				const TextureSemantic semantic = GetTextureSemanticForUsdInput(name);
				const NormalMapConvention normalConvention = semantic == TextureSemantic::Normal
					? NormalMapConvention::OpenGL
					: NormalMapConvention::DirectX;
				if (loadMaterialTextures) {
					LoadUsdTextureAsset(logicalPath, stage, semantic, preferSRGB, normalConvention,
						semantic == TextureSemantic::Opacity && OpacityReadsPackedChannel(SwizzleToIndices(src.sourceName.GetString())));
				}
			}

			// Check if this shader has an "inputs:st" input
			UsdShadeInput stInput = srcShader.GetInput(TfToken("st"));
			if (stInput) {
				if (stInput.HasConnectedSource()) {
					std::unordered_map<ResolveCacheKey, ResolvedProducer, ResolveCacheKeyHash> cache;
					auto surfSources = stInput.GetConnectedSources();
					auto resolvedSurf = ResolveToShaderOutput(
						pxr::UsdShadeConnectableAPI(surfSources[0].source.GetPrim()),
						surfSources[0].sourceName,
						&cache);
					if (resolvedSurf) {
						TfToken stProducerId;
						resolvedSurf->shader.GetIdAttr().Get(&stProducerId);
						if (stProducerId == TfToken("UsdTransform2d")) {
							// UsdTransform2d: st' = R(rotation) S st + translation, rotation in degrees counterclockwise. The
							// importer stores uv = (s, 1 - t) (USDGeometryExtractor), so in uv space the transform is
							// R_khr(theta) S uv + o, R_khr the KHR_texture_transform rotation by the same angle and
							// o = (tx - sin(theta) sy, 1 - ty - cos(theta) sy). One transform per material, as for glTF.
							float rotationDegrees = 0.0f;
							GfVec2f scale(1.0f, 1.0f);
							GfVec2f translation(0.0f, 0.0f);
							if (auto in = resolvedSurf->shader.GetInput(TfToken("rotation"))) in.Get(&rotationDegrees);
							if (auto in = resolvedSurf->shader.GetInput(TfToken("scale"))) in.Get(&scale);
							if (auto in = resolvedSurf->shader.GetInput(TfToken("translation"))) in.Get(&translation);
							const float theta = rotationDegrees * 3.14159265358979f / 180.0f;
							MaterialUvTransform transform;
							transform.rotation = theta;
							transform.scale = { scale[0], scale[1] };
							transform.offset = { translation[0] - std::sin(theta) * scale[1], 1.0f - translation[1] - std::cos(theta) * scale[1] };
							if (result.uvTransform.IsIdentity()) {
								result.uvTransform = transform;
							}
							else if (result.uvTransform.offset.x != transform.offset.x || result.uvTransform.offset.y != transform.offset.y ||
								result.uvTransform.scale.x != transform.scale.x || result.uvTransform.scale.y != transform.scale.y ||
								result.uvTransform.rotation != transform.rotation) {
								spdlog::warn("USD material '{}': textures use different UsdTransform2d values; all use the first",
									material.GetPrim().GetPath().GetString());
							}
							// The UV set is the transform's input.
							const UsdShadeShader transformShader = resolvedSurf->shader;
							resolvedSurf.reset();
							if (auto transformIn = transformShader.GetInput(TfToken("in")); transformIn && transformIn.HasConnectedSource()) {
								const auto inSources = transformIn.GetConnectedSources();
								resolvedSurf = ResolveToShaderOutput(
									pxr::UsdShadeConnectableAPI(inSources[0].source.GetPrim()), inSources[0].sourceName, &cache);
							}
						}
						if (resolvedSurf) {
							if (TextureAndConstant* textureBinding = FindTextureBinding(result, name)) {
								textureBinding->uvSetName = ProcessUVReader(resolvedSurf);
							}
						}
					}
					else {
						spdlog::warn("Unable to resolve 'st' input for texture shader {}", src.source.GetPrim().GetName().GetString());
					}
				}
			}
			else {
				spdlog::warn("Shader {} does not have 'st' input for UVs", src.source.GetPrim().GetName().GetString());
			}

			// now map that texture into the correct material slot:
			SdfAssetPath asset;
			srcShader.GetInput(TfToken("file")).Get(&asset);
			// Resolve asset path
			std::string logicalPath = UsdAssetFile(asset);
			const bool preferSRGB = UsdTextureReadsSrgb(srcShader, logicalPath, stage);
			const TextureSemantic semantic = GetTextureSemanticForUsdInput(name);
			const NormalMapConvention normalConvention = semantic == TextureSemantic::Normal
				? NormalMapConvention::OpenGL
				: NormalMapConvention::DirectX;
			const std::string cacheKey = BuildUsdTextureCacheKey(logicalPath, semantic, preferSRGB, normalConvention,
				semantic == TextureSemantic::Opacity && OpacityReadsPackedChannel(SwizzleToIndices(src.sourceName.GetString())));
			auto texIt = loadingCache.textureCache.find(cacheKey);
			auto tex = texIt != loadingCache.textureCache.end() ? texIt->second : std::shared_ptr<TextureAsset>{};
			if (loadMaterialTextures && texIt == loadingCache.textureCache.end()) {
				return;
			}

			std::string swizzle = src.sourceName.GetString();
			TextureAndConstant* textureBinding = FindTextureBinding(result, name);
			if (textureBinding == nullptr) {
				spdlog::debug("Unknown texture input: {}", name.GetString());
				return;
			}

			textureBinding->texture = tex;
			textureBinding->sourcePath = logicalPath;
			// The resolved colour space travels with the description (the USD manifest), so a cached load reads as this one.
			textureBinding->sourceColorSpace = preferSRGB ? TextureSourceColorSpace::Srgb : TextureSourceColorSpace::Raw;
			if (tex) {
				tex->Meta().filePath = logicalPath;
				tex->Meta().preferSRGB = preferSRGB;
			}
			textureBinding->channels = SwizzleToIndices(swizzle);
			// A connected input takes the texture's value (USD, MaterialX); the shaders multiply the texture by the constant,
			// which was never read for a connected input and still holds its OpenPBR default (coat and fuzz weight 0, fuzz
			// roughness 0.5). Make that constant the identity.
			if (textureBinding == &result.openPBRTextures.coatWeight) {
				result.openPBR.coatWeight = 1.0f;
			} else if (textureBinding == &result.openPBRTextures.coatRoughness) {
				result.openPBR.coatRoughness = 1.0f;
			} else if (textureBinding == &result.openPBRTextures.fuzzWeight) {
				result.openPBR.fuzzWeight = 1.0f;
			} else if (textureBinding == &result.openPBRTextures.fuzzRoughness) {
				result.openPBR.fuzzRoughness = 1.0f;
			} else if (textureBinding == &result.openPBRTextures.coatColor) {
				result.openPBR.coatColor = { 1.0f, 1.0f, 1.0f };
			} else if (textureBinding == &result.openPBRTextures.fuzzColor) {
				result.openPBR.fuzzColor = { 1.0f, 1.0f, 1.0f };
			}
			if (name == TfToken("diffuseColor") && textureBinding->channels.size() == 3) {
				textureBinding->channels.push_back(3);
			}
			if (name == TfToken("normal")) {
				if (tex && NormalTextureNeedsReconstructedZ(tex->Format())) {
					textureBinding->channels = { 0u, 1u, 4u };
				}
				if (tex) {
					result.negateNormals =
						tex->Meta().fileType == ImageFiletype::DDS ||
						(tex->Meta().isProcessingCacheArtifact && tex->Meta().processing.semantic == TextureSemantic::Normal);
				}
				result.invertNormalGreen = false;
			}
			if (name == TfToken("emissiveColor") && IsBlack(result.emissiveColor)) {
				result.emissiveColor = { 1.0f, 1.0f, 1.0f, 1.0f };
			}
		}
	}

	void ProcessDisplacementTerminal(
		MaterialDescription& result,
		const pxr::UsdShadeMaterial& material,
		const UsdStageRefPtr& stage,
		std::unordered_map<ResolveCacheKey, ResolvedProducer, ResolveCacheKeyHash>& cache,
		bool loadMaterialTextures)
	{
		pxr::UsdShadeOutput displacementOut = material.GetDisplacementOutput(pxr::UsdShadeTokens->universalRenderContext);
		if (!displacementOut) {
			return;
		}

		auto displacementSources = displacementOut.GetConnectedSources();
		if (displacementSources.empty()) {
			return;
		}

		for (auto const& src : displacementSources) {
			auto resolved = ResolveToShaderOutput(
				pxr::UsdShadeConnectableAPI(src.source.GetPrim()),
				src.sourceName,
				&cache);

			if (!resolved) {
				continue;
			}

			pxr::TfToken prodId;
			resolved->shader.GetIdAttr().Get(&prodId);

			if (prodId == pxr::TfToken("UsdUVTexture")) {
				MarkDisplacementEnabled(result, result.heightMapScale);
				ProcessTexture(result, src, stage, TfToken("displacement"), material, loadMaterialTextures);
				continue;
			}

			for (auto const& input : resolved->shader.GetInputs()) {
				const pxr::TfToken inputName = input.GetBaseName();

				if ((inputName == pxr::TfToken("scale") || inputName == pxr::TfToken("displacement")) &&
					input.GetConnectedSources().empty()) {
					float scale = result.heightMapScale;
					if (input.Get(&scale)) {
						MarkDisplacementEnabled(result, scale);
					}
					continue;
				}

				if (inputName != pxr::TfToken("displacement") && inputName != pxr::TfToken("in") && inputName != pxr::TfToken("texture")) {
					continue;
				}

				for (auto const& inputSource : input.GetConnectedSources()) {
					auto resolvedInput = ResolveToShaderOutput(
						pxr::UsdShadeConnectableAPI(inputSource.source.GetPrim()),
						inputSource.sourceName,
						&cache);

					if (!resolvedInput) {
						continue;
					}

					pxr::TfToken inputProdId;
					resolvedInput->shader.GetIdAttr().Get(&inputProdId);
					if (inputProdId == pxr::TfToken("UsdUVTexture")) {
						MarkDisplacementEnabled(result, result.heightMapScale);
						ProcessTexture(result, inputSource, stage, pxr::TfToken("displacement"), material, loadMaterialTextures);
					}
				}
			}
		}
	}

	// Whether a surface shader's input is its displacement, which ReadUsdDisplacement reads.
	bool IsDisplacementInput(const pxr::UsdShadeInput& input, bool isOpenPBRSurface)
	{
		const std::string name = input.GetBaseName().GetString();
		return (isOpenPBRSurface ? NormalizeUsdIdentifier(name) : name) == "displacement";
	}

	void ReadUsdDisplacement(const UsdShadeMaterial& material, const UsdStageRefPtr& stage, bool loadMaterialTextures, MaterialDescription& row)
	{
		const pxr::UsdShadeOutput surface = material.GetSurfaceOutput(pxr::UsdShadeTokens->universalRenderContext);
		if (!surface) return;
		const auto surfaceSources = surface.GetConnectedSources();
		if (surfaceSources.empty()) return;
		std::unordered_map<ResolveCacheKey, ResolvedProducer, ResolveCacheKeyHash> cache;
		const auto shader = ResolveToShaderOutput(pxr::UsdShadeConnectableAPI(surfaceSources[0].source.GetPrim()), surfaceSources[0].sourceName, &cache);
		pxr::TfToken id;
		if (!shader || !shader->shader.GetIdAttr().Get(&id)) return;
		const bool isOpenPBRSurface = IsOpenPBRShaderId(id);
		if (!isOpenPBRSurface && !IsUsdPreviewSurfaceShaderId(id)) return;

		for (const auto& input : shader->shader.GetInputs()) {
			if (!IsDisplacementInput(input, isOpenPBRSurface)) continue;
			const auto sources = input.GetConnectedSources();
			if (sources.empty()) {
				float value = 0.0f;
				if (input.Get(&value) && value != 0.0f) {
					MarkDisplacementEnabled(row, value);
				}
				continue;
			}
			for (const auto& src : sources) {
				const auto producer = ResolveToShaderOutput(pxr::UsdShadeConnectableAPI(src.source.GetPrim()), src.sourceName, &cache);
				if (!producer) continue;
				pxr::TfToken producerId;
				producer->shader.GetIdAttr().Get(&producerId);
				if (producerId == pxr::TfToken("UsdUVTexture")) {
					MarkDisplacementEnabled(row, row.heightMapScale);
					ProcessTexture(row, src, stage, TfToken("displacement"), material, loadMaterialTextures);
				}
				else {
					spdlog::warn("Unsupported displacement producer: {} in material {}", producerId.GetString(), material.GetPrim().GetPath().GetString());
				}
			}
		}
		ProcessDisplacementTerminal(row, material, stage, cache, loadMaterialTextures);
	}

	MaterialDescription ParseUsdShadeMaterial(
		const pxr::UsdShadeMaterial& material,
		const std::string& directory,
		const UsdStageRefPtr& stage,
		bool isUSDZ,
		bool loadMaterialTextures)
	{
		MaterialDescription result;
		
		// Get terminal output
		pxr::UsdShadeOutput surfOut =
			material.GetSurfaceOutput(pxr::UsdShadeTokens->universalRenderContext);
		if (!surfOut) return result;

		// Find the bound surface shader
		auto surfSources = surfOut.GetConnectedSources();
		if (surfSources.empty()) return result;

		// Resolve the surface producer to a shader so we can enumerate its inputs
		std::unordered_map<ResolveCacheKey, ResolvedProducer, ResolveCacheKeyHash> cache;
		auto resolvedSurf = ResolveToShaderOutput(
			pxr::UsdShadeConnectableAPI(surfSources[0].source.GetPrim()),
			surfSources[0].sourceName,
			&cache);

		if (!resolvedSurf) return result;

		pxr::UsdShadeShader surfaceShader = resolvedSurf->shader;

		// Check supported material terminal type, then parse inputs
		pxr::TfToken id;
		if (!surfaceShader.GetIdAttr().Get(&id))
			return result;

		result.name = material.GetPrim().GetName().GetString();
		result.invertNormalGreen = false;
		result.negateNormals = false;
        result.alphaCutoff = 0.0f;

		const bool isPreviewSurface = IsUsdPreviewSurfaceShaderId(id);
		const bool isOpenPBRSurface = IsOpenPBRShaderId(id);
		if (!isPreviewSurface && !isOpenPBRSurface) {
			spdlog::warn("Unsupported surface shader '{}' in material {}", id.GetString(), material.GetPrim().GetPath().GetString());
			return result;
		}

		if (isOpenPBRSurface) {
			result.materialModel = MaterialModel::OpenPBR;
			result.emissiveColor = { 1.0f, 1.0f, 1.0f, 1.0f };
			result.emissive.factor = 0.0f;
		}

		// UsdPreviewSurface inputs beyond the metallic/roughness core (Slab_Implementation_Plan.md P5.3), applied after the
		// loop: the specular workflow, ior and the clearcoat.
		struct PreviewSpecular {
			int useSpecularWorkflow = 0;
			GfVec3f specularColor{ 0.0f, 0.0f, 0.0f };
			float ior = 1.5f;
			float clearcoat = 0.0f;
			float clearcoatRoughness = 0.01f;
			bool clearcoatTextured = false;
		} preview;

		for (auto const& input : surfaceShader.GetInputs()) {
			auto name = input.GetBaseName();
			if (IsDisplacementInput(input, isOpenPBRSurface)) {
				continue; // ReadUsdDisplacement, below
			}

			// Read constants if unconnected
			if (input.GetConnectedSources().empty()) {
				if (isOpenPBRSurface && ApplyOpenPBRConstantInput(result, input)) {
					continue;
				}

				TfToken texName = input.GetBaseName();
				if (texName == TfToken("diffuseColor") && input.GetConnectedSources().empty()) {
					GfVec3f c; input.Get(&c);
					result.diffuseColor = { c[0],c[1],c[2],1.0f };
				}
				else if (texName == TfToken("metallic") && input.GetConnectedSources().empty()) {
					float v; input.Get(&v);
					result.metallic.factor = v;
				}
				else if (texName == TfToken("roughness") && input.GetConnectedSources().empty()) {
					float v; input.Get(&v);
					result.roughness.factor = v;
				}
				else if (texName == TfToken("opacity") && input.GetConnectedSources().empty()) {
					float v; input.Get(&v);
					result.opacity.factor = v;
				}
				else if (texName == TfToken("emissiveColor") && input.GetConnectedSources().empty()) {
					GfVec3f c; input.Get(&c);
					result.emissiveColor = { c[0],c[1],c[2],1.0f };
				}
				else if (isPreviewSurface && texName == TfToken("useSpecularWorkflow")) {
					input.Get(&preview.useSpecularWorkflow);
				}
				else if (isPreviewSurface && texName == TfToken("specularColor")) {
					input.Get(&preview.specularColor);
				}
				else if (isPreviewSurface && texName == TfToken("ior")) {
					input.Get(&preview.ior);
				}
				else if (isPreviewSurface && texName == TfToken("clearcoat")) {
					input.Get(&preview.clearcoat);
				}
				else if (isPreviewSurface && texName == TfToken("clearcoatRoughness")) {
					input.Get(&preview.clearcoatRoughness);
				}
				else if (texName == TfToken("opacityThreshold") && input.GetConnectedSources().empty()) {
					float v; input.Get(&v);
					result.alphaCutoff = v;
				}
				else if (isOpenPBRSurface) {
					// OpenPBR inputs this importer does not parse (subsurface, transmission, thin film, anisotropy, ...): the
					// material renders without them until Phase 6 (Slab_Implementation_Plan.md P5.3), and says so.
					spdlog::warn("USD material {}: OpenPBR input '{}' is not read", material.GetPrim().GetPath().GetString(), name.GetString());
				}
				else {
					spdlog::debug(
						"Unknown input '{}' with no connections in {}",
						name.GetString(),
						isOpenPBRSurface ? "OpenPBR surface" : "UsdPreviewSurface");
				}
				continue;
			}

			if (isPreviewSurface) {
				// The clearcoat textures drive OpenPBR's coat weight and roughness; the specular-workflow colour and ior
				// have no texture slot.
				if (name == TfToken("clearcoat")) {
					name = TfToken("baseCoatWeight");
					preview.clearcoat = 1.0f;
					preview.clearcoatTextured = true;
				}
				else if (name == TfToken("clearcoatRoughness")) {
					name = TfToken("baseCoatRoughness");
					preview.clearcoatRoughness = 1.0f;
				}
				else if (name == TfToken("specularColor") || name == TfToken("ior") || name == TfToken("useSpecularWorkflow")) {
					spdlog::warn("USD material {}: a connected UsdPreviewSurface '{}' is not read; its default applies",
						material.GetPrim().GetPath().GetString(), name.GetString());
					continue;
				}
			}

			// For each connection, normalize to the real producer shader
			for (auto const& src : input.GetConnectedSources()) {

				auto r = ResolveToShaderOutput(
					pxr::UsdShadeConnectableAPI(src.source.GetPrim()),
					src.sourceName,
					&cache);

				if (!r) continue;

				pxr::TfToken prodId;
				r->shader.GetIdAttr().Get(&prodId);

				const std::optional<pxr::TfToken> legacyTextureName =
					isOpenPBRSurface ? MapOpenPBRInputToLegacyTextureSlot(name) : std::optional<pxr::TfToken>(name);

				if (prodId == pxr::TfToken("UsdUVTexture")) {
					if (!legacyTextureName.has_value()) {
						spdlog::warn("Unsupported OpenPBR texture input '{}' in material {}", name.GetString(), material.GetPrim().GetPath().GetString());
						continue;
					}
					ProcessTexture(result, src, stage, *legacyTextureName, material, loadMaterialTextures);
				}
				else if (prodId == pxr::TfToken("UsdPrimvarReader_float2")) {
					if (legacyTextureName.has_value()) {
						if (TextureAndConstant* textureBinding = FindTextureBinding(result, *legacyTextureName)) {
							textureBinding->uvSetName = ProcessUVReader(r);
						}
					}
					else if (isOpenPBRSurface) {
						spdlog::warn("Unsupported OpenPBR primvar input '{}' in material {}", name.GetString(), material.GetPrim().GetPath().GetString());
					}
				}
				else {
					spdlog::warn("Unsupported shader producer: {} in material {}", prodId.GetString(), material.GetPrim().GetPath().GetString());
				}
			}
		}

        ReadUsdDisplacement(material, stage, loadMaterialTextures, result);

		//Post-process to assign 1.0 to undefined factors with a valid texture
		ForEachMaterialTextureBinding(result, [](TextureAndConstant& binding) {
			if (binding.texture && !binding.factor.HasValue()) {
				binding.factor = 1.0f; // Unlike glTF, USD does not require a factor to be set if a texture is present
			}
		});

		ApplyBrniflyMaterialMetadata(result, material.GetPrim());
		PromoteParallaxHeightSourceFromBaseColor(result, stage, loadMaterialTextures);
		LoadSourcePathTextures(result, stage, loadMaterialTextures);

		ForEachMaterialTextureBinding(result, [](TextureAndConstant& binding) {
			if (binding.texture && !binding.factor.HasValue()) {
				binding.factor = 1.0f;
			}
		});

		if (isPreviewSurface) {
			// UsdPreviewSurface (OpenUSD's specification and Storm's previewSurface.glslfx): the metallic workflow's
			// dielectric F0 is ((1 - ior) / (1 + ior))^2; the specular workflow takes specularColor as F0, diffuseColor as the
			// diffuse, and ignores metallic. F90 follows F0 (SlabF90FromF0) rather than Storm's white.
			if (preview.useSpecularWorkflow != 0) {
				result.resolvedSpecularF0 = {
					std::clamp(preview.specularColor[0], 0.0f, 1.0f),
					std::clamp(preview.specularColor[1], 0.0f, 1.0f),
					std::clamp(preview.specularColor[2], 0.0f, 1.0f) };
				result.metallic.factor = 0.0f;
				result.metallic.texture = nullptr;
				result.metallic.sourcePath.clear();
			}
			else {
				const float ior = (std::max)(preview.ior, 1.0f);
				const float f = (ior - 1.0f) / (ior + 1.0f);
				result.resolvedSpecularF0 = { f * f, f * f, f * f };
			}
			// clearcoat / clearcoatRoughness: an untinted coat of IOR 1.5 (Storm's F0 0.04), OpenPBR's coat.
			if (preview.clearcoat > 0.0f) {
				result.openPBR = TranslateLegacyMaterialDescriptionToOpenPBR(result);
				result.materialModel = MaterialModel::OpenPBR;
				result.openPBR.coatWeight = std::clamp(preview.clearcoat, 0.0f, 1.0f);
				result.openPBR.coatRoughness = std::clamp(preview.clearcoatRoughness, 0.0f, 1.0f);
				result.openPBR.coatIor = 1.5f;
				result.openPBR.coatColor = { 1.0f, 1.0f, 1.0f };
			}
		}

        spdlog::debug(
            "USD material '{}' displacement: enabled={}, hasHeightMap={}, scale={}, range=[{}, {}]",
            result.name,
            result.enableGeometricDisplacement,
            result.heightMap.texture != nullptr,
            result.heightMapScale,
            result.geometricDisplacementMin,
            result.geometricDisplacementMax);

		return result;
	}

	void LoadMaterialGraphSourceTextures(MaterialGraphSource& source, const UsdStageRefPtr& stage, bool loadMaterialTextures)
	{
		if (!loadMaterialTextures) {
			return;
		}
		// One asset per file. A file that is read both as sRGB and as data loads as data, and the program decodes the sRGB reads.
		const auto readAsData = [](const auto& images, const std::string& file) {
			return std::any_of(images.begin(), images.end(), [&](const auto& image) { return image.file == file && !image.srgb; });
		};
		// Data keeps every channel (a normal map, a packed map) unless only red is read.
		const auto load = [&](const std::string& file, bool srgb, bool redOnly, std::uint8_t alphaCoverageReference) {
			if (source.textures.contains(file)) {
				return;
			}
			if (auto texture = LoadUsdTextureAsset(file, stage, srgb ? TextureSemantic::OpenPBRColor : TextureSemantic::OpenPBRScalar, srgb,
					NormalMapConvention::DirectX, !srgb && !redOnly, false, alphaCoverageReference)) {
				source.textures.emplace(file, std::move(texture));
			}
		};
		if (source.kind == MaterialGraphSourceKind::Network) {
			const std::vector<MaterialNetworkImage> images = MaterialNetworkImages(source.network);
			for (const MaterialNetworkImage& image : images) {
				load(image.file, !readAsData(images, image.file), image.redOnly, image.alphaCoverageReference);
			}
		}
		else if (source.kind == MaterialGraphSourceKind::Document) {
			const br::materials::MaterialDocumentGraph document = br::materials::LoadMaterialDocument(source.document, source.documentMaterial);
			if (!document.graph) {
				spdlog::warn("USD material document '{}' ({}): {}", source.document, source.documentMaterial, document.error);
				return;
			}
			const std::vector<br::materials::MaterialGraphImage> images = br::materials::MaterialGraphImages(*document.graph);
			for (const br::materials::MaterialGraphImage& image : images) {
				load(image.file, !readAsData(images, image.file), false, 0u);
			}
		}
	}

	void ReadUsdMaterialSource(const UsdShadeMaterial& material, const UsdStageRefPtr& stage, bool loadMaterialTextures, MaterialTemplateRecord& record)
	{
		const auto materialPath = material.GetPrim().GetPath().GetString();
		ZoneScopedN("USDLoader::ProcessMaterial::ReadMaterialNetwork");
		std::string why;
		if (std::optional<MaterialGraphSource> network = ReadMaterialNetwork(material, &why)) {
			auto source = std::make_shared<MaterialGraphSource>(std::move(*network));
			LoadMaterialGraphSourceTextures(*source, stage, loadMaterialTextures);
			if (source->kind == MaterialGraphSourceKind::Document) {
				// A document's geompropvalue reads become streams as a network's do.
				for (std::string& stream : br::materials::MaterialDocumentStreams(source->document, source->documentMaterial)) {
					if (std::find(record.referencedUvSetNames.begin(), record.referencedUvSetNames.end(), stream) == record.referencedUvSetNames.end() &&
						std::find(record.referencedStreamNames.begin(), record.referencedStreamNames.end(), stream) == record.referencedStreamNames.end()) {
						record.referencedStreamNames.push_back(std::move(stream));
					}
				}
			}
			if (source->kind == MaterialGraphSourceKind::Network) {
				// The mesh's texture sets, in BuildMaterialUvSetDescriptors' order.
				std::vector<std::string> uvSets = record.referencedUvSetNames;
				if (std::find(uvSets.begin(), uvSets.end(), "st") == uvSets.end()) uvSets.push_back("st");
				BindNetworkUvSets(source->network, uvSets);
				for (std::string& stream : MaterialNetworkStreams(source->network)) {
					if (stream != "st" && std::find(record.referencedUvSetNames.begin(), record.referencedUvSetNames.end(), stream) ==
						record.referencedUvSetNames.end()) {
						record.referencedStreamNames.push_back(std::move(stream));
					}
				}
			}
			if (source->displacement) {
				if (const auto displacement = ReadMaterialNetworkDisplacement(material)) ApplyMaterialNetworkDisplacement(*displacement, record.desc);
			}
			if (record.desc.name.empty()) record.desc.name = material.GetPrim().GetName().GetString();
			spdlog::debug("USD material {}: {} source", materialPath, source->kind == MaterialGraphSourceKind::Network ? "network" : "document");
			record.graphSource = std::move(source);
		} else if (!why.empty()) {
			spdlog::warn("USD material {}: keeps its description: {}", materialPath, why);
		}
	}
}
