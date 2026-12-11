#include "Assets/Textures/Streaming/TextureStreamingManager.h"
#include "Integrations/Materials/Store/MaterialManager.h"
#include "Assets/Textures/TextureFactory.h"
#include "Runtime/Resources/ResourceManager.h"

#include "Integrations/Materials/Store/MaterialOwnershipGuards.h"
#include "../generated/BuiltinResources.h"
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include "BasicRenderer/Assets/MaterialTextureStreaming.h"
#include "Runtime/GraphIntegration/Resolvers/ResourceGroupResolver.h"
#include "Resources/DynamicResource.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Integrations/Materials/Store/MaterialStateArtifacts.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Assets/Textures/Streaming/TextureBindingArtifacts.h"
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>
#include "Render/Runtime/IUploadService.h"
#include "Render/Runtime/IDescriptorService.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_set>

#include <BasicTelemetry/Tracy.h>
#include <Materials/Materials.h>
#include <SlabCore/MaterialCompiler.h>
#include <SlabCore/MaterialCoverage.h>
#include <SlabCore/MaterialLibrary.h>
#include <SlabCore/MaterialProviders.h>
#include "Integrations/Materials/MaterialDescriptionGraph.h"
#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"
#include "BasicRenderer/Assets/Material.h"

namespace {
	constexpr uint32_t kTextureStreamingFlagEligible = 1u << 0;
	constexpr uint32_t kTextureStreamingFlagEnabled = 1u << 1;
	constexpr uint32_t kTextureStreamingFeedbackUnused = 0xffffffffu;
	constexpr std::string_view kTextureStreamingFeedbackReadbackAnchorPass = "MenuRenderPass";
	constexpr bool kEnableMaterialStateGraph = true;

	// BR_MATERIAL_PROGRAMS (default on): content materials the library function covers are evaluated by compiled programs
	// (docs/material/Materials_Cutover.md stage 2). 0 keeps every material on its variant's bin.
	bool MaterialProgramsEnabled() {
		static const bool enabled = [] {
			char* value = nullptr;
			size_t length = 0;
			bool on = true;
			if (_dupenv_s(&value, &length, "BR_MATERIAL_PROGRAMS") == 0 && value != nullptr) {
				on = !(value[0] == '0' || value[0] == 'f' || value[0] == 'F' || value[0] == 'n' || value[0] == 'N');
			}
			std::free(value);
			return on;
		}();
		return enabled;
	}

	// BR_MATERIAL_PROGRAMS_ALLOW_GAPS (test only, OP5 stage 3f): a comma list of gap names (DescribeDescriptionGraphGaps:
	// additional_textures, ...) whose materials are bound to programs anyway, without the gap's feature. Lets a gate reach
	// materials before stage 4 closes their gaps (Height closed in 4c, ObjectTriplanar in 4d, GlintFootprint in 4g).
	uint32_t AllowedContentGaps() {
		static const uint32_t allowed = [] {
			char* value = nullptr;
			size_t length = 0;
			uint32_t gaps = 0;
			if (_dupenv_s(&value, &length, "BR_MATERIAL_PROGRAMS_ALLOW_GAPS") == 0 && value != nullptr) {
				const std::string list = std::string(",") + value + ",";
				for (uint32_t bit = 0; bit < 32u; ++bit) {
					const std::string name = br::materials::DescribeDescriptionGraphGaps(1u << bit);
					if (!name.empty() && list.find("," + name + ",") != std::string::npos) gaps |= 1u << bit;
				}
				spdlog::warn("Material programs: BR_MATERIAL_PROGRAMS_ALLOW_GAPS binds materials with gaps '{}' (test only)",
					br::materials::DescribeDescriptionGraphGaps(gaps));
			}
			std::free(value);
			return gaps;
		}();
		return allowed;
	}

	// BR_MATERIAL_PROGRAMS_SKIP_TRIPLANAR (test only, OP5 stage 4d): object triplanar materials stay on their variant's bin,
	// as before 4d, so a gate can compare triplanar through programs against the fixed path with everything else equal.
	bool SkipTriplanarPrograms() {
		static const bool skip = [] {
			char* value = nullptr;
			size_t length = 0;
			const bool on = _dupenv_s(&value, &length, "BR_MATERIAL_PROGRAMS_SKIP_TRIPLANAR") == 0 && value != nullptr && value[0] == '1';
			std::free(value);
			if (on) spdlog::warn("Material programs: BR_MATERIAL_PROGRAMS_SKIP_TRIPLANAR keeps object triplanar materials on the old path (test only)");
			return on;
		}();
		return skip;
	}

	const std::string& MaterialTextureTraceFilter() {
		static const std::string filter = [] {
			char* value = nullptr;
			size_t valueLength = 0;
			if (_dupenv_s(&value, &valueLength, "SARP_MATERIAL_TEXTURE_TRACE_FILTER") != 0 ||
				value == nullptr) {
				std::free(value);
				return std::string{};
			}
			std::string result(value);
			std::free(value);
			std::ranges::transform(result, result.begin(), [](unsigned char ch) {
				return static_cast<char>(std::tolower(ch));
			});
			return result;
		}();
		return filter;
	}

	bool ShouldTraceMaterialTexture(std::string_view identifier) {
		const auto& filter = MaterialTextureTraceFilter();
		if (filter.empty() || identifier.empty()) {
			return false;
		}
		std::string normalized(identifier);
		std::ranges::transform(normalized, normalized.begin(), [](unsigned char ch) {
			return static_cast<char>(std::tolower(ch));
		});
		return normalized.find(filter) != std::string::npos;
	}

	const std::wstring& MaterialTextureReadbackPath() {
		static const std::wstring path = [] {
			wchar_t* value = nullptr;
			size_t valueLength = 0;
			if (_wdupenv_s(&value, &valueLength, L"SARP_MATERIAL_TEXTURE_READBACK_PATH") != 0 ||
				value == nullptr) {
				std::free(value);
				return std::wstring{};
			}
			std::wstring result(value);
			std::free(value);
			return result;
		}();
		return path;
	}

	const std::wstring& MaterialTextureLateReadbackPath() {
		static const std::wstring path = [] {
			wchar_t* value = nullptr;
			size_t valueLength = 0;
			if (_wdupenv_s(&value, &valueLength, L"SARP_MATERIAL_TEXTURE_LATE_READBACK_PATH") != 0 ||
				value == nullptr) {
				std::free(value);
				return std::wstring{};
			}
			std::wstring result(value);
			std::free(value);
			return result;
		}();
		return path;
	}

	uint64_t ComputeTextureResidentBytes(const org::TextureDescription& desc) {
		uint64_t totalBytes = 0;
		for (const org::ImageDimensions& dims : desc.imageDimensions) {
			totalBytes += dims.slicePitch;
		}
		return totalBytes;
	}

	TextureStreamingGPUInfo BuildTextureStreamingGPUInfo(const TextureAsset& texture) {
		const TextureStreamingState& state = texture.GetStreamingState();
		TextureStreamingGPUInfo info = {};
		if (state.eligible) {
			info.flags |= kTextureStreamingFlagEligible;
		}
		if (state.enabled) {
			info.flags |= kTextureStreamingFlagEnabled;
		}
		info.totalMipCount = state.residency.totalMipCount;
		info.residentTopMip = state.residency.residentTopMip;
		info.residentMipCount = state.residency.residentMipCount;
		info.fullWidth = texture.GetFullMip0Width();
		info.fullHeight = texture.GetFullMip0Height();
		info.requestedTopMip = state.requestedTopMip;
		info.pendingTopMip = state.pendingTopMip;
		info.bindingRevisionLo = static_cast<uint32_t>(state.bindingRevision & 0xffffffffull);
		info.bindingRevisionHi = static_cast<uint32_t>(state.bindingRevision >> 32u);
		return info;
	}

	PerMaterialOpenPBRCB BuildOpenPBRMaterialData(
		const Material& material,
		org::runtime::IDescriptorService& descriptorService,
		const MaterialTextureFallbacks& fallbacks) {
		// A texture without a published image binds the white fallback: until then it samples 1, as with no texture, and
		// once published the shader resolves the image through the texture's streaming row.
		const auto boundIndex = [&](const std::shared_ptr<org::PixelBuffer>& image) {
			if (image) return image->GetSRVInfo(0).slot.index;
			if (fallbacks.white == MaterialTextureFallbacks::kUnset) {
				throw std::logic_error("MaterialManager: an OpenPBR texture has no image, and no fallback textures exist");
			}
			return fallbacks.white;
		};
		const OpenPBRMaterialParameters& materialParameters = material.GetOpenPBRMaterial();
		const OpenPBRTextureBindings& textures = material.GetOpenPBRTextures();
		constexpr uint32_t kInvalidDescriptor = std::numeric_limits<uint32_t>::max();
		constexpr uint32_t kInvalidStreamingTextureID = 0u;
		PerMaterialOpenPBRCB result = {};
		result.baseWeight = materialParameters.baseWeight;
		result.baseColor = materialParameters.baseColor;
		result.baseDiffuseRoughness = materialParameters.baseDiffuseRoughness;
		result.baseMetalness = materialParameters.baseMetalness;
		result.subsurfaceWeight = materialParameters.subsurfaceWeight;
		result.subsurfaceRadius = materialParameters.subsurfaceRadius;
		result.subsurfaceColor = materialParameters.subsurfaceColor;
		result.subsurfaceScatterAnisotropy = materialParameters.subsurfaceScatterAnisotropy;
		result.subsurfaceRadiusScale = materialParameters.subsurfaceRadiusScale;
		result.specularWeight = materialParameters.specularWeight;
		result.specularColor = materialParameters.specularColor;
		result.specularRoughness = materialParameters.specularRoughness;
		result.specularRoughnessAnisotropy = materialParameters.specularRoughnessAnisotropy;
		result.specularIor = materialParameters.specularIor;
		result.specularAnisotropyRotationCosSin = materialParameters.specularAnisotropyRotationCosSin;
		result.coatWeight = materialParameters.coatWeight;
		result.coatColor = materialParameters.coatColor;
		result.coatRoughness = materialParameters.coatRoughness;
		result.coatRoughnessAnisotropy = materialParameters.coatRoughnessAnisotropy;
		result.coatIor = materialParameters.coatIor;
		result.coatDarkening = materialParameters.coatDarkening;
		result.coatAnisotropyRotationCosSin = materialParameters.coatAnisotropyRotationCosSin;
		result.fuzzWeight = materialParameters.fuzzWeight;
		result.fuzzColor = materialParameters.fuzzColor;
		result.fuzzRoughness = materialParameters.fuzzRoughness;
		result.transmissionWeight = materialParameters.transmissionWeight;
		result.transmissionColor = materialParameters.transmissionColor;
		result.transmissionDepth = materialParameters.transmissionDepth;
		result.transmissionScatter = materialParameters.transmissionScatter;
		result.transmissionScatterAnisotropy = materialParameters.transmissionScatterAnisotropy;
		result.transmissionDispersionScale = materialParameters.transmissionDispersionScale;
		result.transmissionDispersionAbbeNumber = materialParameters.transmissionDispersionAbbeNumber;
		result.thinFilmWeight = materialParameters.thinFilmWeight;
		result.thinFilmThickness = materialParameters.thinFilmThickness;
		result.thinFilmIor = materialParameters.thinFilmIor;
		result.emissionLuminance = materialParameters.emissionLuminance;
		result.emissionColor = materialParameters.emissionColor;
		result.geometryOpacity = materialParameters.geometryOpacity;
		result.geometryThinWalled = materialParameters.geometryThinWalled ? 1u : 0u;

		auto initializeColorTextureMetadata = [&](const TextureAndConstant& binding,
			uint32_t& textureIndex,
			uint32_t& samplerIndex,
			DirectX::XMUINT4& channels,
			uint32_t& uvSetIndex,
			uint32_t& streamingTextureID) {
			textureIndex = kInvalidDescriptor;
			samplerIndex = kInvalidDescriptor;
			uvSetIndex = binding.uvSetIndex;
			streamingTextureID = kInvalidStreamingTextureID;
			channels = DirectX::XMUINT4(0u, 1u, 2u, 3u);

			if (binding.texture == nullptr) {
				return;
			}

			textureIndex = boundIndex(binding.texture->ImagePtr());
			samplerIndex = binding.texture->SamplerDescriptorIndex(descriptorService);
			streamingTextureID = IsMaterialTextureStreamingEnabledSetting() ? binding.texture->GetStreamingTextureID() : kInvalidStreamingTextureID;
			if (binding.channels.size() > 0u) channels.x = binding.channels[0];
			if (binding.channels.size() > 1u) channels.y = binding.channels[1];
			if (binding.channels.size() > 2u) channels.z = binding.channels[2];
			if (binding.channels.size() > 3u) channels.w = binding.channels[3];
		};

		auto initializeScalarTextureMetadata = [&](const TextureAndConstant& binding,
			uint32_t& textureIndex,
			uint32_t& samplerIndex,
			uint32_t& channel,
			uint32_t& uvSetIndex,
			uint32_t& streamingTextureID) {
			textureIndex = kInvalidDescriptor;
			samplerIndex = kInvalidDescriptor;
			channel = 0u;
			uvSetIndex = binding.uvSetIndex;
			streamingTextureID = kInvalidStreamingTextureID;

			if (binding.texture == nullptr) {
				return;
			}

			textureIndex = boundIndex(binding.texture->ImagePtr());
			samplerIndex = binding.texture->SamplerDescriptorIndex(descriptorService);
			streamingTextureID = IsMaterialTextureStreamingEnabledSetting() ? binding.texture->GetStreamingTextureID() : kInvalidStreamingTextureID;
			if (!binding.channels.empty()) {
				channel = binding.channels[0];
			}
		};

		initializeColorTextureMetadata(textures.coatColor,
			result.coatColorTextureIndex,
			result.coatColorSamplerIndex,
			result.coatColorChannels,
			result.coatColorUvSetIndex,
			result.coatColorStreamingTextureID);
		initializeScalarTextureMetadata(textures.coatWeight,
			result.coatWeightTextureIndex,
			result.coatWeightSamplerIndex,
			result.coatWeightChannel,
			result.coatWeightUvSetIndex,
			result.coatWeightStreamingTextureID);
		initializeScalarTextureMetadata(textures.coatRoughness,
			result.coatRoughnessTextureIndex,
			result.coatRoughnessSamplerIndex,
			result.coatRoughnessChannel,
			result.coatRoughnessUvSetIndex,
			result.coatRoughnessStreamingTextureID);
		initializeColorTextureMetadata(textures.fuzzColor,
			result.fuzzColorTextureIndex,
			result.fuzzColorSamplerIndex,
			result.fuzzColorChannels,
			result.fuzzColorUvSetIndex,
			result.fuzzColorStreamingTextureID);
		initializeScalarTextureMetadata(textures.fuzzWeight,
			result.fuzzWeightTextureIndex,
			result.fuzzWeightSamplerIndex,
			result.fuzzWeightChannel,
			result.fuzzWeightUvSetIndex,
			result.fuzzWeightStreamingTextureID);
		initializeScalarTextureMetadata(textures.fuzzRoughness,
			result.fuzzRoughnessTextureIndex,
			result.fuzzRoughnessSamplerIndex,
			result.fuzzRoughnessChannel,
			result.fuzzRoughnessUvSetIndex,
			result.fuzzRoughnessStreamingTextureID);
		return result;
	}

	// The material's binding span entries, unsorted (P3.3): the OpenPBR row's coat/fuzz textures, as the row names them,
	// then the program textures (MaterialDescription::additionalTextures), bound the way the row binds its own.
	std::vector<::materials::MaterialBindingSpanEntry> BuildMaterialBindingEntries(
		const Material& material,
		const PerMaterialOpenPBRCB& openPbr,
		org::runtime::IDescriptorService& descriptorService,
		const MaterialTextureFallbacks& fallbacks) {
		using ::materials::MaterialBindingRole;
		using ::materials::MaterialBindingSpanEntry;
		using ::materials::PackMaterialBindingRole;
		constexpr uint32_t kInvalidDescriptor = std::numeric_limits<uint32_t>::max();
		std::vector<MaterialBindingSpanEntry> entries;
		const auto addRow = [&](MaterialBindingRole role, uint32_t textureIndex, uint32_t samplerIndex, uint32_t streamingID,
			uint32_t uvSet, uint32_t channels) {
			if (textureIndex == kInvalidDescriptor || samplerIndex == kInvalidDescriptor) return;
			entries.push_back({ textureIndex, samplerIndex, streamingID,
				PackMaterialBindingRole(static_cast<uint32_t>(role), uvSet, channels) });
		};
		const auto colorChannels = [](const DirectX::XMUINT4& c) {
			const uint32_t channels[4] = { c.x, c.y, c.z, c.w };
			return ::materials::PackMaterialBindingChannels(channels);
		};
		const auto scalarChannel = [](uint32_t c) {
			const uint32_t channels[1] = { c };
			return ::materials::PackMaterialBindingChannels(channels);
		};
		addRow(MaterialBindingRole::CoatColor, openPbr.coatColorTextureIndex, openPbr.coatColorSamplerIndex,
			openPbr.coatColorStreamingTextureID, openPbr.coatColorUvSetIndex, colorChannels(openPbr.coatColorChannels));
		addRow(MaterialBindingRole::CoatWeight, openPbr.coatWeightTextureIndex, openPbr.coatWeightSamplerIndex,
			openPbr.coatWeightStreamingTextureID, openPbr.coatWeightUvSetIndex, scalarChannel(openPbr.coatWeightChannel));
		addRow(MaterialBindingRole::CoatRoughness, openPbr.coatRoughnessTextureIndex, openPbr.coatRoughnessSamplerIndex,
			openPbr.coatRoughnessStreamingTextureID, openPbr.coatRoughnessUvSetIndex, scalarChannel(openPbr.coatRoughnessChannel));
		addRow(MaterialBindingRole::FuzzColor, openPbr.fuzzColorTextureIndex, openPbr.fuzzColorSamplerIndex,
			openPbr.fuzzColorStreamingTextureID, openPbr.fuzzColorUvSetIndex, colorChannels(openPbr.fuzzColorChannels));
		addRow(MaterialBindingRole::FuzzWeight, openPbr.fuzzWeightTextureIndex, openPbr.fuzzWeightSamplerIndex,
			openPbr.fuzzWeightStreamingTextureID, openPbr.fuzzWeightUvSetIndex, scalarChannel(openPbr.fuzzWeightChannel));
		addRow(MaterialBindingRole::FuzzRoughness, openPbr.fuzzRoughnessTextureIndex, openPbr.fuzzRoughnessSamplerIndex,
			openPbr.fuzzRoughnessStreamingTextureID, openPbr.fuzzRoughnessUvSetIndex, scalarChannel(openPbr.fuzzRoughnessChannel));
		for (const auto& additional : material.GetAdditionalTextures()) {
			const auto& binding = additional.binding;
			if (!binding.texture) continue;
			if (additional.role < ::materials::kMaterialBindingRoleFirstAdditional ||
				additional.role >= ::materials::kMaterialBindingRoleCount) {
				spdlog::warn("MaterialManager: material '{}' binds a program texture at role {}, outside [{}, {}); dropped",
					material.GetName(), additional.role, ::materials::kMaterialBindingRoleFirstAdditional,
					::materials::kMaterialBindingRoleCount);
				continue;
			}
			const auto image = binding.texture->ImagePtr();
			if (!image && fallbacks.white == MaterialTextureFallbacks::kUnset) {
				throw std::logic_error("MaterialManager: a program texture has no image, and no fallback textures exist");
			}
			entries.push_back({ image ? image->GetSRVInfo(0).slot.index : fallbacks.white,
				binding.texture->SamplerDescriptorIndex(descriptorService),
				IsMaterialTextureStreamingEnabledSetting() ? binding.texture->GetStreamingTextureID() : 0u,
				PackMaterialBindingRole(additional.role, binding.uvSetIndex,
					::materials::PackMaterialBindingChannels(binding.channels)) });
		}
		return entries;
	}

	PerMaterialEvalCB BuildMaterialEvalData(const Material& material) {
		const PerMaterialCB& base = material.GetData();
		PerMaterialEvalCB result = {};
		result.materialFlags = base.materialFlags;
		result.baseColorTextureIndex = base.baseColorTextureIndex;
		result.baseColorSamplerIndex = base.baseColorSamplerIndex;
		result.normalTextureIndex = base.normalTextureIndex;
		result.normalSamplerIndex = base.normalSamplerIndex;
		result.metallicTextureIndex = base.metallicTextureIndex;
		result.metallicSamplerIndex = base.metallicSamplerIndex;
		result.roughnessTextureIndex = base.roughnessTextureIndex;
		result.roughnessSamplerIndex = base.roughnessSamplerIndex;
		result.emissiveTextureIndex = base.emissiveTextureIndex;
		result.emissiveSamplerIndex = base.emissiveSamplerIndex;
		result.aoMapIndex = base.aoMapIndex;
		result.aoSamplerIndex = base.aoSamplerIndex;
		result.heightMapIndex = base.heightMapIndex;
		result.heightSamplerIndex = base.heightSamplerIndex;
		result.opacityTextureIndex = base.opacityTextureIndex;
		result.opacitySamplerIndex = base.opacitySamplerIndex;
		result.metallicFactor = base.metallicFactor;
		result.roughnessFactor = base.roughnessFactor;
		result.heightMapScale = base.heightMapScale;
		result.alphaCutoff = base.alphaCutoff;
		result.geometricDisplacementMin = base.geometricDisplacementMin;
		result.geometricDisplacementMax = base.geometricDisplacementMax;
		result.geometricDisplacementEnabled = base.geometricDisplacementEnabled;
		result.baseColorFactor = base.baseColorFactor;
		result.emissiveFactor = base.emissiveFactor;
		result.baseColorChannels = base.baseColorChannels;
		result.normalChannels = base.normalChannels;
		result.terrainSetIndex = base.terrainSetIndex;
		result.aoChannel = base.aoChannel;
		result.heightChannel = base.heightChannel;
		result.metallicChannel = base.metallicChannel;
		result.roughnessChannel = base.roughnessChannel;
		result.emissiveChannels = base.emissiveChannels;
		result.openPBRMaterialDataIndex = base.openPBRMaterialDataIndex;
		result.baseColorUvSetIndex = base.baseColorUvSetIndex;
		result.normalUvSetIndex = base.normalUvSetIndex;
		result.metallicUvSetIndex = base.metallicUvSetIndex;
		result.roughnessUvSetIndex = base.roughnessUvSetIndex;
		result.emissiveUvSetIndex = base.emissiveUvSetIndex;
		result.aoUvSetIndex = base.aoUvSetIndex;
		result.heightUvSetIndex = base.heightUvSetIndex;
		result.opacityUvSetIndex = base.opacityUvSetIndex;
		result.baseColorStreamingTextureID = base.baseColorStreamingTextureID;
		result.normalStreamingTextureID = base.normalStreamingTextureID;
		result.metallicStreamingTextureID = base.metallicStreamingTextureID;
		result.roughnessStreamingTextureID = base.roughnessStreamingTextureID;
		result.emissiveStreamingTextureID = base.emissiveStreamingTextureID;
		result.aoStreamingTextureID = base.aoStreamingTextureID;
		result.heightStreamingTextureID = base.heightStreamingTextureID;
		result.opacityStreamingTextureID = base.opacityStreamingTextureID;
		result.reyesUvDensity = base.reyesUvDensity;
		result.objectSurfaceTexelDensity = base.objectSurfaceTexelDensity;
		result.objectSurfaceSamplingMode = base.objectSurfaceSamplingMode;
		result.sourceMaterialId = base.sourceMaterialId;
		result.semanticFamily = base.semanticFamily;
		result.surfaceFlags = base.surfaceFlags;
		result.glintParameters = base.glintParameters;
		result.glintEnabled = base.glintEnabled;
		result.diagnosticReason = base.diagnosticReason;
		result.uvTransformLinearDelta = base.uvTransformLinearDelta;
		result.uvTransformOffset = base.uvTransformOffset;
		return result;
	}

	std::vector<std::shared_ptr<org::Resource>> CollectMaterialTextureResources(const Material& material) {
		std::vector<std::shared_ptr<org::Resource>> textures;
		std::unordered_set<uint64_t> seenResourceIds;

		material.ForEachReferencedTexture([&](const std::shared_ptr<TextureAsset>& texture) {
			std::shared_ptr<org::Resource> image = texture ? texture->ImagePtr() : nullptr;
			if (!image) {
				return;
			}

			if (seenResourceIds.insert(image->GetGlobalResourceID()).second) {
				textures.push_back(std::move(image));
			}
		});

		return textures;
	}

	std::vector<std::shared_ptr<TextureAsset>> CollectMaterialTextureAssets(const Material& material) {
		std::vector<std::shared_ptr<TextureAsset>> textures;
		std::unordered_set<uint32_t> seenStreamingIds;
		// BR_TEST_REYES_ANY_HEIGHT's atlas is the material's own height map, streamed like any other texture.
		const auto externallyStreamedHeightAtlas = material.IsObjectReyesAtlasHeightMaterial() && !TestReyesAnyHeight()
			? material.GetHeightMapTexture()
			: nullptr;
		material.ForEachReferencedTexture([&](const std::shared_ptr<TextureAsset>& texture) {
			if (!texture || texture == externallyStreamedHeightAtlas) {
				return;
			}

			const uint32_t streamingTextureID = texture->GetStreamingTextureID();
			if (streamingTextureID != 0u && !seenStreamingIds.insert(streamingTextureID).second) {
				return;
			}

			textures.push_back(texture);
		});
		return textures;
	}

	template <typename T>
	bool BytewiseEqual(const T& lhs, const T& rhs) {
		return std::memcmp(&lhs, &rhs, sizeof(T)) == 0;
	}
}

// See MaterialOwnershipGuards.h for the two rules these enforce.
using MaterialAcceptanceScope = br::materials::AcceptanceScope;
using RegistryLock = br::materials::RegistryLock;

namespace {
	bool OnMaterialAcceptanceDomain() { return br::materials::OnMaterialAcceptance(); }

	void AssertOnMaterialAcceptance(const char* what) {
		br::materials::RequireAcceptanceDomain(what);
	}
}

void MaterialManager::PostMaterialMutation(std::function<void()> mutation) {
	if (!mutation) return;
	// Applied in post order at the head of the next acceptance task, so a
	// producer's mutations land in the order it issued them.
	m_postedMaterialMutations.push(std::move(mutation));
	ScheduleDirtyMaterialFlush();
}

void MaterialManager::DrainPostedMaterialMutations() {
	AssertOnMaterialAcceptance("DrainPostedMaterialMutations");
	// Must be called only from an acceptance task entry point, never while
	// m_registryMutex is held: the mutations below take that lock themselves
	// (a posted first use flushes the material, which allocates a slot).
	br::materials::RequireRegistryLockNotHeld(
		"posted material mutations drained while the registry lock is held");
	//
	// Signature resets first: a slot the registry just recycled must read as
	// having no uploaded row before any dirty material that now owns it is
	// flushed.
	unsigned int slot = 0;
	while (m_slotsNeedingSignatureReset.try_pop(slot)) {
		if (slot >= m_materialUploadSignatures.size()) {
			m_materialUploadSignatures.resize(static_cast<std::size_t>(slot) + 1u);
		}
		m_materialUploadSignatures[slot].valid = false;
		if (slot < m_slotCoverage.size()) m_slotCoverage[slot] = {};
	}
	std::function<void()> mutation;
	while (m_postedMaterialMutations.try_pop(mutation)) {
		if (mutation) mutation();
	}
}

// TODO: Use LazyDynamicStructuredBuffer and active indices buffer like draw calls? Would reduce number of no-op indirect arguments
MaterialManager::MaterialManager() {
	m_snapshotCommitScope = TaskSchedulerManager::GetInstance().CreateScope(
		"MaterialManager::SnapshotCommit");
	auto& rm = ::ResourceManager::GetInstance();

	m_materialBufferCapacity = kInitialMaterialBufferCapacity;
	m_materialBaseJournal.Initialize({}, 0, m_materialBufferCapacity);
	m_materialEvalJournal.Initialize({}, 0, m_materialBufferCapacity);
	m_materialOpenPbrJournal.Initialize({}, 0, m_materialBufferCapacity);
	m_materialSlabJournal.Initialize({}, 0, m_materialBufferCapacity);
	m_materialCoverageJournal.Initialize({}, 0, m_materialBufferCapacity);
	{
		// Row 0 of the binding span table is reserved (offset 0: no span), so the table is never empty.
		const ::materials::MaterialBindingSpanEntry reserved{};
		m_materialBindingSpanJournal.Initialize(std::as_bytes(std::span(&reserved, 1)), 1, m_bindingSpanCapacity);
	}
	auto startupBase = DynamicStructuredBuffer<PerMaterialCB>::CreateShared(1, "StartupFallback::PerMaterialDataBuffer", true);
	auto startupEval = DynamicStructuredBuffer<PerMaterialEvalCB>::CreateShared(1, "StartupFallback::PerMaterialEvalDataBuffer", true);
	auto startupOpenPbr = DynamicStructuredBuffer<PerMaterialOpenPBRCB>::CreateShared(1, "StartupFallback::PerMaterialOpenPBRDataBuffer", true);
	// One zero row: the legacy backend (PerMaterialSlabCB).
	auto startupSlab = DynamicStructuredBuffer<PerMaterialSlabCB>::CreateShared(1, "StartupFallback::PerMaterialSlabDataBuffer", true);
	auto startupBindingSpans = DynamicStructuredBuffer<::materials::MaterialBindingSpanEntry>::CreateShared(1,
		"StartupFallback::PerMaterialBindingSpanBuffer", true);
	auto startupCoverage = DynamicStructuredBuffer<PerMaterialCoverageCB>::CreateShared(1, "StartupFallback::PerMaterialCoverageBuffer", true);
	m_textureStreamingManager = TextureStreamingManager::CreateUnique();
	org::memory::SetResourceUsageHint(*startupBase, "Material startup fallback");
	org::memory::SetResourceUsageHint(*startupEval, "Material startup fallback");
	org::memory::SetResourceUsageHint(*startupOpenPbr, "Material startup fallback");
	org::memory::SetResourceUsageHint(*startupSlab, "Material startup fallback");
	org::memory::SetResourceUsageHint(*startupBindingSpans, "Material startup fallback");
	org::memory::SetResourceUsageHint(*startupCoverage, "Material startup fallback");

	// GPU-written frame scratch is not authored scene data. Allocate the bounded
	// compile-flag domain up front so async material admission never replaces a
	// backing resource while a frame snapshot is recording against it.
	constexpr uint32_t initialCompileFlagCapacity = 256u;
    m_materialPixelCountBuffer = DynamicStructuredBuffer<uint32_t>::CreateShared(initialCompileFlagCapacity, "VisUtil::MaterialPixelCountBuffer", true);
    m_materialOffsetBuffer = DynamicStructuredBuffer<uint32_t>::CreateShared(initialCompileFlagCapacity, "VisUtil::MaterialOffsetBuffer", true);
	m_materialWriteCursorBuffer = DynamicStructuredBuffer<uint32_t>::CreateShared(initialCompileFlagCapacity, "VisUtil::MaterialWriteCursorBuffer", true);
	org::memory::SetResourceUsageHint(*m_materialPixelCountBuffer, "Material evaluation buffers");
	org::memory::SetResourceUsageHint(*m_materialOffsetBuffer, "Material evaluation buffers");
	org::memory::SetResourceUsageHint(*m_materialWriteCursorBuffer, "Material evaluation buffers");

	// Per-block arrays for hierarchical scan
	const uint32_t numBlocks = (initialCompileFlagCapacity + kScanBlockSize - 1u) / kScanBlockSize;
	// Two sums per block: the pixel counts', then the program bins' record words' (materialClassify.hlsl).
	m_blockSumsBuffer = DynamicStructuredBuffer<uint32_t>::CreateShared(std::max(1u, 2u * numBlocks), "VisUtil::BlockSumsBuffer", true);
	m_scannedBlockSumsBuffer = DynamicStructuredBuffer<uint32_t>::CreateShared(std::max(1u, 2u * numBlocks), "VisUtil::ScannedBlockSumsBuffer", true);
	org::memory::SetResourceUsageHint(*m_blockSumsBuffer, "Material evaluation buffers");
	org::memory::SetResourceUsageHint(*m_scannedBlockSumsBuffer, "Material evaluation buffers");

	// Indirect command buffer for material evaluation
	m_materialEvaluationCommandBuffer = DynamicStructuredBuffer<MaterialEvaluationIndirectCommand>::CreateShared(initialCompileFlagCapacity, "IndirectCommandBuffers::MaterialEvaluationCommandBuffer", true);
	org::memory::SetResourceUsageHint(*m_materialEvaluationCommandBuffer, "Indirect command buffers");

	m_resources[materials::evaluation::res::PixelCounts] = m_materialPixelCountBuffer;
	m_resources[materials::evaluation::res::Offsets] = m_materialOffsetBuffer;
	m_resources[materials::evaluation::res::WriteCursors] = m_materialWriteCursorBuffer;
	m_resources[materials::evaluation::res::BlockSums] = m_blockSumsBuffer;
	m_resources[materials::evaluation::res::ScannedBlockSums] = m_scannedBlockSumsBuffer;
	m_resources[materials::evaluation::res::Commands] = m_materialEvaluationCommandBuffer;
	// The hit classification's (stage 7), the same sizes.
	{
		const auto make = [&](std::string_view name, uint32_t count) {
			auto buffer = DynamicStructuredBuffer<uint32_t>::CreateShared(count, "ReflectionHits::" + std::string(name), true);
			org::memory::SetResourceUsageHint(*buffer, "Material evaluation buffers");
			m_resources[org::ResourceIdentifier{ br::render::BrRayHitResourceName(name) }] = buffer;
			return buffer;
		};
		m_hitBins.pixelCounts = make(materials::evaluation::res::PixelCounts, initialCompileFlagCapacity);
		m_hitBins.offsets = make(materials::evaluation::res::Offsets, initialCompileFlagCapacity);
		m_hitBins.writeCursors = make(materials::evaluation::res::WriteCursors, initialCompileFlagCapacity);
		m_hitBins.recordBases = make(materials::evaluation::res::RecordBases, initialCompileFlagCapacity);
		m_hitBins.blockSums = make(materials::evaluation::res::BlockSums, std::max(1u, 2u * numBlocks));
		m_hitBins.scannedBlockSums = make(materials::evaluation::res::ScannedBlockSums, std::max(1u, 2u * numBlocks));
		m_hitBins.commands = DynamicStructuredBuffer<MaterialEvaluationIndirectCommand>::CreateShared(initialCompileFlagCapacity,
			"ReflectionHits::MaterialEvaluationCommandBuffer", true);
		org::memory::SetResourceUsageHint(*m_hitBins.commands, "Indirect command buffers");
		m_resources[org::ResourceIdentifier{ br::render::BrRayHitResourceName(materials::evaluation::res::Commands) }] = m_hitBins.commands;
	}
	// The program bins' tables, the per-bin record words and bases, and the record pool with its cursor.
	m_programTable = std::make_unique<br::render::BrMaterialProgramTable>();
	m_programTable->AddResources(m_resources);
	m_programTable->SetPixelCountBuffer(m_materialPixelCountBuffer);
	// Texture streaming is the programs' footprint feedback's client (Materials_Cutover.md stage 3e).
	m_programTable->SetFootprintSink([streaming = m_textureStreamingManager.get()](std::span<const std::pair<uint32_t, float>> footprints) {
		if (streaming) streaming->ReportTextureFootprints(footprints);
	});
	m_materialStartupFallbacks = {
		std::shared_ptr<org::Resource>(startupBase),
		std::shared_ptr<org::Resource>(startupEval),
		std::shared_ptr<org::Resource>(startupOpenPbr),
		std::shared_ptr<org::Resource>(startupSlab),
		std::shared_ptr<org::Resource>(startupBindingSpans),
		std::shared_ptr<org::Resource>(startupCoverage)
	};
	m_materialStartupFallbacks[0]->SetName("StartupFallback::PerMaterialDataBuffer");
	m_materialStartupFallbacks[1]->SetName("StartupFallback::PerMaterialEvalDataBuffer");
	m_materialStartupFallbacks[2]->SetName("StartupFallback::PerMaterialOpenPBRDataBuffer");
	m_materialStartupFallbacks[3]->SetName("StartupFallback::PerMaterialSlabDataBuffer");
	m_materialStartupFallbacks[4]->SetName("StartupFallback::PerMaterialBindingSpanBuffer");
	m_materialStartupFallbacks[5]->SetName("StartupFallback::PerMaterialCoverageBuffer");
	const auto publishedSource = br::render::PublishedStateSource::ProcessSource();
	const auto makeMaterialResolver = [&](std::uint64_t variant,
		const std::shared_ptr<org::Resource>& fallback) {
		return std::make_shared<PublishedStateResourceResolver>(publishedSource,
			br::render::PublishedResourceKey{
				br::render::PublishedFragmentKind::Materials,
				br::render::PublishedResourceUsage::ShaderResource, 0, 0, variant },
			fallback, true);
	};
	m_materialTableResolvers = {
		makeMaterialResolver(br::render::kMaterialBaseTableVariant, m_materialStartupFallbacks[0]),
		makeMaterialResolver(br::render::kMaterialEvalTableVariant, m_materialStartupFallbacks[1]),
		makeMaterialResolver(br::render::kMaterialOpenPbrTableVariant, m_materialStartupFallbacks[2]),
		makeMaterialResolver(br::render::kMaterialSlabTableVariant, m_materialStartupFallbacks[3]),
		makeMaterialResolver(br::render::kMaterialBindingSpanTableVariant, m_materialStartupFallbacks[4]),
		makeMaterialResolver(br::render::kMaterialCoverageTableVariant, m_materialStartupFallbacks[5])
	};
	m_resolvers[Builtin::PerMaterialDataBuffer] = m_materialTableResolvers[0];
	m_resolvers["Builtin::PerMaterialEvalDataBuffer"] = m_materialTableResolvers[1];
	m_resolvers[Builtin::PerMaterialOpenPBRDataBuffer] = m_materialTableResolvers[2];
	m_resolvers[::materials::res::Rows::Slab] = m_materialTableResolvers[3];
	m_resolvers[::materials::res::Rows::BindingSpans] = m_materialTableResolvers[4];
	m_resolvers[kPerMaterialCoverageBuffer] = m_materialTableResolvers[5];

	// Reserve built-in material bins up front so render-graph material evaluation buffers are
	// fully sized before passes/materialization/upload steps touch them.
	AcquireCompileFlagsSlot(MaterialCompileFlags::MaterialCompileVoxel);
	CommitGpuVisibleSnapshot();
}

MaterialManager::~MaterialManager() {
	m_reservationLifetime.reset();
	if (m_snapshotCommitScope.Valid()) m_snapshotCommitScope.CancelAndWait();
}

void MaterialManager::AcknowledgePublishedTextureImageTable(
	const std::shared_ptr<const br::render::PublishedRendererState>& published) {
	if (m_textureStreamingManager)
		m_textureStreamingManager->AcknowledgePublishedImageTable(published);
}

void MaterialManager::BeginTextureStreamingFeedbackFrame(uint64_t frameIndex) {
	(void)frameIndex;
}
void MaterialManager::InitializeTextureStreaming(TextureFactory& textureFactory, uint32_t framesInFlight) {
	if (m_textureStreamingManager) {
		m_textureStreamingManager->Initialize(textureFactory, framesInFlight);
	}
	// After the streaming manager, which attaches the material transfer service the fallbacks upload through.
	CreateTextureFallbacks(textureFactory);
}
void MaterialManager::ShutdownTextureStreaming() {
	if (m_textureStreamingManager) {
		m_textureStreamingManager->Shutdown();
	}
}
void MaterialManager::SubmitTextureStreamingFeedbackReadback(org::ExternalClient& client, uint32_t queueSlot) {
	if (!m_textureStreamingManager || m_textureStreamingFeedbackSuppressed) return;
	m_textureStreamingManager->SubmitTextureStreamingFeedbackReadback(client, queueSlot);
}

MaterialTextureStreamingStats MaterialManager::GetMaterialTextureStreamingStats() const {
	if (!m_textureStreamingManager) return {};
	// Called twice per frame from the render thread for the debug menu. Walking
	// every tracked material texture took milliseconds during streaming, so the
	// walk runs on the material acceptance task and this returns the latest
	// completed result (at most one refresh behind).
	const auto published = m_textureStreamingManager->PublishedStatsSequence();
	MaterialTextureStreamingStats stats;
	bool stale = false;
	{
		std::lock_guard lock(m_streamingStatsMutex);
		stale = !m_cachedStreamingStatsValid ||
			m_cachedStreamingStatsTrackedRevision != m_trackedTexturesRevision.load(std::memory_order_acquire) ||
			m_cachedStreamingStatsPublishedSequence != published;
		stats = m_cachedStreamingStats;
	}
	if (stale) ScheduleStreamingStatsRefresh();
	return stats;
}

void MaterialManager::ScheduleStreamingStatsRefresh() const {
	// Runs on the serial acceptance lane, where it delays material admission, and the
	// caller asks twice per frame. Readers already accept a result one refresh behind.
	const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
	const auto interval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
		std::chrono::milliseconds(100)).count();
	if (now - m_lastStreamingStatsRefresh.load(std::memory_order_relaxed) < interval) return;
	bool expected = false;
	if (!m_streamingStatsRefreshScheduled.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;
	auto* self = const_cast<MaterialManager*>(this);
	const bool submitted = m_snapshotCommitScope.Valid() &&
		TaskSchedulerManager::GetInstance().Submit(
			m_snapshotCommitScope, TaskLane::Streaming, TaskDomain::MaterialAcceptance,
			"MaterialManager::RefreshStreamingStats",
			[self](const br::TaskContext& context) {
				MaterialAcceptanceScope acceptance;
				self->m_streamingStatsRefreshScheduled.store(false, std::memory_order_release);
				self->m_lastStreamingStatsRefresh.store(
					std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_relaxed);
				if (context.StopRequested() || !self->m_textureStreamingManager) return;
				BT_ZONE_SCOPE("MaterialManager::RefreshStreamingStats");
				self->DrainPostedMaterialMutations();
				const auto trackedRevision = self->m_trackedTexturesRevision.load(std::memory_order_acquire);
				// m_trackedMaterialTextures is authoring state owned by this
				// domain, so collecting from it needs no lock.
				auto resources = self->CollectActiveMaterialTextureResources();
				uint64_t sequence = 0;
				auto stats = self->m_textureStreamingManager->GetTextureStreamingStats(resources, &sequence);
				std::lock_guard lock(self->m_streamingStatsMutex);
				self->m_cachedStreamingStats = std::move(stats);
				self->m_cachedStreamingStatsTrackedRevision = trackedRevision;
				self->m_cachedStreamingStatsPublishedSequence = sequence;
				self->m_cachedStreamingStatsValid = true;
			});
	if (!submitted) m_streamingStatsRefreshScheduled.store(false, std::memory_order_release);
}

void MaterialManager::MarkMaterialDirty(Material& material) {
	const uint32_t materialID = material.GetMaterialID();
	if (OnMaterialAcceptanceDomain()) {
		if (m_dirtyMaterialIDSet.insert(materialID).second) {
			m_dirtyMaterialIDs.push_back(materialID);
		}
		ScheduleDirtyMaterialFlush();
		return;
	}
	PostMaterialMutation([this, materialID] {
		if (m_dirtyMaterialIDSet.insert(materialID).second) {
			m_dirtyMaterialIDs.push_back(materialID);
		}
	});
}

void MaterialManager::EditMaterialBaseColor(std::string name, DirectX::XMFLOAT3 color, std::function<void(std::size_t)> done) {
	PostMaterialMutation([this, name = std::move(name), color, done = std::move(done)] {
		std::size_t edited = 0;
		for (const auto& [materialID, material] : m_activeMaterialsByID) {
			if (!material || material->GetName() != name) continue;
			material->SetBaseColor(color);
			if (m_dirtyMaterialIDSet.insert(materialID).second) {
				m_dirtyMaterialIDs.push_back(materialID);
			}
			++edited;
		}
		if (done) done(edited);
	});
}

void MaterialManager::BindMaterialProgram(br::render::MaterialProgramBinding binding, std::function<void(std::string)> done) {
	PostMaterialMutation([this, binding = std::move(binding), done = std::move(done)] {
		std::vector<uint32_t> rows;
		for (const auto& [materialID, material] : m_activeMaterialsByID) {
			if (!material || material->GetName() != binding.material) continue;
			rows.push_back(GetMaterialSlot(materialID));
		}
		std::string error = m_programTable ? m_programTable->Bind(binding, rows) : std::string("no program table");
		// A scripted program's coverage is not derived yet: its rows keep the description's (Materials_Cutover.md stage 10).
		for (const uint32_t row : rows) SetSlotCoverage(row, {});
		if (done) done(std::move(error));
	});
}

void MaterialManager::UnbindContentPrograms(std::string name, std::function<void(std::size_t)> done) {
	PostMaterialMutation([this, name = std::move(name), done = std::move(done)] {
		std::size_t unbound = 0;
		for (const auto& [materialID, material] : m_activeMaterialsByID) {
			if (!material || (name != "*" && material->GetName() != name)) continue;
			if (m_programTable) m_programTable->UnbindRow(GetMaterialSlot(materialID));
			SetSlotCoverage(GetMaterialSlot(materialID), {});
			++unbound;
		}
		if (done) done(unbound);
	});
}

void MaterialManager::SetDynamicMaterialValue(std::string name, std::string slot, std::optional<std::array<float, 4>> value,
	std::function<void(std::size_t)> done) {
	if (!slot.starts_with("material.")) slot = "material." + slot;
	PostMaterialMutation([this, name = std::move(name), slot = std::move(slot), value, done = std::move(done)] {
		std::size_t changed = 0;
		for (const auto& [materialID, material] : m_activeMaterialsByID) {
			if (!material || (name != "*" && material->GetName() != name)) continue;
			if (m_programTable) m_programTable->SetDynamicValue(GetMaterialSlot(materialID), slot, value);
			++changed;
		}
		if (done) done(changed);
	});
}

void MaterialManager::SetInstanceMaterialValue(std::vector<uint64_t> objectIds, std::string slot, std::optional<std::array<float, 4>> value,
	std::function<void(std::size_t)> done) {
	if (!slot.starts_with("instance.")) slot = "instance." + slot;
	PostMaterialMutation([this, objectIds = std::move(objectIds), slot = std::move(slot), value, done = std::move(done)] {
		if (m_programTable) {
			for (const uint64_t objectId : objectIds) m_programTable->SetInstanceValue(objectId, slot, value);
		}
		if (done) done(m_programTable ? objectIds.size() : 0u);
	});
}

void MaterialManager::CollectActiveMaterialDescriptions(std::function<void(std::vector<MaterialDescription>)> done) {
	PostMaterialMutation([this, done = std::move(done)] {
		std::vector<MaterialDescription> descriptions;
		descriptions.reserve(m_activeMaterialsByID.size());
		for (const auto& [materialID, material] : m_activeMaterialsByID) {
			if (material) descriptions.push_back(material->ToCacheDescription());
		}
		if (done) done(std::move(descriptions));
	});
}

void MaterialManager::ScheduleDirtyMaterialFlush() {
	bool expected = false;
	if (!m_dirtyMaterialFlushScheduled.compare_exchange_strong(
		expected, true, std::memory_order_acq_rel)) return;
	const bool submitted = m_snapshotCommitScope.Valid() &&
		TaskSchedulerManager::GetInstance().Submit(
			m_snapshotCommitScope, TaskLane::Streaming, TaskDomain::MaterialAcceptance,
			"MaterialManager::FlushDirtyMaterials",
			[this](const br::TaskContext& context) {
				MaterialAcceptanceScope acceptance;
				m_dirtyMaterialFlushScheduled.store(false, std::memory_order_release);
				if (context.StopRequested()) return;
				FlushDirtyMaterials();
				if (!m_dirtyMaterialIDs.empty() || !m_postedMaterialMutations.empty()) {
					ScheduleDirtyMaterialFlush();
				}
			});
	if (!submitted) m_dirtyMaterialFlushScheduled.store(false, std::memory_order_release);
}

void MaterialManager::FlushDirtyMaterials() {
	BT_ZONE_SCOPE("MaterialManager::FlushDirtyMaterials");
	// Authoring state, owned by this domain. The whole flush used to hold the
	// single mutation mutex, so every import worker asking for a material slot
	// queued behind it.
	AssertOnMaterialAcceptance("FlushDirtyMaterials");
	DrainPostedMaterialMutations();
	std::vector<uint32_t> dirtyMaterialIDs;
	dirtyMaterialIDs.swap(m_dirtyMaterialIDs);
	m_dirtyMaterialIDSet.clear();
	TracyPlot("MaterialManager.DirtyMaterialCount", static_cast<int64_t>(dirtyMaterialIDs.size()));
	const auto flushStart = std::chrono::steady_clock::now();
	std::size_t flushed = 0;
	for (const uint32_t materialID : dirtyMaterialIDs) {
		ZoneScopedN("MaterialManager::FlushDirtyMaterials::Material");
		ZoneValue(materialID);
		Material* material = nullptr;
		if (const auto materialIt = m_activeMaterialsByID.find(materialID);
			materialIt != m_activeMaterialsByID.end()) {
			material = materialIt->second;
		}
		std::shared_ptr<Material> ingestedOwner;
		if (!material) {
			if (const auto source = m_ingestedMaterialSourcesByID.find(materialID);
				source != m_ingestedMaterialSourcesByID.end()) {
				ingestedOwner = source->second.lock();
				material = ingestedOwner.get();
			}
		}
		if (!material) continue;
		FlushDirtyMaterial(*material, false);
		++flushed;
	}
	const auto now = std::chrono::steady_clock::now();
	if (!dirtyMaterialIDs.empty() && now - m_lastMaterialUpdateStatsLog >= std::chrono::seconds(1)) {
		m_lastMaterialUpdateStatsLog = now;
		spdlog::debug(
			"MaterialManager::FlushDirtyMaterials stats: elapsed_us={} dirtyMaterials visited={} flushed={} activeMaterials={}",
			std::chrono::duration_cast<std::chrono::microseconds>(now - flushStart).count(),
			dirtyMaterialIDs.size(), flushed, m_activeMaterialsByID.size());
	}
	LogContentProgramStats(false);
}

namespace {
	// clodMaterialSlot.hlsli's CLOD_RASTER_FLAG_*: the raster flags CLod decides by, carried in the coverage row.
	constexpr unsigned int kClodRasterFlagAlphaTest = 1u << 0u;
	constexpr unsigned int kClodRasterFlagDoubleSided = 1u << 1u;
	constexpr unsigned int kClodRasterFlagTerrain = 1u << 2u;

	void AddCoverageRead(PerMaterialCoverageCB& row, DirectX::XMUINT4 read, unsigned int channel) {
		const unsigned int index = row.reads & kMaterialCoverageReadCountMask;
		(index == 0u ? row.read0 : row.read1) = read;
		row.reads = (row.reads & ~kMaterialCoverageReadCountMask) | (index + 1u);
		row.reads |= (channel & 3u) << (kMaterialCoverageChannelShift + 2u * index);
	}

	// The description's coverage, which the alpha tests read from MaterialInfo before stage 10: baseColorFactor.a x the base
	// colour texture's alpha x the opacity texture's alpha, at the material's UV transform, against alphaCutoff.
	PerMaterialCoverageCB DescriptionCoverageRow(const PerMaterialCB& base) {
		PerMaterialCoverageCB row;
		const unsigned int flags = base.materialFlags;
		if ((flags & MaterialFlags::MATERIAL_ALPHA_TEST) != 0u) row.rasterFlags |= kClodRasterFlagAlphaTest;
		if ((flags & MaterialFlags::MATERIAL_DOUBLE_SIDED) != 0u) row.rasterFlags |= kClodRasterFlagDoubleSided;
		if ((flags & MaterialFlags::MATERIAL_TERRAIN) != 0u) row.rasterFlags |= kClodRasterFlagTerrain;
		row.factor = base.baseColorFactor.w;
		row.cutoff = base.alphaCutoff;
		row.uvTransformLinearDelta = base.uvTransformLinearDelta;
		row.uvTransformOffset = base.uvTransformOffset;
		row.ommIdentity = base.ommIdentity;
		row.source = kMaterialCoverageSourceDescription;
		if ((flags & MaterialFlags::MATERIAL_BASE_COLOR_TEXTURE) != 0u)
			AddCoverageRead(row, { base.baseColorTextureIndex, base.baseColorSamplerIndex, base.baseColorStreamingTextureID, 0u }, 3u);
		if ((flags & MaterialFlags::MATERIAL_OPACITY_TEXTURE) != 0u)
			AddCoverageRead(row, { base.opacityTextureIndex, base.opacitySamplerIndex, base.opacityStreamingTextureID, 0u }, 3u);
		return row;
	}

	// Whether two rows compute the same coverage: the same factor, cutoff and transform (to float rounding) and the same reads in
	// either order. The raster flags are compared apart (ContentProgramStats' key counts).
	bool SameCoverage(const PerMaterialCoverageCB& a, const PerMaterialCoverageCB& b) {
		const auto nearlyEqual = [](float x, float y) { return std::abs(x - y) <= 1e-5f * (std::max)({ 1.0f, std::abs(x), std::abs(y) }); };
		if (!nearlyEqual(a.factor, b.factor) || !nearlyEqual(a.cutoff, b.cutoff) || !nearlyEqual(a.uvTransformLinearDelta.x, b.uvTransformLinearDelta.x) ||
			!nearlyEqual(a.uvTransformLinearDelta.y, b.uvTransformLinearDelta.y) || !nearlyEqual(a.uvTransformLinearDelta.z, b.uvTransformLinearDelta.z) ||
			!nearlyEqual(a.uvTransformLinearDelta.w, b.uvTransformLinearDelta.w) || !nearlyEqual(a.uvTransformOffset.x, b.uvTransformOffset.x) ||
			!nearlyEqual(a.uvTransformOffset.y, b.uvTransformOffset.y))
			return false;
		const unsigned int count = a.reads & kMaterialCoverageReadCountMask;
		if (count != (b.reads & kMaterialCoverageReadCountMask)) return false;
		const auto read = [](const PerMaterialCoverageCB& row, unsigned int i) {
			const DirectX::XMUINT4& r = i == 0u ? row.read0 : row.read1;
			return std::array<unsigned int, 4>{ r.x, r.y, r.z, (row.reads >> (kMaterialCoverageChannelShift + 2u * i)) & 3u };
		};
		if (count == 0u) return true;
		if (count == 1u) return read(a, 0) == read(b, 0);
		return (read(a, 0) == read(b, 0) && read(a, 1) == read(b, 1)) || (read(a, 0) == read(b, 1) && read(a, 1) == read(b, 0));
	}
} // namespace

// The off-domain half of a content bind: converting the description and compiling it, which is most of a bind's cost (about
// 0.65 ms a row). Pure: it reads the job and the static providers only.
struct MaterialManager::ContentCompileResult {
	ContentCompileJob job;
	enum class Outcome { NoDescription, Gap, Failed, Compiled } outcome = Outcome::NoDescription;
	uint32_t gaps = 0;
	br::materials::MaterialDescriptionGraph converted;
	slab::mg::CompileResult compiled;
	std::optional<slab::mg::Instance> proxy; // the proxy program's instance (stage 5c), until the program goes live
	slab::mg::CoverageRow coverage;          // the program's coverage row (stage 10)
	uint64_t microseconds = 0;
};

void MaterialManager::OfferRowToContentPrograms(const br::render::MaterialRowArtifact& row) {
	// Every admission path lands its row here: the batched usage commit (static import, SARP) and a flushed material's row
	// reservation. The offer is posted, because this runs under the registry lock; the conversion and compile then run on
	// workers (EnqueueContentCompile) and the bind comes back as another posted mutation. Until then the row renders on its
	// variant's bin, so binding is not on the load's critical path (Materials_Cutover.md stage 2d).
	if (!MaterialProgramsEnabled() || !m_programTable) return;
	PostMaterialMutation([this, job = ContentCompileJob{ row.materialID, row.materialSlot, row.sourceRevision, row.name,
		row.programSource }]() mutable {
		if (!ContentRowCurrent(job)) return;
		EnqueueContentCompile(std::move(job));
	});
}

bool MaterialManager::ContentRowCurrent(const ContentCompileJob& job) {
	// The row is still this material's, at this revision, and live. A row a newer row has replaced is skipped: the newer
	// row makes its own offer. A retired slot cannot have a new owner yet (ReleaseRetiredMaterialSlot runs after the
	// retirement), so a slot that passes here is the job's until this acceptance task ends.
	RegistryLock registryLock(m_registryMutex);
	const auto current = m_materialRowSourceRevisions.find(job.materialID);
	const auto mapping = m_materialIDSlotMapping.find(job.materialID);
	return current != m_materialRowSourceRevisions.end() && current->second == job.revision &&
		mapping != m_materialIDSlotMapping.end() && mapping->second == job.slot &&
		job.slot < m_materialUsageCounts.size() && m_materialUsageCounts[job.slot] != 0u;
}

void MaterialManager::EnqueueContentCompile(ContentCompileJob job) {
	m_contentCompileJobs.push(std::move(job));
	// At most a few workers; each drains the queue.
	constexpr uint32_t kMaxWorkers = 4u;
	uint32_t workers = m_contentCompileWorkers.load(std::memory_order_acquire);
	while (workers < kMaxWorkers) {
		if (!m_contentCompileWorkers.compare_exchange_weak(workers, workers + 1u, std::memory_order_acq_rel)) continue;
		const bool submitted = m_snapshotCommitScope.Valid() && TaskSchedulerManager::GetInstance().SubmitCpu(
			m_snapshotCommitScope, TaskLane::Background, TaskDomain::General, "MaterialManager::CompileContentPrograms",
			[this](const br::TaskContext& context) { RunContentCompileWorker(context); });
		if (!submitted) m_contentCompileWorkers.fetch_sub(1u, std::memory_order_acq_rel);
		break;
	}
}

void MaterialManager::RunContentCompileWorker(const br::TaskContext& context) {
	for (;;) {
		ContentCompileJob job;
		while (!context.StopRequested() && m_contentCompileJobs.try_pop(job)) {
			auto result = std::make_shared<ContentCompileResult>(CompileContentProgram(std::move(job)));
			PostMaterialMutation([this, result] { ApplyContentCompileResult(*result); });
		}
		m_contentCompileWorkers.fetch_sub(1u, std::memory_order_acq_rel);
		// A job pushed after the queue looked empty, while every worker was still counted, has no worker: take it.
		if (context.StopRequested() || m_contentCompileJobs.empty()) return;
		if (m_contentCompileWorkers.fetch_add(1u, std::memory_order_acq_rel) >= 4u) {
			m_contentCompileWorkers.fetch_sub(1u, std::memory_order_acq_rel);
			return;
		}
	}
}

MaterialManager::ContentCompileResult MaterialManager::CompileContentProgram(ContentCompileJob job) {
	ZoneScopedN("MaterialManager::CompileContentProgram");
	ContentCompileResult result;
	result.job = std::move(job);
	const auto start = std::chrono::steady_clock::now();
	const auto finish = [&] {
		result.microseconds = static_cast<uint64_t>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
	};
	const std::shared_ptr<const MaterialDescription>& source = result.job.source;
	if (!source) return result;
	result.converted = br::materials::BuildMaterialDescriptionGraph(*source);
	if ((result.converted.gaps & ~AllowedContentGaps()) != 0u || (SkipTriplanarPrograms() && UsesObjectTriplanarStochastic(*source))) {
		result.outcome = ContentCompileResult::Outcome::Gap;
		result.gaps = result.converted.gaps;
		finish();
		return result;
	}
	result.compiled = slab::mg::CompileMaterial(result.converted.graph, br::render::ContentProgramProviders(), br::render::ContentProgramOptions());
	result.proxy = br::render::MakeBrMaterialProxyInstance(result.converted.arguments);
	result.outcome = result.compiled.Ok() && !slab::mg::HasErrors(result.compiled.diagnostics)
		? ContentCompileResult::Outcome::Compiled : ContentCompileResult::Outcome::Failed;
	if (result.outcome == ContentCompileResult::Outcome::Compiled)
		result.coverage = slab::mg::DeriveCoverageRow(*result.compiled.program, result.compiled.instance, br::render::ContentProgramProviders());
	finish();
	return result;
}

void MaterialManager::ApplyContentCompileResult(const ContentCompileResult& result) {
	if (!MaterialProgramsEnabled() || !m_programTable) return;
	if (!ContentRowCurrent(result.job)) return;
	ZoneScopedN("MaterialManager::ApplyContentCompileResult");
	ContentProgramStats& stats = m_contentProgramStats;
	const unsigned int materialSlot = result.job.slot;
	const std::string& name = result.job.name;
	switch (result.outcome) {
	case ContentCompileResult::Outcome::NoDescription:
		++stats.noDescription;
		spdlog::info("Material programs: '{}' keeps the old path (no description)", name);
		m_programTable->UnbindRow(materialSlot);
		SetSlotCoverage(materialSlot, {});
		return;
	case ContentCompileResult::Outcome::Gap:
		++stats.gapRows;
		for (uint32_t bit = 0; bit < 32u; ++bit) {
			if ((result.gaps & (1u << bit)) != 0u) ++stats.gaps[1u << bit];
		}
		// The census line (Materials_Cutover.md stage 4f): each row left on the old path, by name and gap reason. Gap rows are few.
		spdlog::info("Material programs: '{}' keeps the old path (gaps: {})", name,
			result.gaps != 0u ? br::materials::DescribeDescriptionGraphGaps(result.gaps) : std::string("test switch"));
		m_programTable->UnbindRow(materialSlot);
		SetSlotCoverage(materialSlot, {});
		return;
	case ContentCompileResult::Outcome::Failed:
		++stats.failedRows;
		spdlog::warn("Material programs: '{}' does not compile; it keeps its variant's bin:\n{}", name,
			slab::mg::FormatDiagnostics(result.compiled.diagnostics));
		m_programTable->UnbindRow(materialSlot);
		SetSlotCoverage(materialSlot, {});
		return;
	case ContentCompileResult::Outcome::Compiled:
		break;
	}
	const slab::mg::CompileResult& compiled = result.compiled;
	auto sourceIt = m_contentSources.find(compiled.program->hash.value);
	if (sourceIt == m_contentSources.end()) {
		sourceIt = m_contentSources.emplace(compiled.program->hash.value, slab::mg::GenerateProgramHlsl(*compiled.program, br::render::ContentProgramProviders())).first;
	}
	br::render::MaterialProgramBinding binding;
	binding.material = name;
	binding.program = compiled.program;
	binding.instance = compiled.instance;
	binding.source = sourceIt->second;
	// A role's texture: the asset's SRV (the white fallback until it has an image; streamed images resolve on the GPU by the
	// streaming id), its sampler, and whether its view decodes sRGB (the asset was loaded as sRGB).
	const MaterialTextureFallbacks fallbacks = TextureFallbacks();
	const auto resolve = [&](uint32_t, const slab::mg::RoleBinding& role) {
		::materials::ProgramTextureBinding t;
		const auto found = result.converted.textures.find(role.file);
		if (found == result.converted.textures.end() || !found->second || !m_descriptorService) return t;
		const std::shared_ptr<TextureAsset>& texture = found->second;
		const auto image = texture->ImagePtr();
		if (!image && fallbacks.white == MaterialTextureFallbacks::kUnset) return t;
		t.descriptorIndex = image ? image->GetSRVInfo(0).slot.index : fallbacks.white;
		t.samplerIndex = texture->SamplerDescriptorIndex(*m_descriptorService);
		t.streamingTextureID = IsMaterialTextureStreamingEnabledSetting() ? texture->GetStreamingTextureID() : 0u;
		t.srgbView = texture->Meta().preferSRGB;
		return t;
	};
	const std::string error = m_programTable->BindRow(binding, materialSlot, resolve, result.proxy ? &*result.proxy : nullptr);
	stats.compileMicroseconds += result.microseconds;
	if (!error.empty()) {
		++stats.failedRows;
		spdlog::warn("Material programs: '{}' does not bind ({}); it keeps its variant's bin", name, error);
		m_programTable->UnbindRow(materialSlot);
		SetSlotCoverage(materialSlot, {});
		return;
	}
	++stats.bound;
	ApplyContentCoverage(result);
}

// The bound program's coverage row and raster flags (Materials_Cutover.md stage 10), counted against the description's.
void MaterialManager::ApplyContentCoverage(const ContentCompileResult& result) {
	ContentProgramStats& stats = m_contentProgramStats;
	const unsigned int materialSlot = result.job.slot;
	const slab::mg::Program& program = *result.compiled.program;
	SlotCoverage coverage;
	coverage.bound = true;
	coverage.row = result.coverage;
	coverage.alphaTest = program.alphaMode == slab::mg::AlphaMode::Mask;
	coverage.twoSided = program.twoSided;
	for (size_t i = 0; i < coverage.row.reads.size() && i < coverage.textures.size(); ++i) {
		const uint32_t role = coverage.row.reads[i].role;
		if (role >= result.compiled.instance.bindings.size()) continue;
		const auto found = result.converted.textures.find(result.compiled.instance.bindings[role].file);
		if (found != result.converted.textures.end()) coverage.textures[i] = found->second;
	}
	if (coverage.row.test) ++(coverage.row.exact ? stats.coverageExact : stats.coverageProjected);
	if (coverage.row.test && coverage.row.uvSet != 0u) ++stats.coverageUvSet;
	if (coverage.row.test && !coverage.row.exact)
		spdlog::debug("Material programs: '{}' coverage is the class 1 projection ({})", result.job.name, coverage.row.reason);

	// The variant keys from the program's metadata against the material's (its technique and flags).
	const bool signatureValid = materialSlot < m_materialUploadSignatures.size() && m_materialUploadSignatures[materialSlot].valid;
	if (signatureValid) {
		const PerMaterialCB& base = m_materialUploadSignatures[materialSlot].materialData;
		std::vector<std::string> keys;
		if (coverage.alphaTest != ((base.materialFlags & MaterialFlags::MATERIAL_ALPHA_TEST) != 0u)) {
			++stats.keyAlphaTest;
			keys.emplace_back("alpha test");
		}
		if (coverage.twoSided != ((base.materialFlags & MaterialFlags::MATERIAL_DOUBLE_SIDED) != 0u)) {
			++stats.keyTwoSided;
			keys.emplace_back("two-sided");
		}
		const Material* material = nullptr;
		if (const auto active = m_activeMaterialsByID.find(result.job.materialID); active != m_activeMaterialsByID.end()) material = active->second;
		std::shared_ptr<Material> ingested;
		if (!material) {
			if (const auto source = m_ingestedMaterialSourcesByID.find(result.job.materialID); source != m_ingestedMaterialSourcesByID.end()) {
				ingested = source->second.lock();
				material = ingested.get();
			}
		}
		if (material) {
			// The surface's vertex inputs: UV sets 0..n-1 and vertex colour.
			slab::mg::RequirementSet requirements;
			for (const slab::mg::ProgramSlice& slice : program.slices)
				if (slice.present) requirements.Add(slice.requirements);
			uint32_t uvSets = (requirements.bits & slab::mg::kRequireTexcoord) != 0u ? 1u : 0u;
			bool vertexColor = (requirements.bits & slab::mg::kRequireColor) != 0u;
			for (const std::string& stream : requirements.streams) {
				if (stream.size() > 2 && stream.rfind("uv", 0) == 0 && std::isdigit(static_cast<unsigned char>(stream[2])))
					uvSets = (std::max)(uvSets, static_cast<uint32_t>(std::atoi(stream.c_str() + 2)) + 1u);
				if (stream.rfind("color", 0) == 0) vertexColor = true;
			}
			const MaterialRasterFlags flags = material->Technique().rasterFlags;
			if (uvSets > GetForwardUvSetCount(flags)) {
				++stats.keyUvSets;
				keys.emplace_back(std::format("UV sets {} > {}", uvSets, GetForwardUvSetCount(flags)));
			}
			if ((flags & MaterialRasterFlagsForwardVertexColorKnown) != 0u && vertexColor != HasForwardVertexColor(flags)) {
				++stats.keyVertexColor;
				keys.emplace_back("vertex colour");
			}
		}
		if (!keys.empty()) {
			std::string list;
			for (const std::string& key : keys) list += (list.empty() ? "" : ", ") + key;
			spdlog::info("Material programs: '{}' variant keys differ from the material's: {}", result.job.name, list);
		}
	}
	SetSlotCoverage(materialSlot, std::move(coverage));
	if (signatureValid) {
		bool differs = false;
		const PerMaterialCoverageCB row = BuildCoverageRow(materialSlot, m_materialUploadSignatures[materialSlot].materialData, &differs);
		if (row.source == kMaterialCoverageSourceDescription && result.coverage.test && !result.coverage.reads.empty()) ++stats.coverageUnresolved;
		if (differs) {
			++stats.coverageDiffers;
			spdlog::info("Material programs: '{}' coverage differs from the description's (factor {} cutoff {} reads {}; description factor {} cutoff {} reads {})",
				result.job.name, row.factor, row.cutoff, row.reads & kMaterialCoverageReadCountMask,
				m_materialUploadSignatures[materialSlot].materialData.baseColorFactor.w, m_materialUploadSignatures[materialSlot].materialData.alphaCutoff,
				DescriptionCoverageRow(m_materialUploadSignatures[materialSlot].materialData).reads & kMaterialCoverageReadCountMask);
		}
	}
}

void MaterialManager::LogContentProgramStats(bool force) {
	if (!MaterialProgramsEnabled() || !m_programTable) return;
	const ContentProgramStats& stats = m_contentProgramStats;
	if (stats.bound + stats.gapRows + stats.failedRows + stats.noDescription == 0u) return;
	const br::render::BrMaterialProgramTable::Stats table = m_programTable->GetStats();
	// Logged on change: at most every 2 s while bindings are pending, always when the last one goes live.
	const std::array<uint32_t, 19> key{ table.programs, table.liveRows, table.pendingRows, stats.bound, stats.gapRows, stats.failedRows,
		stats.noDescription, table.retiredPrograms, table.freeInstanceRows, table.proxyRows, stats.coverageExact, stats.coverageProjected,
		stats.coverageDiffers, stats.coverageUnresolved, stats.coverageUvSet, stats.keyAlphaTest, stats.keyTwoSided, stats.keyUvSets,
		stats.keyVertexColor };
	if (!force && key == m_lastContentProgramKey) return;
	const auto now = std::chrono::steady_clock::now();
	if (!force && table.pendingRows != 0u && now - m_lastContentProgramLog < std::chrono::seconds(2)) return;
	m_lastContentProgramLog = now;
	m_lastContentProgramKey = key;
	std::string gaps;
	for (const auto& [bit, rows] : stats.gaps) {
		gaps += std::format(" {}={}", br::materials::DescribeDescriptionGraphGaps(bit), rows);
	}
	spdlog::info("Material programs (content): {} programs ({} retired), {} rows live ({} on the proxy), {} pending, {} instance rows "
		"free; binds {} ({:.1f} ms converting and compiling), old path: gaps {}{}, failed {}, no description {}",
		table.programs, table.retiredPrograms, table.liveRows, table.proxyRows, table.pendingRows, table.freeInstanceRows, stats.bound,
		stats.compileMicroseconds / 1000.0, stats.gapRows, gaps, stats.failedRows, stats.noDescription);
	// Stage 10: alpha tests read the programs' coverage rows; the CLod raster flags come from the programs' metadata.
	spdlog::info("Material programs (coverage): tested rows exact {}, class 1 projection {}; differ from the description {}, unresolved {}, "
		"UV set other than 0 {}; variant keys differing from the material's: alpha test {}, two-sided {}, UV sets {}, vertex colour {}",
		stats.coverageExact, stats.coverageProjected, stats.coverageDiffers, stats.coverageUnresolved, stats.coverageUvSet, stats.keyAlphaTest,
		stats.keyTwoSided, stats.keyUvSets, stats.keyVertexColor);
}

void MaterialManager::ProcessPendingMaterialUpdates(uint64_t frameIndex) {
	ZoneScopedN("MaterialManager::ProcessPendingMaterialUpdates");
	// The frame tick is a queue notification; it must not wait behind the
	// acceptance-domain flush that holds the mutation mutex.
	if (m_textureStreamingManager) {
		BT_ZONE_SCOPE("MaterialManager::ProcessPendingMaterialUpdates::TextureStreaming::EnqueueFrameTick");
		m_textureStreamingManager->EnqueueFrameTick(frameIndex);
	}
	const auto& lateReadbackPath = MaterialTextureLateReadbackPath();
	if (!m_traceLateReadbackRequested && frameIndex >= 600u && !lateReadbackPath.empty()) {
		if (const auto texture = m_traceBaseColorTexture.lock()) {
			const auto published = texture->GetPublishedBindingSnapshot().image;
			if (published && published->HasValidBackingResource() && m_requestTextureReadback) {
				m_traceLateReadbackRequested = true;
				const uint64_t resourceID = published->GetGlobalResourceID();
				spdlog::info(
					"SARP material texture trace: requesting late base-color readback resource={} frame={}.",
					resourceID,
					frameIndex);
				m_requestTextureReadback(
					published,
					lateReadbackPath,
					[resourceID, lateReadbackPath]() {
						spdlog::info(
							"SARP material texture trace: completed late base-color readback resource={} output='{}'.",
							resourceID,
							std::filesystem::path(lateReadbackPath).string());
					});
			}
		}
	}

	// Dirty material rows are flushed on the material acceptance domain
	// (ScheduleDirtyMaterialFlush); nothing else here touches the state graph.
}

unsigned int MaterialManager::IncrementMaterialUsageCount(
	Material& material, bool refreshTextureBindings, unsigned int count) {
	ZoneScopedN("MaterialManager::IncrementMaterialUsageCount");
	ZoneValue(material.GetMaterialID());
	const uint32_t materialID = material.GetMaterialID();
	if (count == 0u) {
		ZoneScopedN("MaterialManager::IncrementMaterialUsageCount::CountZeroSlotLookup");
		return GetMaterialSlot(materialID);
	}

	// Registry work only, in one short critical section: the slot and the usage
	// count. Building the row, tracking textures and journaling all belong to
	// the acceptance domain and are handed over below.
	unsigned int materialSlot = 0;
	bool firstUse = false;
	{
		RegistryLock registryLock(m_registryMutex);
		const auto existingSlotIt = m_materialIDSlotMapping.find(materialID);
		const bool alreadyResident =
			existingSlotIt != m_materialIDSlotMapping.end()
			&& existingSlotIt->second < m_materialUsageCounts.size()
			&& m_materialUsageCounts[existingSlotIt->second] > 0u;
		TracyPlot("MaterialManager.IncrementUsage.AlreadyResident", alreadyResident ? int64_t{ 1 } : int64_t{ 0 });
		materialSlot = alreadyResident
			? existingSlotIt->second
			: GetMaterialSlotLocked(materialID, refreshTextureBindings
				? std::optional<PerMaterialCB>{ material.GetData() } : std::nullopt);
		m_materialUsageCounts[materialSlot] += count;
		firstUse = m_materialUsageCounts[materialSlot] == count;
	}
	material.SetOpenPBRMaterialDataIndex(materialSlot);

	const auto activate = [this, materialID, &material] {
		m_activeMaterialsByID[materialID] = &material;
	};
	if (!firstUse) {
		if (OnMaterialAcceptanceDomain()) activate();
		else PostMaterialMutation([this, materialID, target = &material] {
			m_activeMaterialsByID[materialID] = target;
		});
		return materialSlot;
	}

	const auto applyFirstUse = [this, materialID, refreshTextureBindings](Material& target) {
		m_activeMaterialsByID[materialID] = &target;
		if (refreshTextureBindings) {
			// The row is gated on its texture bindings by the graph, so it does
			// not matter that this now happens a slice later than the caller.
			FlushDirtyMaterial(target, true);
			return;
		}
		UpdateMaterialTextureUsage(target, 1);
		TrackMaterialTextureAssets(target, 1);
		MarkMaterialDirty(target);
	};
	if (OnMaterialAcceptanceDomain()) {
		applyFirstUse(material);
		return materialSlot;
	}
	PostMaterialMutation([this, applyFirstUse, target = &material] { applyFirstUse(*target); });
	return materialSlot;
}

void MaterialManager::RegisterMaterialSource(const std::shared_ptr<Material>& material) {
	if (!material) return;
	const auto materialID = material->GetMaterialID();
	if (OnMaterialAcceptanceDomain()) {
		m_ingestedMaterialSourcesByID[materialID] = material;
		return;
	}
	// Weak, as the map stores it: posting must not extend the material's life.
	PostMaterialMutation([this, materialID, weak = std::weak_ptr<Material>(material)] {
		m_ingestedMaterialSourcesByID[materialID] = weak;
	});
}

void MaterialManager::SetRendererStateServices(br::render::RendererStateRequestService* requests,
	std::shared_ptr<org::runtime::IUploadService> uploads) {
	m_rendererStateRequests = requests;
	m_uploadService = uploads;
	if (requests && !m_materialBufferFamilies[0]) {
		m_materialBufferFamilies[0] = std::make_unique<br::render::VersionedBufferFamily>(requests->VersionedBuffers(),
			br::render::VersionedBufferFamily::Config{
				{ br::render::ArtifactKind::BufferVersion, 0, br::render::kMaterialBaseTableVariant },
				"Published::PerMaterialDataBuffer", sizeof(PerMaterialCB), false, false,
				br::render::PublishedFragmentKind::Materials,
				br::render::PublishedResourceUsage::ShaderResource, br::render::kMaterialBaseTableVariant });
		m_materialBufferFamilies[1] = std::make_unique<br::render::VersionedBufferFamily>(requests->VersionedBuffers(),
			br::render::VersionedBufferFamily::Config{
				{ br::render::ArtifactKind::BufferVersion, 0, br::render::kMaterialEvalTableVariant },
				"Published::PerMaterialEvalDataBuffer", sizeof(PerMaterialEvalCB), false, false,
				br::render::PublishedFragmentKind::Materials,
				br::render::PublishedResourceUsage::ShaderResource, br::render::kMaterialEvalTableVariant });
		m_materialBufferFamilies[2] = std::make_unique<br::render::VersionedBufferFamily>(requests->VersionedBuffers(),
			br::render::VersionedBufferFamily::Config{
				{ br::render::ArtifactKind::BufferVersion, 0, br::render::kMaterialOpenPbrTableVariant },
				"Published::PerMaterialOpenPBRDataBuffer", sizeof(PerMaterialOpenPBRCB), false, false,
				br::render::PublishedFragmentKind::Materials,
				br::render::PublishedResourceUsage::ShaderResource, br::render::kMaterialOpenPbrTableVariant });
		m_materialBufferFamilies[3] = std::make_unique<br::render::VersionedBufferFamily>(requests->VersionedBuffers(),
			br::render::VersionedBufferFamily::Config{
				{ br::render::ArtifactKind::BufferVersion, 0, br::render::kMaterialSlabTableVariant },
				"Published::PerMaterialSlabDataBuffer", sizeof(PerMaterialSlabCB), false, false,
				br::render::PublishedFragmentKind::Materials,
				br::render::PublishedResourceUsage::ShaderResource, br::render::kMaterialSlabTableVariant });
		m_materialBaseJournal.SetBackingPool(m_materialBufferFamilies[0]->Configuration().pool);
		m_materialEvalJournal.SetBackingPool(m_materialBufferFamilies[1]->Configuration().pool);
		m_materialOpenPbrJournal.SetBackingPool(m_materialBufferFamilies[2]->Configuration().pool);
		m_materialBufferFamilies[4] = std::make_unique<br::render::VersionedBufferFamily>(requests->VersionedBuffers(),
			br::render::VersionedBufferFamily::Config{
				{ br::render::ArtifactKind::BufferVersion, 0, br::render::kMaterialBindingSpanTableVariant },
				"Published::PerMaterialBindingSpanBuffer", sizeof(::materials::MaterialBindingSpanEntry), false, false,
				br::render::PublishedFragmentKind::Materials,
				br::render::PublishedResourceUsage::ShaderResource, br::render::kMaterialBindingSpanTableVariant });
		m_materialBufferFamilies[5] = std::make_unique<br::render::VersionedBufferFamily>(requests->VersionedBuffers(),
			br::render::VersionedBufferFamily::Config{
				{ br::render::ArtifactKind::BufferVersion, 0, br::render::kMaterialCoverageTableVariant },
				"Published::PerMaterialCoverageBuffer", sizeof(PerMaterialCoverageCB), false, false,
				br::render::PublishedFragmentKind::Materials,
				br::render::PublishedResourceUsage::ShaderResource, br::render::kMaterialCoverageTableVariant });
		m_materialSlabJournal.SetBackingPool(m_materialBufferFamilies[3]->Configuration().pool);
		m_materialBindingSpanJournal.SetBackingPool(m_materialBufferFamilies[4]->Configuration().pool);
		m_materialCoverageJournal.SetBackingPool(m_materialBufferFamilies[5]->Configuration().pool);
	}
	if (m_textureStreamingManager) m_textureStreamingManager->SetRendererStateRequestService(requests, uploads);
}

void MaterialManager::SetDescriptorService(std::shared_ptr<org::runtime::IDescriptorService> descriptors) {
	if (m_descriptorService == descriptors) return;
	m_descriptorService = std::move(descriptors);
	if (m_textureStreamingManager) m_textureStreamingManager->SetDescriptorService(m_descriptorService);
	// Every existing material's descriptor indices are now stale.
	RedirtyAllMaterials();
}

void MaterialManager::RedirtyAllMaterials() {
	// Re-dirtying walks the acceptance domain's own maps, so it runs there.
	const auto redirtyAll = [this] {
		for (const auto& [materialID, material] : m_activeMaterialsByID) {
			if (material && m_dirtyMaterialIDSet.insert(materialID).second)
				m_dirtyMaterialIDs.push_back(materialID);
		}
		for (const auto& [materialID, weakMaterial] : m_ingestedMaterialSourcesByID) {
			if (!weakMaterial.expired() && m_dirtyMaterialIDSet.insert(materialID).second)
				m_dirtyMaterialIDs.push_back(materialID);
		}
	};
	if (OnMaterialAcceptanceDomain()) {
		redirtyAll();
		ScheduleDirtyMaterialFlush();
		return;
	}
	PostMaterialMutation(redirtyAll);
}

MaterialTextureFallbacks MaterialManager::TextureFallbacks() const {
	const auto packed = m_textureFallbackIndices.load(std::memory_order_acquire);
	if (packed == kNoTextureFallbacks) return {};
	return { static_cast<uint32_t>(packed & 0xffffffffull), static_cast<uint32_t>(packed >> 32u) };
}

void MaterialManager::CreateTextureFallbacks(TextureFactory& textureFactory) {
	if (m_textureFallbackIndices.load(std::memory_order_acquire) != kNoTextureFallbacks) return;
	// 4x4, one level, uploaded and made shader-ready by the material transfer service like any material texture.
	const auto makeFallback = [&](std::array<uint8_t, 4> texel, const char* name) {
		constexpr uint32_t kExtent = 4u;
		org::TextureDescription desc;
		desc.channels = 4;
		desc.format = rhi::Format::R8G8B8A8_UNorm;
		desc.hasSRV = true;
		desc.generateMipMaps = false;
		desc.imageDimensions.push_back({ kExtent, kExtent, kExtent * 4u, kExtent * kExtent * 4u });
		auto bytes = std::make_shared<std::vector<uint8_t>>();
		bytes->reserve(kExtent * kExtent * 4u);
		for (uint32_t texelIndex = 0; texelIndex < kExtent * kExtent; ++texelIndex)
			bytes->insert(bytes->end(), texel.begin(), texel.end());
		return textureFactory.CreateMaterialResidentPixelBuffer(
			std::move(desc), TextureFactory::TextureInitialData::FromBytes({ std::move(bytes) }), name, 1u);
	};
	m_whiteFallbackTexture = makeFallback({ 255u, 255u, 255u, 255u }, "Material Fallback White");
	m_flatNormalFallbackTexture = makeFallback({ 128u, 128u, 255u, 128u }, "Material Fallback Flat Normal");
	const uint64_t white = m_whiteFallbackTexture->GetSRVInfo(0).slot.index;
	const uint64_t flatNormal = m_flatNormalFallbackTexture->GetSRVInfo(0).slot.index;
	m_textureFallbackIndices.store(white | (flatNormal << 32u), std::memory_order_release);
	// Materials built before now bound no fallbacks.
	RedirtyAllMaterials();
}

void MaterialManager::AppendTextureDisplayRequirements(
	const Material& material, std::vector<br::render::ArtifactRequirement>& requirements) {
	const auto quality = (material.Technique().compileFlags & MaterialCompileFlags::MaterialCompileAlphaTest) != 0u
		? br::render::TextureDisplayQuality::AlphaCoverage
		: br::render::TextureDisplayQuality::AnyImage;
	for (const auto& texture : CollectMaterialTextureAssets(material)) {
		const auto streamingTextureID = texture ? texture->GetStreamingTextureID() : 0u;
		// Unstreamed textures never pass through the binding publication boundary.
		if (streamingTextureID == 0u) continue;
		const auto address = br::render::TextureDisplayGateAddress(streamingTextureID, quality);
		if (std::ranges::any_of(requirements, [&](const auto& existing) { return existing.key == address; })) continue;
		requirements.push_back(br::render::LatestAtLeast(address, 1u, br::render::ArtifactReadiness::CpuReady));
	}
}

void br::render::AppendTextureDisplayRequirements(
	const Material& material, std::vector<ArtifactRequirement>& requirements) {
	MaterialManager::AppendTextureDisplayRequirements(material, requirements);
}

br::render::MaterialUsageCapture MaterialManager::CaptureMaterialUsage(
	Material& material, unsigned int count, bool refreshTextureBindings) {
	if (!m_descriptorService) {
		throw std::runtime_error("MaterialManager: descriptor service unavailable while capturing material usage");
	}
	// No manager state is read here beyond the descriptor service, which is
	// installed once during startup: everything else comes from the Material
	// itself. This used to serialize against the whole acceptance-domain flush.
	// Each template admits its material separately, so captures of one material
	// can run concurrently; the refresh rewrites the material's descriptor tuple.
	static std::array<std::mutex, 64> captureStripes;
	std::scoped_lock captureLock(captureStripes[material.GetMaterialID() % captureStripes.size()]);
	const auto fallbacks = TextureFallbacks();
	if (refreshTextureBindings) material.RefreshTextureBindings(m_descriptorService.get(), fallbacks);
	br::render::MaterialUsageCapture capture{};
	auto& entry = capture.entry;
	entry.materialID = material.GetMaterialID();
	entry.count = count;
	entry.base = material.GetData();
	entry.evaluation = BuildMaterialEvalData(material);
	entry.openPbr = BuildOpenPBRMaterialData(material, *m_descriptorService, fallbacks);
	entry.slab = material.GetSlabRow();
	entry.bindings = BuildMaterialBindingEntries(material, entry.openPbr, *m_descriptorService, fallbacks);
	entry.compileFlags = material.Technique().compileFlags;
	entry.programSource = material.GetProgramSource();
	entry.name = material.GetName();
	capture.textureServiceInputs = CollectMaterialTextureAssets(material);
	entry.retainedTextureResources = CollectMaterialTextureResources(material);
	entry.textureBindings.reserve(capture.textureServiceInputs.size());
	for (const auto& texture : capture.textureServiceInputs) {
		if (!texture) continue;
		const auto binding = texture->GetPublishedBindingSnapshot();
		if (texture->GetStreamingTextureID() == 0 || binding.bindingRevision == 0 ||
			!binding.image || !binding.image->HasValidBackingResource()) continue;
		const auto imageIndex = binding.image && binding.image->HasValidBackingResource()
			? binding.image->GetSRVInfo(0).slot.index : UINT32_MAX;
		entry.textureBindings.push_back({
			texture->GetStreamingTextureID(), binding.bindingRevision, imageIndex,
			texture->SamplerDescriptorIndex(*m_descriptorService) });
	}
	return capture;
}

std::shared_ptr<const br::render::MaterialUsageReservation>
MaterialManager::ReserveMaterialUsage(
	const std::vector<br::render::MaterialUsageCapture>& captures) {
	struct ReservedEntry {
		br::render::MaterialUsageBatchEntry entry;
		std::uint32_t slot = 0;
	};
	struct ReservedBindings {
		std::uint32_t materialID = 0;
		std::vector<std::uint64_t> bindingIDs;
		std::vector<std::uint32_t> streamingTextureIDs;
	};
	auto result = std::make_shared<br::render::PublishedMaterialUsageBatch>();
	std::vector<ReservedBindings> reserved;
	std::vector<ReservedEntry> entries;
	{
		// Registry only. RegisterTextureBinding used to run inside this lock,
		// which held it across another subsystem's locks for every texture of
		// every captured material.
		RegistryLock registryLock(m_registryMutex);
		std::unordered_set<std::uint32_t> materialIDs;
		for (const auto& capture : captures) {
			const auto& entry = capture.entry;
			if (entry.materialID == 0 || entry.count == 0 ||
				!materialIDs.insert(entry.materialID).second) return {};
			const auto existing = m_materialIDSlotMapping.find(entry.materialID);
			const auto current = existing != m_materialIDSlotMapping.end() &&
				existing->second < m_materialUsageCounts.size()
				? static_cast<std::uint64_t>(m_materialUsageCounts[existing->second]) : 0u;
			const auto pending = m_pendingMaterialUsageCounts[entry.materialID];
			if (current + pending + entry.count >
				(std::numeric_limits<unsigned int>::max)()) return {};
		}
		reserved.reserve(captures.size());
		entries.reserve(captures.size());
		result->materialSlots.reserve(captures.size());
		for (const auto& capture : captures) {
			const auto& entry = capture.entry;
			const auto existing = m_materialIDSlotMapping.find(entry.materialID);
			const bool alreadyResident = existing != m_materialIDSlotMapping.end() &&
				existing->second < m_materialUsageCounts.size() &&
				m_materialUsageCounts[existing->second] != 0u;
			if (existing == m_materialIDSlotMapping.end())
				m_materialReservationOwnedIDs.insert(entry.materialID);
			const auto slot = GetMaterialSlotLocked(entry.materialID, entry.base);
			m_pendingMaterialUsageCounts[entry.materialID] += entry.count;
			entries.push_back({ entry, slot });
			result->materialSlots.emplace_back(entry.materialID, slot);
			ReservedBindings material{ .materialID = entry.materialID };
			if (alreadyResident || !m_textureStreamingManager) {
				reserved.push_back(std::move(material));
				continue;
			}
			const bool alphaTested =
				(entry.compileFlags & MaterialCompileFlags::MaterialCompileAlphaTest) != 0u;
			for (const auto& texture : capture.textureServiceInputs) {
				if (!texture || texture->GetStreamingTextureID() == 0u) continue;
				const auto bindingID = m_textureStreamingManager->RegisterTextureBinding(
					texture, {}, "material-reservation:" + std::to_string(entry.materialID),
					TextureStreamingBindingOptions{
						.requiresExactGraphPublication = true,
						.alphaTested = alphaTested });
				if (bindingID == 0u) continue;
				material.bindingIDs.push_back(bindingID);
				material.streamingTextureIDs.push_back(texture->GetStreamingTextureID());
			}
			reserved.push_back(std::move(material));
		}
		std::ranges::sort(result->materialSlots);
	}
	auto weakLifetime = std::weak_ptr<void>(m_reservationLifetime);
	return std::make_shared<br::render::MaterialUsageReservation>(
		result,
		[this, weakLifetime, entries = std::move(entries),
			reserved = std::move(reserved)](bool commit) mutable {
			if (weakLifetime.expired()) return !commit;
			// Commit runs in the graph's acceptance callback on
			// TaskDomain::MaterialAcceptance; rollback can run anywhere, so it
			// takes the registry lock for the counts it unwinds.
			RegistryLock registryLock(m_registryMutex);
			if (!commit) {
				if (m_textureStreamingManager) {
					for (const auto& material : reserved)
						m_textureStreamingManager->UnregisterTextureBindings(material.bindingIDs);
				}
				for (const auto& reservedEntry : entries) {
					const auto materialID = reservedEntry.entry.materialID;
					auto pending = m_pendingMaterialUsageCounts.find(materialID);
					if (pending != m_pendingMaterialUsageCounts.end()) {
						pending->second -= reservedEntry.entry.count;
						if (pending->second == 0) m_pendingMaterialUsageCounts.erase(pending);
					}
					const auto mapping = m_materialIDSlotMapping.find(materialID);
					if (!m_pendingMaterialUsageCounts.contains(materialID) &&
						mapping != m_materialIDSlotMapping.end() &&
						mapping->second < m_materialUsageCounts.size() &&
						m_materialUsageCounts[mapping->second] == 0 &&
						m_materialReservationOwnedIDs.erase(materialID) != 0) {
						// Authoring state: hand the reset to the acceptance domain
						// rather than writing it from whatever thread released
						// the reservation.
						m_slotsNeedingSignatureReset.push(mapping->second);
						// Freed after the mutations already posted, which may include this material's retirement from
						// DecrementMaterialUsageCount (stage 2d): a new owner must not take the slot before it ran.
						PostMaterialMutation([this, slot = mapping->second] { ReleaseRetiredMaterialSlot(slot); });
						m_materialIDSlotMapping.erase(mapping);
					}
				}
				basic_telemetry::AddCounter("SARP.Material.UsageReservation.Cancelled");
				return true;
			}
			for (const auto& reservedEntry : entries) {
				const auto mapping = m_materialIDSlotMapping.find(reservedEntry.entry.materialID);
				const auto pending = m_pendingMaterialUsageCounts.find(reservedEntry.entry.materialID);
				if (mapping == m_materialIDSlotMapping.end() || mapping->second != reservedEntry.slot ||
					pending == m_pendingMaterialUsageCounts.end() ||
					pending->second < reservedEntry.entry.count ||
					reservedEntry.slot >= m_materialUsageCounts.size() ||
					m_materialUsageCounts[reservedEntry.slot] >
						(std::numeric_limits<unsigned int>::max)() - reservedEntry.entry.count) return false;
			}
			for (const auto& reservedEntry : entries) {
				const auto& entry = reservedEntry.entry;
				auto pending = m_pendingMaterialUsageCounts.find(entry.materialID);
				pending->second -= entry.count;
				if (pending->second == 0) m_pendingMaterialUsageCounts.erase(pending);
				const bool firstUse = m_materialUsageCounts[reservedEntry.slot] == 0;
				m_materialUsageCounts[reservedEntry.slot] += entry.count;
				m_materialReservationOwnedIDs.erase(entry.materialID);
				if (firstUse) {
					m_trackedMaterialTextures[entry.materialID] = entry.retainedTextureResources;
					++m_trackedTexturesRevision;
					const auto sourceRevision = ++m_materialRowSourceRevisions[entry.materialID];
					if (!ApplyMaterialRowArtifactLocked({ entry.materialID, reservedEntry.slot, sourceRevision,
						entry.base, entry.evaluation, entry.openPbr, entry.slab, entry.bindings, entry.programSource,
						entry.name })) return false;
				}
			}
			for (auto& material : reserved) {
				if (m_materialTextureStreamingBindingIDs.contains(material.materialID)) {
					if (m_textureStreamingManager)
						m_textureStreamingManager->UnregisterTextureBindings(material.bindingIDs);
					continue;
				}
				m_materialTextureStreamingBindingIDs[material.materialID] =
					std::move(material.bindingIDs);
				m_materialTextureStreamingTextureIDs[material.materialID] =
					std::move(material.streamingTextureIDs);
			}
			basic_telemetry::AddCounter("SARP.Material.UsageReservation.Committed");
			registryLock.Unlock();
			(void)CommitGpuVisibleSnapshot(true);
			return true;
		});
}

MaterialTextureStreamingReadinessStats MaterialManager::GetMaterialTextureStreamingReadinessStats() const {
	return m_textureStreamingManager
		? m_textureStreamingManager->GetTextureStreamingReadinessStats()
		: MaterialTextureStreamingReadinessStats{};
}

bool MaterialManager::ApplyMaterialRowArtifact(const br::render::MaterialRowArtifact& row) {
	// Reached from the row reservation's acceptance callback, which the graph
	// dispatches on TaskDomain::MaterialAcceptance.
	RegistryLock registryLock(m_registryMutex);
	return ApplyMaterialRowArtifactLocked(row);
}

bool MaterialManager::ApplyMaterialRowArtifactLocked(const br::render::MaterialRowArtifact& row) {
	// The slot and usage-count reads below are registry state, so the caller
	// holds m_registryMutex. It must not drain posted mutations here: those
	// take that same lock, which is not recursive.
	MaterialAcceptanceScope acceptance;
	const auto expected = m_materialRowSourceRevisions.find(row.materialID);
	if (expected == m_materialRowSourceRevisions.end()) {
		basic_telemetry::AddCounter("SARP.Material.RowApplyRejected.MissingSource");
		NoteRowRefused(row, "MissingSource");
		return false;
	}
	if (expected->second != row.sourceRevision) {
		basic_telemetry::AddCounter("SARP.Material.RowApplyRejected.StaleSource");
		NoteRowRefused(row, "StaleSource");
		return false;
	}
	const auto slot = m_materialIDSlotMapping.find(row.materialID);
	if (slot == m_materialIDSlotMapping.end() || slot->second != row.materialSlot) {
		basic_telemetry::AddCounter("SARP.Material.RowApplyRejected.SlotMismatch");
		NoteRowRefused(row, "SlotMismatch");
		return false;
	}
	if (row.materialSlot >= m_materialUsageCounts.size() || m_materialUsageCounts[row.materialSlot] == 0u) {
		basic_telemetry::AddCounter("SARP.Material.RowApplyRejected.NotLive");
		NoteRowRefused(row, "NotLive");
		return false;
	}
	if (row.materialSlot >= m_materialUploadSignatures.size())
		m_materialUploadSignatures.resize(static_cast<std::size_t>(row.materialSlot) + 1u);
	auto& signature = m_materialUploadSignatures[row.materialSlot];
	signature.materialData = row.base;
	signature.evalData = row.evaluation;
	signature.openPBRData = row.openPbr;
	signature.slabData = row.slab;
	signature.bindings = row.bindings;
	signature.valid = true;
	JournalMaterialRow(row.materialSlot);
	m_rowsApplied.fetch_add(1, std::memory_order_relaxed);
	OfferRowToContentPrograms(row);
	++m_materialRowsAppliedSinceGraphSnapshot;
	basic_telemetry::AddCounter("SARP.Material.RowApplyAccepted");
	basic_telemetry::SetGauge("SARP.Material.RowApplyAccepted.MaxSlot",
		static_cast<std::int64_t>(row.materialSlot));
	// Row acceptance only dirties the aggregate material snapshot. Forcing a
	// graph request here caused the single RendererState lane to alternate a
	// partial table commit with each cooperative acceptance-mailbox slice during
	// bulk import. The commit's bounded quiet-window still guarantees progress,
	// while allowing rows from several slices to share one immutable snapshot.
	ScheduleGpuVisibleSnapshotCommit(false);
	return true;
}

void MaterialManager::UpdateMaterialDataBuffer(Material& material) {
	if (OnMaterialAcceptanceDomain()) {
		FlushDirtyMaterial(material);
		return;
	}
	// Flushing builds constant buffers, journals a row and submits to the graph;
	// it belongs to the acceptance domain. Mark dirty and let the flush pick it
	// up rather than performing that work on the caller's thread.
	MarkMaterialDirty(material);
}

void MaterialManager::FlushDirtyMaterial(Material& material, bool refreshTextureBindings) {
	ZoneScopedN("MaterialManager::FlushDirtyMaterial");
	ZoneValue(material.GetMaterialID());
	const unsigned int materialSlot = GetMaterialSlot(material.GetMaterialID());
	material.SetOpenPBRMaterialDataIndex(materialSlot);
	// Collected once and reused for the change test, the binding registration and
	// the graph requirements below. Each of those used to walk the material's
	// textures again, so a single flush built this list three times.
	const auto textureAssets = CollectMaterialTextureAssets(material);
	const bool textureAssetsChanged = MaterialTextureAssetBindingsChanged(material, textureAssets);
	const bool refreshedTextures = refreshTextureBindings || textureAssetsChanged;
	if (textureAssetsChanged) {
		{
			// Untracking reads the stored binding IDs and ignores the asset list,
			// so there is nothing to collect for it.
			ZoneScopedN("MaterialManager::FlushDirtyMaterial::UntrackTextureBindings");
			UntrackMaterialTextureAssets(material.GetMaterialID());
		}
		{
			ZoneScopedN("MaterialManager::FlushDirtyMaterial::TrackTextureBindings");
			TrackMaterialTextureAssets(material.GetMaterialID(), textureAssets,
				(material.Technique().compileFlags & MaterialCompileFlags::MaterialCompileAlphaTest) != 0u,
				1);
		}
	}

	PerMaterialCB materialData{};
	PerMaterialEvalCB evalData{};
	PerMaterialOpenPBRCB openPBRData{};
	const PerMaterialSlabCB slabData = material.GetSlabRow();
	std::vector<::materials::MaterialBindingSpanEntry> bindings;
	{
		ZoneScopedN("MaterialManager::FlushDirtyMaterial::BuildMaterialCBs");
		{
			ZoneScopedN("MaterialManager::FlushDirtyMaterial::RefreshTextureBindings");
			material.RefreshTextureBindings(m_descriptorService.get(), TextureFallbacks());
		}
		{
			ZoneScopedN("MaterialManager::FlushDirtyMaterial::BuildMaterialCBs::Base");
			materialData = material.GetData();
		}
		{
			ZoneScopedN("MaterialManager::FlushDirtyMaterial::BuildMaterialCBs::Eval");
			evalData = BuildMaterialEvalData(material);
		}
		{
			ZoneScopedN("MaterialManager::FlushDirtyMaterial::BuildMaterialCBs::OpenPBR");
			if (!m_descriptorService) {
				throw std::runtime_error("MaterialManager: descriptor service unavailable while publishing material data");
			}
			openPBRData = BuildOpenPBRMaterialData(material, *m_descriptorService, TextureFallbacks());
			bindings = BuildMaterialBindingEntries(material, openPBRData, *m_descriptorService, TextureFallbacks());
		}
	}
	if (materialSlot >= m_materialUploadSignatures.size()) {
		ZoneScopedN("MaterialManager::FlushDirtyMaterial::ResizeSignatures");
		m_materialUploadSignatures.resize(static_cast<size_t>(materialSlot) + 1u);
	}

	auto& signature = m_materialUploadSignatures[materialSlot];
	bool dataChanged = false;
	{
		ZoneScopedN("MaterialManager::FlushDirtyMaterial::CompareUploadSignature");
		dataChanged =
			!signature.valid ||
			!BytewiseEqual(signature.materialData, materialData) ||
			!BytewiseEqual(signature.evalData, evalData) ||
			!BytewiseEqual(signature.openPBRData, openPBRData) ||
			!BytewiseEqual(signature.slabData, slabData) ||
			signature.bindings != bindings;
	}
	// ToCacheDescription copies every texture path, name and UV set of the
	// material. Its only consumers are the diagnostic blocks below, all of which
	// are inert in a normal run, so it is built only when one of them can fire.
	// A material identified as an atlas-height material purely by its height-map
	// path, with no trace filter configured, now skips an spdlog::info line it
	// used to emit; nothing else changes.
	const bool materialDiagnosticsPossible =
		!MaterialTextureTraceFilter().empty() ||
		materialData.objectSurfaceSamplingMode ==
			static_cast<std::uint32_t>(ObjectSurfaceSamplingMode::AtlasBakedHeight) ||
		(materialData.geometricDisplacementEnabled != 0u &&
			(materialData.materialFlags & MaterialFlags::MATERIAL_TERRAIN) == 0u);
	const auto descForAtlasDebug = materialDiagnosticsPossible
		? material.ToCacheDescription() : MaterialDescription{};
	if (ShouldTraceMaterialTexture(descForAtlasDebug.baseColor.sourcePath) ||
		ShouldTraceMaterialTexture(descForAtlasDebug.normal.sourcePath)) {
		auto textureState = [](const std::shared_ptr<TextureAsset>& texture) {
			if (!texture) {
				return std::string("texture=null");
			}
			const auto published = texture->GetPublishedBindingSnapshot();
			const auto prepared = texture->PreparedImagePtr();
			const auto streaming = texture->GetStreamingState();
			const auto pending = texture->GetPendingDebugInfo();
			const auto srv = [](const std::shared_ptr<org::PixelBuffer>& image) {
				return image && image->HasValidBackingResource()
					? image->GetSRVInfo(0).slot.index
					: UINT32_MAX;
			};
			return fmt::format(
				"streamingID={} bindingRevision={} publishedRevision={} publishedResource={} publishedSrv={} "
				"preparedResource={} preparedSrv={} residentTopMip={} requestedTopMip={} pendingTopMip={} "
				"usable={} fallback={} pendingWork={} processing={} reload={} directStorage={} "
				"initialData='{}' loadPath={} uploadPath={}",
				texture->GetStreamingTextureID(),
				texture->GetBindingRevision(),
				published.bindingRevision,
				published.image ? published.image->GetGlobalResourceID() : 0u,
				srv(published.image),
				prepared ? prepared->GetGlobalResourceID() : 0u,
				srv(prepared),
				streaming.residency.residentTopMip,
				streaming.requestedTopMip,
				streaming.pendingTopMip,
				texture->HasUsableImage(),
				texture->IsUsingFallbackImage(),
				texture->HasPendingUploadWork(),
				pending.processingState,
				pending.reloadState,
				pending.directStorageState,
				pending.initialData,
				pending.loadPath,
				pending.uploadPath);
		};
		spdlog::info(
			"SARP material texture trace: materialID={} slot={} name='{}' dataChanged={} refreshedTextures={} "
			"flags=0x{:x} compileFlags=0x{:x} baseFactor=({},{},{},{}) baseChannels=({},{},{},{}) "
			"baseUv={} normalUv={} basePath='{}' baseCB=(descriptor={},sampler={},streamingID={}) baseState=[{}] "
			"normalPath='{}' normalCB=(descriptor={},streamingID={}) normalState=[{}]",
			material.GetMaterialID(),
			materialSlot,
			descForAtlasDebug.name,
			dataChanged,
			refreshedTextures,
			materialData.materialFlags,
			static_cast<std::uint64_t>(material.Technique().compileFlags),
			materialData.baseColorFactor.x,
			materialData.baseColorFactor.y,
			materialData.baseColorFactor.z,
			materialData.baseColorFactor.w,
			materialData.baseColorChannels.x,
			materialData.baseColorChannels.y,
			materialData.baseColorChannels.z,
			materialData.baseColorChannels.w,
			materialData.baseColorUvSetIndex,
			materialData.normalUvSetIndex,
			descForAtlasDebug.baseColor.sourcePath,
			materialData.baseColorTextureIndex,
			materialData.baseColorSamplerIndex,
			materialData.baseColorStreamingTextureID,
			textureState(descForAtlasDebug.baseColor.texture),
			descForAtlasDebug.normal.sourcePath,
			materialData.normalTextureIndex,
			materialData.normalStreamingTextureID,
			textureState(descForAtlasDebug.normal.texture));

		const auto& readbackPath = MaterialTextureReadbackPath();
		const auto& baseTexture = descForAtlasDebug.baseColor.texture;
		if (ShouldTraceMaterialTexture(descForAtlasDebug.baseColor.sourcePath) && baseTexture) {
			m_traceBaseColorTexture = baseTexture;
		}
		if (!readbackPath.empty() &&
			ShouldTraceMaterialTexture(descForAtlasDebug.baseColor.sourcePath) &&
			baseTexture &&
			baseTexture->GetStreamingState().residency.residentTopMip == 0u) {
			const auto published = baseTexture->GetPublishedBindingSnapshot().image;
			if (published && published->HasValidBackingResource()) {
				const uint64_t resourceID = published->GetGlobalResourceID();
				if (m_requestTextureReadback && m_traceReadbackResourceIDs.insert(resourceID).second) {
					spdlog::info(
						"SARP material texture trace: requesting published base-color readback resource={} path='{}'.",
						resourceID,
						descForAtlasDebug.baseColor.sourcePath);
					m_requestTextureReadback(
						published,
						readbackPath,
						[resourceID, readbackPath]() {
							spdlog::info(
								"SARP material texture trace: completed published base-color readback resource={} output='{}'.",
								resourceID,
								std::filesystem::path(readbackPath).string());
						});
				}
			}
		}
	}
	const bool isObjectReyesAtlasHeightMaterial =
		descForAtlasDebug.heightMap.sourcePath.find("object_reyes_atlas_height") != std::string::npos ||
		descForAtlasDebug.heightMap.uvSetName == "__object_reyes_atlas_height" ||
		materialData.objectSurfaceSamplingMode == static_cast<std::uint32_t>(ObjectSurfaceSamplingMode::AtlasBakedHeight);
	if ((dataChanged || textureAssetsChanged) && m_rendererStateRequests) {
		auto input = std::make_shared<br::render::MaterialRowInput>();
		input->materialID = material.GetMaterialID();
		input->materialSlot = materialSlot;
		input->sourceRevision = ++m_materialRowSourceRevisions[input->materialID];
		input->base = materialData;
		input->evaluation = evalData;
		input->openPbr = openPBRData;
		input->slab = slabData;
		input->bindings = bindings;
		auto row = std::make_shared<br::render::MaterialRowArtifact>();
		row->materialID = input->materialID;
		row->materialSlot = input->materialSlot;
		row->sourceRevision = input->sourceRevision;
		row->base = input->base;
		row->evaluation = input->evaluation;
		row->openPbr = input->openPbr;
		row->slab = input->slab;
		row->bindings = input->bindings;
		row->programSource = material.GetProgramSource();
		row->name = material.GetName();
		const auto weakLifetime = std::weak_ptr<void>(m_reservationLifetime);
		input->reservation = std::make_shared<br::render::MaterialRowReservation>(
			row, [this, weakLifetime, row](bool commit) {
				if (weakLifetime.expired()) return !commit;
				if (!commit) {
					basic_telemetry::AddCounter("SARP.Material.RowReservation.Cancelled");
					return true;
				}
				const bool applied = ApplyMaterialRowArtifact(*row);
				basic_telemetry::AddCounter(applied
					? "SARP.Material.RowReservation.Committed"
					: "SARP.Material.RowReservation.CommitFailed");
				return applied;
			});
		// A material row must not publish ahead of the textures it references.
		// This edge is what makes that the graph's job: the row stays Blocked
		// until every referenced binding reaches UploadSubmitted, and the graph
		// re-queues the row by itself when a binding publishes a newer version,
		// so no texture-to-material dirty propagation is needed.
		//
		// LatestAtLeast rather than Exact, for the reason the static-import path
		// documents: a texture successor can be published between this capture
		// and admission, and an unleased exact requirement would then name a
		// reclaimed version forever. The descriptor indices in the row are
		// verified against the selected binding by the producer.
		std::vector<br::render::ArtifactRequirement> bindingRequirements;
		std::unordered_set<std::uint32_t> requiredStreamingTextureIDs;
		for (const auto& texture : textureAssets) {
			if (!texture) continue;
			const auto streamingTextureID = texture->GetStreamingTextureID();
			// A texture with no streaming ID is not registered for streaming and
			// will never publish a binding, so requiring one would block forever.
			// Every texture that does have one had a binding registered by
			// TrackMaterialTextureAssets, so a binding is guaranteed to arrive.
			if (streamingTextureID == 0u) continue;
			if (!requiredStreamingTextureIDs.insert(streamingTextureID).second) continue;
			// Deliberately not skipped when no binding has been published yet:
			// that is exactly the case this gate exists for. A minimum of 1 means
			// "any published binding", so a material whose textures have not
			// loaded stays Blocked instead of publishing against nothing.
			const auto binding = texture->GetPublishedBindingSnapshot();
			bindingRequirements.push_back(br::render::LatestAtLeast(
				br::render::ArtifactAddress{
					br::render::ArtifactKind::TextureBinding, streamingTextureID, 0 },
				(std::max<std::uint64_t>)(binding.bindingRevision, 1u),
				br::render::ArtifactReadiness::UploadSubmitted));
		}
		basic_telemetry::Record("SARP.Material.RowTextureDependencies",
			static_cast<std::uint64_t>(bindingRequirements.size()));
		std::uint64_t fingerprint = 1469598103934665603ull;
		const auto mix = [&fingerprint](const auto& value) {
			for (const auto byte : std::as_bytes(std::span(&value, 1))) {
				fingerprint ^= static_cast<std::uint8_t>(byte);
				fingerprint *= 1099511628211ull;
			}
		};
		mix(input->base); mix(input->evaluation); mix(input->openPbr); mix(input->slab);
		for (const auto& binding : input->bindings) mix(binding);
		fingerprint ^= input->sourceRevision;
		// The requirement set is part of the request's identity: two requests for
		// the same revision with different texture closures are a conflict, not a
		// duplicate, and the graph rejects a mismatched recipe on that basis.
		for (const auto& requirement : bindingRequirements) {
			fingerprint ^= requirement.key.primaryID + 0x9e3779b97f4a7c15ull +
				(fingerprint << 6u) + (fingerprint >> 2u);
			fingerprint ^= requirement.minimumRevision + 0x9e3779b97f4a7c15ull +
				(fingerprint << 6u) + (fingerprint >> 2u);
		}
		if (!fingerprint) fingerprint = 1;
		const auto materialID = input->materialID;
		const auto sourceRevision = input->sourceRevision;
		auto payload = br::render::ArtifactPayload::Make<br::render::MaterialRowInput>(std::move(input));
		const bool graphRowRequested = static_cast<bool>(m_rendererStateRequests->SubmitLatest({
			{ br::render::ArtifactKind::Material, materialID, 0 }, sourceRevision,
			std::move(bindingRequirements), std::move(payload), fingerprint }));
		if (!graphRowRequested) {
			basic_telemetry::AddCounter("SARP.Material.RowRequestRejected");
		} else {
			basic_telemetry::AddCounter("SARP.Material.RowRequestAccepted");
			m_rowRequestsAccepted.fetch_add(1, std::memory_order_relaxed);
			m_lastRequestedRowMaterial.store(materialID, std::memory_order_relaxed);
			basic_telemetry::SetGauge("SARP.Material.RowRequestAccepted.MaxSlot",
				static_cast<std::int64_t>(materialSlot));
		}
	}
	if (isObjectReyesAtlasHeightMaterial && (dataChanged || refreshedTextures)) {
		static std::atomic<std::uint32_t> loggedAtlasPublications{ 0 };
		const auto logIndex = loggedAtlasPublications.fetch_add(1, std::memory_order_relaxed);
		if (logIndex < 4096u) {
			const auto* heightTexture = descForAtlasDebug.heightMap.texture.get();
			spdlog::info(
				"SARP Object Reyes atlas material publication: id={} slot={} name='{}' base='{}' atlas='{}' dataChanged={} refreshedTextures={} heightIndex={} heightSampler={} heightUv={} heightScale={} geom=[{},{}] geometric={} fallbackHeight={} usableHeight={} objectSurfaceMode={} flags=0x{:x} compileFlags=0x{:x} rasterFlags=0x{:x}.",
				material.GetMaterialID(),
				materialSlot,
				descForAtlasDebug.name,
				descForAtlasDebug.baseColor.sourcePath,
				descForAtlasDebug.heightMap.sourcePath,
				dataChanged ? 1 : 0,
				refreshedTextures ? 1 : 0,
				materialData.heightMapIndex,
				materialData.heightSamplerIndex,
				materialData.heightUvSetIndex,
				materialData.heightMapScale,
				materialData.geometricDisplacementMin,
				materialData.geometricDisplacementMax,
				materialData.geometricDisplacementEnabled,
				heightTexture ? heightTexture->IsUsingFallbackImage() : false,
				heightTexture ? heightTexture->HasUsableImage() : false,
				materialData.objectSurfaceSamplingMode,
				materialData.materialFlags,
				static_cast<std::uint64_t>(material.Technique().compileFlags),
				static_cast<std::uint32_t>(material.Technique().rasterFlags));
		}
	}
	if (dataChanged || textureAssetsChanged) {
		if (materialData.geometricDisplacementEnabled != 0u &&
			(materialData.materialFlags & MaterialFlags::MATERIAL_TERRAIN) == 0u) {
			static std::atomic<std::uint32_t> loggedGeometricMaterials{ 0 };
			const auto logIndex = loggedGeometricMaterials.fetch_add(1, std::memory_order_relaxed);
			const auto& desc = descForAtlasDebug;
			const bool forceAtlasHeightLog =
				desc.heightMap.sourcePath.find("object_reyes_atlas_height") != std::string::npos ||
				desc.heightMap.uvSetName == "__object_reyes_atlas_height";
			if (logIndex < 128u || forceAtlasHeightLog) {
				const auto* heightTexture = desc.heightMap.texture.get();
				spdlog::info(
					"SARP material upload: non-terrain geometric material id={} slot={} name='{}' base='{}' height='{}' flags=0x{:x} compileFlags=0x{:x} rasterFlags=0x{:x} baseIndex={} baseSampler={} normalIndex={} mrIndex=({}, {}) aoIndex={} heightIndex={} heightSampler={} heightUv={} heightChannel={} heightScale={} geomMin={} geomMax={} fallbackHeight={} usableHeight={} reyesUvDensity=({}, {}) objectSurfaceMode={} objectSurfaceDensity={}",
					material.GetMaterialID(),
					materialSlot,
					desc.name,
					desc.baseColor.sourcePath,
					desc.heightMap.sourcePath,
					materialData.materialFlags,
					static_cast<std::uint64_t>(material.Technique().compileFlags),
					static_cast<std::uint32_t>(material.Technique().rasterFlags),
					materialData.baseColorTextureIndex,
					materialData.baseColorSamplerIndex,
					materialData.normalTextureIndex,
					materialData.metallicTextureIndex,
					materialData.roughnessTextureIndex,
					materialData.aoMapIndex,
					materialData.heightMapIndex,
					materialData.heightSamplerIndex,
					materialData.heightUvSetIndex,
					materialData.heightChannel,
					materialData.heightMapScale,
					materialData.geometricDisplacementMin,
					materialData.geometricDisplacementMax,
					heightTexture ? heightTexture->IsUsingFallbackImage() : false,
					heightTexture ? heightTexture->HasUsableImage() : false,
					materialData.reyesUvDensity.x,
					materialData.reyesUvDensity.y,
					materialData.objectSurfaceSamplingMode,
					materialData.objectSurfaceTexelDensity);
			}
		}
	}

	if (dataChanged || textureAssetsChanged || refreshedTextures) {
		ZoneScopedN("MaterialManager::FlushDirtyMaterial::RefreshTextureUsage");
		RefreshMaterialTextureUsage(material);
	}
}

void MaterialManager::RegisterStreamingTexture(const std::shared_ptr<TextureAsset>& texture, TextureFactory& textureFactory) {
	if (!texture) {
		return;
	}

	if (m_textureStreamingManager) {
		m_textureStreamingManager->EnqueueTextureUploadAdvance(texture, "register_streaming_texture");
	}
}

void MaterialManager::DecrementMaterialUsageCount(const Material& material) {
	const uint32_t materialID = material.GetMaterialID();
	// Registry half: the count, and slot recycling once it reaches zero.
	bool reachedZero = false;
	bool releaseSlot = false;
	unsigned int materialSlot = 0;
	{
		RegistryLock registryLock(m_registryMutex);
		materialSlot = GetMaterialSlotLocked(materialID);
		if (materialSlot < m_materialUsageCounts.size() &&
			m_materialUsageCounts[materialSlot] != 0u) {
			m_materialUsageCounts[materialSlot]--;
			reachedZero = m_materialUsageCounts[materialSlot] == 0u;
		}
		if (reachedZero) {
			// A queued graph admission owns this identity/slot reservation even though
			// the currently published usage reached zero. Recycle it only when that
			// reservation commits or is joined and cancelled.
			if (m_pendingMaterialUsageCounts.contains(materialID)) {
				m_materialReservationOwnedIDs.insert(materialID);
			} else {
				// The slot returns to the free list only after the retirement below has run (ReleaseRetiredMaterialSlot).
				// Freed here, a new owner could take it and have its row applied before a posted retirement journals
				// the zero row and unbinds the program row over it (Materials_Cutover.md stage 2d).
				m_materialIDSlotMapping.erase(materialID);
				releaseSlot = true;
			}
		}
	}
	if (!reachedZero) return;

	// Authoring half: texture tracking, the upload signature and the journal.
	const auto retire = [this, materialID, materialSlot](const Material& target) {
		if (m_programTable) m_programTable->UnbindRow(materialSlot);
		if (materialSlot < m_slotCoverage.size()) m_slotCoverage[materialSlot] = {};
		UpdateMaterialTextureUsage(target, -1);
		UntrackMaterialTextureAssets(materialID);
		if (materialSlot < m_materialUploadSignatures.size()) {
			m_materialUploadSignatures[materialSlot].valid = false;
			JournalMaterialRow(materialSlot);
		}
		m_activeMaterialsByID.erase(materialID);
		m_ingestedMaterialSourcesByID.erase(materialID);
		m_dirtyMaterialIDSet.erase(materialID);
		std::erase(m_dirtyMaterialIDs, materialID);
	};
	if (OnMaterialAcceptanceDomain()) {
		retire(material);
		if (releaseSlot) ReleaseRetiredMaterialSlot(materialSlot);
		return;
	}
	// UpdateMaterialTextureUsage only needs the material's texture list, which
	// the caller owns for the duration of this call, so it is resolved now and
	// the rest is applied on the acceptance domain.
	auto textures = CollectMaterialTextureResources(material);
	PostMaterialMutation([this, materialID, materialSlot, releaseSlot, textures = std::move(textures)] {
		if (!releaseSlot) {
			// The slot stayed with a queued admission (m_materialReservationOwnedIDs). If that admission committed while
			// this waited, the material is live in the slot again and there is nothing to retire.
			RegistryLock registryLock(m_registryMutex);
			const auto mapping = m_materialIDSlotMapping.find(materialID);
			if (mapping != m_materialIDSlotMapping.end() && mapping->second == materialSlot &&
				materialSlot < m_materialUsageCounts.size() && m_materialUsageCounts[materialSlot] != 0u) return;
		}
		if (m_programTable) m_programTable->UnbindRow(materialSlot);
		if (materialSlot < m_slotCoverage.size()) m_slotCoverage[materialSlot] = {};
		auto& tracked = m_trackedMaterialTextures[materialID];
		tracked.clear();
		m_trackedMaterialTextures.erase(materialID);
		++m_trackedTexturesRevision;
		UntrackMaterialTextureAssets(materialID);
		if (materialSlot < m_materialUploadSignatures.size()) {
			m_materialUploadSignatures[materialSlot].valid = false;
			JournalMaterialRow(materialSlot);
		}
		m_activeMaterialsByID.erase(materialID);
		m_ingestedMaterialSourcesByID.erase(materialID);
		m_dirtyMaterialIDSet.erase(materialID);
		std::erase(m_dirtyMaterialIDs, materialID);
		if (releaseSlot) ReleaseRetiredMaterialSlot(materialSlot);
	});
}

void MaterialManager::ReleaseRetiredMaterialSlot(unsigned int materialSlot) {
	// Acceptance domain, after the slot's retirement (unbind, zero row) ran: only now may a new owner take the slot.
	RegistryLock registryLock(m_registryMutex);
	m_freeMaterialSlots.push_back(materialSlot);
}

void MaterialManager::UpdateMaterialTextureUsage(const Material& material, int delta) {
	const uint32_t materialId = material.GetMaterialID();
	if (delta > 0) {
		auto textures = CollectMaterialTextureResources(material);
		m_trackedMaterialTextures[materialId] = std::move(textures);
		++m_trackedTexturesRevision;
		return;
	}

	auto trackedIt = m_trackedMaterialTextures.find(materialId);
	if (trackedIt == m_trackedMaterialTextures.end()) {
		return;
	}

	m_trackedMaterialTextures.erase(trackedIt);
	++m_trackedTexturesRevision;
}

bool MaterialManager::MaterialTextureAssetBindingsChanged(const Material& material) const {
	return MaterialTextureAssetBindingsChanged(material, CollectMaterialTextureAssets(material));
}

bool MaterialManager::MaterialTextureAssetBindingsChanged(const Material& material,
	const std::vector<std::shared_ptr<TextureAsset>>& textureAssets) const {
	std::vector<uint32_t> currentTextureIDs;
	currentTextureIDs.reserve(textureAssets.size());
	for (const auto& texture : textureAssets) {
		if (texture && texture->GetStreamingTextureID() != 0u) currentTextureIDs.push_back(texture->GetStreamingTextureID());
	}
	const auto trackedIt = m_materialTextureStreamingTextureIDs.find(material.GetMaterialID());
	return trackedIt == m_materialTextureStreamingTextureIDs.end() || trackedIt->second != currentTextureIDs;
}

void MaterialManager::UntrackMaterialTextureAssets(std::uint32_t materialID) {
	TrackMaterialTextureAssets(materialID, {}, false, -1);
}

void MaterialManager::TrackMaterialTextureAssets(const Material& material, int delta) {
	TrackMaterialTextureAssets(material.GetMaterialID(),
		CollectMaterialTextureAssets(material),
		(material.Technique().compileFlags & MaterialCompileFlags::MaterialCompileAlphaTest) != 0u,
		delta);
}

void MaterialManager::TrackMaterialTextureAssets(
	std::uint32_t materialID,
	const std::vector<std::shared_ptr<TextureAsset>>& textureAssets,
	bool alphaTested,
	int delta) {
	ZoneScopedN("MaterialManager::TrackMaterialTextureAssets");
	ZoneValue(materialID);
	if (delta > 0) {
		if (!m_textureStreamingManager) {
			return;
		}
		std::vector<uint64_t> bindingIDs;
		std::vector<uint32_t> streamingTextureIDs;
		TracyPlot("MaterialManager.TrackedTextureAssetCount", static_cast<int64_t>(textureAssets.size()));
		for (const auto& texture : textureAssets) {
			ZoneScopedN("MaterialManager::TrackMaterialTextureAssets::RegisterBinding");
			ZoneValue(materialID);
			if (!texture) {
				continue;
			}

			const uint32_t streamingTextureID = texture->GetStreamingTextureID();
			if (streamingTextureID == 0u) {
				continue;
			}
			TracyPlot("MaterialManager.RegisterBinding.StreamingTextureID", static_cast<int64_t>(streamingTextureID));
			const uint64_t bindingID = m_textureStreamingManager->RegisterTextureBinding(
				texture,
				{},
				"material:" + std::to_string(materialID),
				TextureStreamingBindingOptions{
					.requiresExactGraphPublication = false,
					.alphaTested = alphaTested,
				});
			if (bindingID != 0u) {
				bindingIDs.push_back(bindingID);
				streamingTextureIDs.push_back(streamingTextureID);
			}
		}
		TracyPlot("MaterialManager.RegisteredBindingCountForMaterial", static_cast<int64_t>(bindingIDs.size()));
		m_materialTextureStreamingBindingIDs[materialID] = std::move(bindingIDs);
		m_materialTextureStreamingTextureIDs[materialID] = std::move(streamingTextureIDs);
		return;
	}

	auto trackedIt = m_materialTextureStreamingBindingIDs.find(materialID);
	if (trackedIt == m_materialTextureStreamingBindingIDs.end()) {
		m_materialTextureStreamingTextureIDs.erase(materialID);
		return;
	}

	if (m_textureStreamingManager) {
		ZoneScopedN("MaterialManager::TrackMaterialTextureAssets::UnregisterBindings");
		m_textureStreamingManager->UnregisterTextureBindings(trackedIt->second);
	}
	m_materialTextureStreamingBindingIDs.erase(trackedIt);
	m_materialTextureStreamingTextureIDs.erase(materialID);
}

void MaterialManager::RefreshMaterialTextureUsage(const Material& material) {
	auto slotIt = m_materialIDSlotMapping.find(material.GetMaterialID());
	if (slotIt == m_materialIDSlotMapping.end() || slotIt->second >= m_materialUsageCounts.size()) {
		return;
	}

	if (m_materialUsageCounts[slotIt->second] == 0u) {
		return;
	}

	auto currentTextures = CollectMaterialTextureResources(material);
	auto& trackedTextures = m_trackedMaterialTextures[material.GetMaterialID()];
	trackedTextures = std::move(currentTextures);
	++m_trackedTexturesRevision;
}

std::vector<std::shared_ptr<org::Resource>> MaterialManager::CollectActiveMaterialTextureResources() const {
	std::vector<std::shared_ptr<org::Resource>> textures;
	std::unordered_set<uint64_t> seenResourceIds;
	for (const auto& [_, trackedTextures] : m_trackedMaterialTextures) {
		for (const auto& texture : trackedTextures) {
			if (!texture) {
				continue;
			}
			if (seenResourceIds.insert(texture->GetGlobalResourceID()).second) {
				textures.push_back(texture);
			}
		}
	}
	return textures;
}

std::shared_ptr<org::Resource> MaterialManager::ProvideResource(org::ResourceIdentifier const& key) {
	auto it = m_resources.find(key);
	if (it != m_resources.end()) {
		return it->second;
	}
	return m_textureStreamingManager ? m_textureStreamingManager->ProvideResource(key) : nullptr;
}

std::vector<org::ResourceIdentifier> MaterialManager::GetSupportedKeys() {
	std::vector<org::ResourceIdentifier> keys;
	keys.reserve(m_resources.size());
	for (auto const& [key, _] : m_resources) {
		keys.push_back(key);
	}
	if (m_textureStreamingManager) {
		auto streamingKeys = m_textureStreamingManager->GetSupportedKeys();
		keys.insert(keys.end(), streamingKeys.begin(), streamingKeys.end());
	}
	return keys;
}

std::vector<org::ResourceIdentifier> MaterialManager::GetSupportedResolverKeys() {
	std::vector<org::ResourceIdentifier> keys;
	keys.reserve(m_resolvers.size());
	for (auto const& [key, _] : m_resolvers) {
		keys.push_back(key);
	}
	if (m_textureStreamingManager) {
		auto streamingKeys = m_textureStreamingManager->GetSupportedResolverKeys();
		keys.insert(keys.end(), streamingKeys.begin(), streamingKeys.end());
	}
	return keys;
}

std::shared_ptr<org::IResourceResolver> MaterialManager::ProvideResolver(org::ResourceIdentifier const& key) {
	auto it = m_resolvers.find(key);
	if (it != m_resolvers.end()) {
		return it->second;
	}
	return m_textureStreamingManager ? m_textureStreamingManager->ProvideResolver(key) : nullptr;
}

// TODO: C++26 will allow optional references
unsigned int MaterialManager::GetMaterialSlot(unsigned int materialID, std::optional<PerMaterialCB> data) {
	RegistryLock registryLock(m_registryMutex);
	return GetMaterialSlotLocked(materialID, std::move(data));
}

unsigned int MaterialManager::GetMaterialSlotLocked(unsigned int materialID, std::optional<PerMaterialCB> data) {
	ZoneScopedN("MaterialManager::GetMaterialSlot");
	ZoneValue(materialID);
	unsigned int slot;
	{
		ZoneScopedN("MaterialManager::GetMaterialSlot::Lookup");
		auto it = m_materialIDSlotMapping.find(materialID);
		if (it != m_materialIDSlotMapping.end()) {
			TracyPlot("MaterialManager.GetMaterialSlot.Existing", int64_t{ 1 });
			slot = it->second;
			return slot;
		}
	}
	TracyPlot("MaterialManager.GetMaterialSlot.Existing", int64_t{ 0 });
	if (!m_freeMaterialSlots.empty()) {
		ZoneScopedN("MaterialManager::GetMaterialSlot::ReuseFreeSlot");
		{
			ZoneScopedN("MaterialManager::GetMaterialSlot::ReuseFreeSlot::Pop");
			slot = m_freeMaterialSlots.back();
			m_freeMaterialSlots.pop_back();
		}
		// The signature belongs to the acceptance domain. Hand the reset over
		// rather than reaching into it from a worker: a recycled slot must not
		// present the previous material's row as still uploaded.
		m_slotsNeedingSignatureReset.push(slot);
	}
	else {
		ZoneScopedN("MaterialManager::GetMaterialSlot::AllocateNewSlot");
		{
			ZoneScopedN("MaterialManager::GetMaterialSlot::AllocateNewSlot::BumpCounters");
			slot = m_materialSlotsUsed++;
			m_materialUsageCounts.push_back(0);
		}
		EnsureMaterialBufferCapacity(m_materialSlotsUsed);
		m_slotsNeedingSignatureReset.push(slot);
	}
	{
		ZoneScopedN("MaterialManager::GetMaterialSlot::StoreMapping");
		m_materialIDSlotMapping[materialID] = slot;
	}
	return slot;
}

void MaterialManager::JournalMaterialRow(unsigned int materialSlot) {
	const auto valid = materialSlot < m_materialUploadSignatures.size() &&
		m_materialUploadSignatures[materialSlot].valid;
	auto base = valid ? m_materialUploadSignatures[materialSlot].materialData : PerMaterialCB{};
	auto eval = valid ? m_materialUploadSignatures[materialSlot].evalData : PerMaterialEvalCB{};
	auto openPbr = valid ? m_materialUploadSignatures[materialSlot].openPBRData : PerMaterialOpenPBRCB{};
	// Every per-slot table is indexed by the material slot. The canonical surface writer loads the OpenPBR row through
	// openPBRMaterialDataIndex while the deferred decoder loads it through the record's materialTableIndex (the slot), so
	// the two must agree; a new per-slot table must keep the same rule (docs/material/Slab_Implementation_Plan.md P0.5).
	assert(!valid || base.openPBRMaterialDataIndex == materialSlot);
	// Texture streaming's feedback: a material evaluation writes one footprint to its row's slot, and the streaming
	// worker turns it into a mip for each texture the row names.
	base.streamingFeedbackSlot = valid ? materialSlot + 1u : 0u;
	eval.streamingFeedbackSlot = base.streamingFeedbackSlot;
	if (m_textureStreamingManager) {
		const std::array<std::uint32_t, 14> textureIDs{
			base.baseColorStreamingTextureID, base.normalStreamingTextureID, base.metallicStreamingTextureID,
			base.roughnessStreamingTextureID, base.emissiveStreamingTextureID, base.aoStreamingTextureID,
			base.heightStreamingTextureID, base.opacityStreamingTextureID,
			openPbr.coatColorStreamingTextureID, openPbr.coatWeightStreamingTextureID, openPbr.coatRoughnessStreamingTextureID,
			openPbr.fuzzColorStreamingTextureID, openPbr.fuzzWeightStreamingTextureID, openPbr.fuzzRoughnessStreamingTextureID };
		// The program textures of the binding span stream from the same footprint (P3.3).
		std::vector<std::uint32_t> feedbackIDs(textureIDs.begin(), textureIDs.end());
		if (valid) {
			for (const auto& binding : m_materialUploadSignatures[materialSlot].bindings) {
				if (::materials::MaterialBindingEntryRole(binding) >= ::materials::kMaterialBindingRoleFirstAdditional)
					feedbackIDs.push_back(binding.streamingTextureID);
			}
		}
		m_textureStreamingManager->SetMaterialFeedbackTextures(materialSlot, valid ? std::span<const std::uint32_t>(feedbackIDs) : std::span<const std::uint32_t>{});
	}
	// The binding span (P3.3): written before the rows that name it, so a table capture taken after the rows' (the commit
	// captures it last) holds every span they name. An unchanged span keeps its rows; a changed one gets new rows, and the
	// old ones are released at this write's revision, for reuse once a publication at or after it is acknowledged.
	if (materialSlot >= m_slotBindingSpans.size()) m_slotBindingSpans.resize(static_cast<std::size_t>(materialSlot) + 1u);
	auto& slotSpan = m_slotBindingSpans[materialSlot];
	auto span = valid ? ::materials::BuildMaterialBindingSpan(m_materialUploadSignatures[materialSlot].bindings)
		: ::materials::MaterialBindingSpan{};
	std::uint32_t releasedOffset = 0;
	std::uint32_t releasedCount = 0;
	if (span != slotSpan.span) {
		releasedOffset = slotSpan.offset;
		releasedCount = static_cast<std::uint32_t>(slotSpan.span.entries.size());
		const auto count = static_cast<std::uint32_t>(span.entries.size());
		slotSpan.offset = m_bindingSpans.Allocate(count);
		slotSpan.span = std::move(span);
		if (count) {
			const std::uint64_t highWater = m_bindingSpans.HighWater();
			while (m_bindingSpanCapacity < highWater) m_bindingSpanCapacity *= 2u;
			m_materialBindingSpanJournal.RequestCapacity(m_bindingSpanCapacity);
			const auto spanCount = (std::max)(highWater, m_materialBindingSpanJournal.CaptureDesired().elementCount);
			m_materialBindingSpanJournal.AppendWrite(slotSpan.offset,
				std::as_bytes(std::span(slotSpan.span.entries)), spanCount);
		}
	}
	// Validation (BR_MATERIAL_BINDING_SPAN_ONLY=1): the OpenPBR row forgets its coat/fuzz textures, so material evaluation
	// can only sample them through the span. Paths that read the row's textures directly lose them.
	static const bool spanOnly = [] {
		const char* value = std::getenv("BR_MATERIAL_BINDING_SPAN_ONLY");
		return value && value[0] == '1';
	}();
	if (spanOnly) {
		constexpr std::uint32_t kInvalid = std::numeric_limits<std::uint32_t>::max();
		openPbr.coatColorTextureIndex = openPbr.coatWeightTextureIndex = openPbr.coatRoughnessTextureIndex = kInvalid;
		openPbr.fuzzColorTextureIndex = openPbr.fuzzWeightTextureIndex = openPbr.fuzzRoughnessTextureIndex = kInvalid;
	}
	const auto capacity = (std::max<unsigned int>)(m_materialBufferCapacity, 1u);
	m_materialBaseJournal.RequestCapacity(capacity);
	m_materialEvalJournal.RequestCapacity(capacity);
	m_materialOpenPbrJournal.RequestCapacity(capacity);
	m_materialSlabJournal.RequestCapacity(capacity);
	m_materialCoverageJournal.RequestCapacity(capacity);
	const auto count = (std::max<std::uint64_t>)(m_materialSlotsUsed,
		static_cast<std::uint64_t>(materialSlot) + 1u);
	const auto asBytes = [](const auto& value) {
		return std::span<const std::byte>(reinterpret_cast<const std::byte*>(&value), sizeof(value));
	};
	const auto revision = m_materialBaseJournal.AppendWrite(materialSlot, asBytes(base), count);
	const auto evalRevision = m_materialEvalJournal.AppendWrite(materialSlot, asBytes(eval), count);
	const auto openPbrRevision = m_materialOpenPbrJournal.AppendWrite(materialSlot, asBytes(openPbr), count);
	// The slab row names its program by id (P3.2): bind the slot at this write's revision, so a program the slot stops
	// naming retires only after the publication carrying this write is acknowledged.
	auto slab = valid ? m_materialUploadSignatures[materialSlot].slabData : PerMaterialSlabCB{};
	slab.bindingSpanOffset = slotSpan.offset;
	slab.bindingSpanCount = static_cast<std::uint32_t>(slotSpan.span.entries.size());
	slab.bindingSpanRoleMask = slotSpan.span.roleMask;
	if (slab.programTemplate != 0u) {
		slab.programId = m_slabPrograms.BindSlot(materialSlot, ::materials::SlabProgramDesc{
			(static_cast<std::uint64_t>(slab.topologyHashHigh) << 32u) | slab.topologyHashLow,
			slab.programTemplate, slab.tier, slab.closureCount }, revision);
	} else {
		// A legacy row names no program; its binding span stays (the coat/fuzz textures are sampled through it).
		const auto spanOffset = slab.bindingSpanOffset, spanCount = slab.bindingSpanCount, spanMask = slab.bindingSpanRoleMask;
		slab = {};
		slab.bindingSpanOffset = spanOffset;
		slab.bindingSpanCount = spanCount;
		slab.bindingSpanRoleMask = spanMask;
		m_slabPrograms.UnbindSlot(materialSlot, revision);
	}
	m_bindingSpans.Release(releasedOffset, releasedCount, revision);
	const auto slabRevision = m_materialSlabJournal.AppendWrite(materialSlot, asBytes(slab), count);
	const PerMaterialCoverageCB coverage = valid ? BuildCoverageRow(materialSlot, base) : PerMaterialCoverageCB{};
	const auto coverageRevision = m_materialCoverageJournal.AppendWrite(materialSlot, asBytes(coverage), count);
	assert(revision == evalRevision && revision == openPbrRevision && revision == slabRevision && revision == coverageRevision);
	(void)slabRevision;
	(void)coverageRevision;
	m_materialRowsRevision.store(revision, std::memory_order_release);
}

PerMaterialCoverageCB MaterialManager::BuildCoverageRow(unsigned int materialSlot, const PerMaterialCB& base, bool* differs) const {
	const PerMaterialCoverageCB description = DescriptionCoverageRow(base);
	if (differs) *differs = false;
	if (materialSlot >= m_slotCoverage.size() || !m_slotCoverage[materialSlot].bound) return description;
	const SlotCoverage& slot = m_slotCoverage[materialSlot];
	// A read's texture: the descriptors the material's own row names for it (the same texture by streaming id), so the row
	// publishes through the same texture binding gate; else the asset's image as a program binding resolves it.
	const auto* signature = materialSlot < m_materialUploadSignatures.size() ? &m_materialUploadSignatures[materialSlot] : nullptr;
	const auto resolve = [&](const std::shared_ptr<TextureAsset>& texture) -> std::optional<DirectX::XMUINT4> {
		if (!texture) return std::nullopt;
		const uint32_t id = IsMaterialTextureStreamingEnabledSetting() ? texture->GetStreamingTextureID() : 0u;
		if (id != 0u) {
			const std::array<std::array<unsigned int, 3>, 8> named{ {
				{ base.baseColorTextureIndex, base.baseColorSamplerIndex, base.baseColorStreamingTextureID },
				{ base.opacityTextureIndex, base.opacitySamplerIndex, base.opacityStreamingTextureID },
				{ base.normalTextureIndex, base.normalSamplerIndex, base.normalStreamingTextureID },
				{ base.metallicTextureIndex, base.metallicSamplerIndex, base.metallicStreamingTextureID },
				{ base.roughnessTextureIndex, base.roughnessSamplerIndex, base.roughnessStreamingTextureID },
				{ base.emissiveTextureIndex, base.emissiveSamplerIndex, base.emissiveStreamingTextureID },
				{ base.aoMapIndex, base.aoSamplerIndex, base.aoStreamingTextureID },
				{ base.heightMapIndex, base.heightSamplerIndex, base.heightStreamingTextureID },
			} };
			for (const auto& n : named)
				if (n[2] == id) return DirectX::XMUINT4{ n[0], n[1], id, 0u };
			if (signature)
				for (const auto& binding : signature->bindings)
					if (binding.streamingTextureID == id) return DirectX::XMUINT4{ binding.descriptorIndex, binding.samplerIndex, id, 0u };
		}
		const MaterialTextureFallbacks fallbacks = TextureFallbacks();
		const auto image = texture->ImagePtr();
		if (!m_descriptorService || (!image && fallbacks.white == MaterialTextureFallbacks::kUnset)) return std::nullopt;
		return DirectX::XMUINT4{ image ? image->GetSRVInfo(0).slot.index : fallbacks.white, texture->SamplerDescriptorIndex(*m_descriptorService), id, 0u };
	};
	PerMaterialCoverageCB row = description;
	row.rasterFlags = (description.rasterFlags & kClodRasterFlagTerrain) | (slot.alphaTest ? kClodRasterFlagAlphaTest : 0u) |
		(slot.twoSided ? kClodRasterFlagDoubleSided : 0u);
	row.factor = static_cast<float>(slot.row.factor);
	row.cutoff = static_cast<float>(slot.row.cutoff);
	// The row's D3D transform u' = t0 u + t1 v + t2, v' = t3 u + t4 v + t5, as MaterialInfo encodes one (zero is the identity).
	const std::array<double, 6>& t = slot.row.transform;
	row.uvTransformLinearDelta = { static_cast<float>(t[0] - 1.0), static_cast<float>(t[1]), static_cast<float>(t[3]), static_cast<float>(t[4] - 1.0) };
	row.uvTransformOffset = { static_cast<float>(t[2]), static_cast<float>(t[5]) };
	row.reads = 0u;
	row.read0 = row.read1 = {};
	for (size_t i = 0; i < slot.row.reads.size() && i < slot.textures.size(); ++i) {
		const auto read = resolve(slot.textures[i]);
		if (!read) return description; // counted at the bind (coverageUnresolved)
		AddCoverageRead(row, *read, slot.row.reads[i].channel);
	}
	row.source = slot.row.exact ? kMaterialCoverageSourceProgram : kMaterialCoverageSourceProgramProjection;
	// Opacity micromaps were baked from the description's coverage: a row that computes another leaves the answers to any-hit.
	// Rows that test nothing compute no coverage, so two untested rows agree whatever their reads.
	const bool rowTests = (row.rasterFlags & kClodRasterFlagAlphaTest) != 0u;
	const bool descriptionTests = (description.rasterFlags & kClodRasterFlagAlphaTest) != 0u;
	const bool same = rowTests == descriptionTests && (!rowTests || SameCoverage(row, description));
	if (!same) row.ommIdentity = 0u;
	if (differs) *differs = !same;
	return row;
}

void MaterialManager::SetSlotCoverage(unsigned int materialSlot, SlotCoverage coverage) {
	if (materialSlot >= m_slotCoverage.size()) {
		if (!coverage.bound) return;
		m_slotCoverage.resize(static_cast<std::size_t>(materialSlot) + 1u);
	}
	if (!coverage.bound && !m_slotCoverage[materialSlot].bound) return;
	m_slotCoverage[materialSlot] = std::move(coverage);
	// The coverage table publishes with the other per-slot tables: a new write of the slot's row carries the change.
	if (materialSlot < m_materialUploadSignatures.size() && m_materialUploadSignatures[materialSlot].valid) {
		JournalMaterialRow(materialSlot);
		ScheduleGpuVisibleSnapshotCommit(false);
	}
}

void MaterialManager::EnsureMaterialBufferCapacity(unsigned int requiredSlots) {
	ZoneScopedN("MaterialManager::EnsureMaterialBufferCapacity");
	ZoneValue(requiredSlots);
	const auto currentCapacity = m_materialBufferCapacity.load(std::memory_order_relaxed);
	if (requiredSlots <= currentCapacity) {
		TracyPlot("MaterialManager.MaterialBufferGrow", int64_t{ 0 });
		return;
	}
	TracyPlot("MaterialManager.MaterialBufferGrow", int64_t{ 1 });

	unsigned int newCapacity = std::max(kInitialMaterialBufferCapacity, currentCapacity);
	while (newCapacity < requiredSlots) {
		newCapacity *= 2u;
	}
	TracyPlot("MaterialManager.MaterialBufferOldCapacity", static_cast<int64_t>(currentCapacity));
	TracyPlot("MaterialManager.MaterialBufferNewCapacity", static_cast<int64_t>(newCapacity));

	m_materialBufferCapacity.store(newCapacity, std::memory_order_release);
}

void MaterialManager::EnsureCompileFlagsBufferCapacity(unsigned int requiredSlots) {
	ZoneScopedN("MaterialManager::EnsureCompileFlagsBufferCapacity");
	ZoneValue(requiredSlots);
	const auto currentCapacity = m_materialPixelCountBuffer ? m_materialPixelCountBuffer->Capacity() : 0u;
	if (requiredSlots <= currentCapacity) {
		TracyPlot("MaterialManager.CompileFlagsBufferGrow", int64_t{ 0 });
		return;
	}
	TracyPlot("MaterialManager.CompileFlagsBufferGrow", int64_t{ 1 });

	unsigned int newCapacity = std::max(1u, currentCapacity);
	while (newCapacity < requiredSlots) {
		newCapacity *= 2u;
	}
	TracyPlot("MaterialManager.CompileFlagsBufferOldCapacity", static_cast<int64_t>(currentCapacity));
	TracyPlot("MaterialManager.CompileFlagsBufferNewCapacity", static_cast<int64_t>(newCapacity));

	spdlog::info("MaterialManager: growing compile-flags buffers oldCapacity={} newCapacity={} requiredSlots={}",
		currentCapacity,
		newCapacity,
		requiredSlots);

	{
		ZoneScopedN("MaterialManager::EnsureCompileFlagsBufferCapacity::ResizeSlotBuffers");
		m_materialPixelCountBuffer->Resize(newCapacity);
		m_materialOffsetBuffer->Resize(newCapacity);
		m_materialWriteCursorBuffer->Resize(newCapacity);
		m_materialEvaluationCommandBuffer->Resize(newCapacity);
		for (const auto& buffer : { m_hitBins.pixelCounts, m_hitBins.offsets, m_hitBins.writeCursors, m_hitBins.recordBases }) buffer->Resize(newCapacity);
		m_hitBins.commands->Resize(newCapacity);
	}
	{
		ZoneScopedN("MaterialManager::EnsureCompileFlagsBufferCapacity::ResizeBlockBuffers");
		const uint32_t numBlocks = (newCapacity + kScanBlockSize - 1u) / kScanBlockSize;
		// Two sums per block: the pixel counts', then the program bins' record words' (materialClassify.hlsl).
		m_blockSumsBuffer->Resize(std::max(1u, 2u * numBlocks));
		m_scannedBlockSumsBuffer->Resize(std::max(1u, 2u * numBlocks));
		m_hitBins.blockSums->Resize(std::max(1u, 2u * numBlocks));
		m_hitBins.scannedBlockSums->Resize(std::max(1u, 2u * numBlocks));
	}
	if (m_programTable) m_programTable->EnsureBinCapacity(newCapacity);
}

bool MaterialManager::TryGetCompileFlagsSlot(MaterialCompileFlags flags, unsigned int& slot) const {
	RegistryLock registryLock(m_registryMutex);
	return m_compileFlagsRegistry.TryGet(flags, slot);
}

bool MaterialManager::RequestExternalMaterialTextureReadback(
	const std::shared_ptr<org::PixelBuffer>& image,
	std::wstring outputFile,
	std::function<void()> callback)
{
	return m_textureStreamingManager &&
		m_textureStreamingManager->RequestExternalMaterialTextureReadback(
			image, std::move(outputFile), std::move(callback));
}

std::uint64_t MaterialManager::CommitGpuVisibleSnapshot(bool forceGraphSnapshot) {
	const auto commitStarted = std::chrono::steady_clock::now();
	struct CommitDurationRecorder {
		std::chrono::steady_clock::time_point started;
		~CommitDurationRecorder() {
			basic_telemetry::Record("SARP.Material.SnapshotCommitDurationNs",
				static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
					std::chrono::steady_clock::now() - started).count()));
		}
	} durationRecorder{ commitStarted };
	basic_telemetry::AddCounter("SARP.Material.SnapshotCommitAttempts");
	m_snapshotCommitAttempts.fetch_add(1, std::memory_order_relaxed);
	if (forceGraphSnapshot) basic_telemetry::AddCounter("SARP.Material.SnapshotCommitForcedAttempts");
	// Scheduled onto TaskDomain::MaterialAcceptance, so it owns the journals and
	// signatures outright; only the compile-flag and raster-bucket reads below
	// belong to the registry.
	MaterialAcceptanceScope acceptance;
	DrainPostedMaterialMutations();
	BT_ZONE_SCOPE("MaterialManager::CommitGpuVisibleSnapshot");
	if (m_programTable) {
		// Program bins: acquired here, before the slots are counted; live once the published state lists them.
		std::shared_ptr<const br::render::PublishedRendererState> published;
		if (const auto source = br::render::PublishedStateSource::ProcessSource()) published = source->Load();
		const auto materialState = published ? published->materials.payload.Get<br::render::PublishedMaterialState>() : nullptr;
		m_programTable->Commit(
			[this](MaterialCompileFlags flags) { return AcquireCompileFlagsSlot(flags); },
			[this](MaterialCompileFlags flags) {
				// The bin's last use, then its slot back to the registry for the next program bin.
				RegistryLock registryLock(m_registryMutex);
				if (!m_compileFlagsRegistry.Release(flags, 1u) || !m_compileFlagsRegistry.Reclaim(flags)) {
					spdlog::error("Material programs: bin 0x{:X} could not be reclaimed", static_cast<uint64_t>(flags));
				}
			},
			[materialState](MaterialCompileFlags flags) {
				std::uint32_t slot = 0;
				return materialState != nullptr && materialState->TryGetCompileFlagsSlot(flags, slot);
			},
			// Blended programs' forward buckets (Materials_Cutover.md stage 6).
			br::render::BrMaterialProgramTable::RasterBuckets{
				.acquireBucket = [this](uint32_t flags) { return AcquireRasterBucket(static_cast<MaterialRasterFlags>(flags)); },
				.releaseBucket = [this](uint32_t flags) { ReleaseRasterBucket(static_cast<MaterialRasterFlags>(flags)); },
				.publishedBuckets = materialState != nullptr
					? std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(materialState->rasterBucketFlags.data()),
						materialState->rasterBucketFlags.size())
					: std::span<const uint32_t>{},
			});
		LogContentProgramStats(false);
	}
	unsigned int compileFlagsSlotsUsed = 0;
	{
		RegistryLock registryLock(m_registryMutex);
		compileFlagsSlotsUsed = m_compileFlagsRegistry.GetSlotsUsed();
	}
	if (m_materialPixelCountBuffer && compileFlagsSlotsUsed > m_materialPixelCountBuffer->Capacity()) {
		BT_ZONE_SCOPE("MaterialManager::CommitGpuVisibleSnapshot::EnsureCompileFlagsBufferCapacity");
		EnsureCompileFlagsBufferCapacity(compileFlagsSlotsUsed);
	}
	const auto slotResidentCapacity = static_cast<unsigned int>((std::min<uint64_t>)(
		(std::min<uint64_t>)(m_materialPixelCountBuffer ? m_materialPixelCountBuffer->ResidentCapacity() : 0u,
			m_materialOffsetBuffer ? m_materialOffsetBuffer->ResidentCapacity() : 0u),
		(std::min<uint64_t>)(m_materialWriteCursorBuffer ? m_materialWriteCursorBuffer->ResidentCapacity() : 0u,
			m_materialEvaluationCommandBuffer ? m_materialEvaluationCommandBuffer->ResidentCapacity() : 0u)));
	// The hit classification lists bins by the same slots (stage 7).
	uint64_t hitResidentCapacity = m_hitBins.commands ? m_hitBins.commands->ResidentCapacity() : 0u;
	for (const auto& buffer : { m_hitBins.pixelCounts, m_hitBins.offsets, m_hitBins.writeCursors, m_hitBins.recordBases })
		hitResidentCapacity = (std::min<uint64_t>)(hitResidentCapacity, buffer ? buffer->ResidentCapacity() : 0u);
	const auto blockResidentCapacity = static_cast<unsigned int>((std::min<uint64_t>)(
		m_blockSumsBuffer ? m_blockSumsBuffer->ResidentCapacity() : 0u,
		m_scannedBlockSumsBuffer ? m_scannedBlockSumsBuffer->ResidentCapacity() : 0u));
	const auto scanCoveredSlots = blockResidentCapacity * kScanBlockSize;
	const auto publishedSlots = (std::min<unsigned int>)(
		compileFlagsSlotsUsed,
		(std::min<unsigned int>)((std::min<unsigned int>)(slotResidentCapacity, static_cast<unsigned int>(hitResidentCapacity)), scanCoveredSlots));

	std::vector<br::render::MaterialCompileFlagEntryDTO> activeCompileFlags;
	std::vector<MaterialRasterFlags> rasterBucketFlags;
	{
		BT_ZONE_SCOPE("MaterialManager::CommitGpuVisibleSnapshot::PublishActiveFlags");
		// Registry state: import workers acquire and release compile-flag slots
		// and raster buckets concurrently with this publication.
		RegistryLock registryLock(m_registryMutex);
		const auto& registryActiveFlags = m_compileFlagsRegistry.GetActiveFlags();
		const auto& registryActiveSlots = m_compileFlagsRegistry.GetActiveSlots();
		::std::vector<br::render::MaterialCompileFlagEntryDTO> captured;
		captured.reserve(registryActiveFlags.size());
		// A slot beyond publishedSlots is silently dropped below. Material
		// evaluation then never dispatches for that compile-flag variant, so
		// geometry that rasterized correctly is never shaded. Reyes variants are
		// acquired after their regular counterpart and therefore hold the highest
		// slots, which makes them the first casualties of this clamp.
		if (publishedSlots < compileFlagsSlotsUsed) {
			static std::atomic<std::uint32_t> loggedCompileFlagClamps{ 0 };
			if (loggedCompileFlagClamps.fetch_add(1, std::memory_order_relaxed) < 32u) {
				spdlog::warn(
					"MaterialManager: compile-flag table clamped; slotsUsed={} published={} dropped={} "
					"slotResidentCapacity={} scanCoveredSlots={}",
					compileFlagsSlotsUsed, publishedSlots,
					compileFlagsSlotsUsed - publishedSlots,
					slotResidentCapacity, scanCoveredSlots);
			}
		}
		const auto activeCount = (std::min)(registryActiveFlags.size(), registryActiveSlots.size());
		for (std::size_t i = 0; i < activeCount; ++i) {
			const auto slot = registryActiveSlots[i];
			if (slot >= publishedSlots) {
				continue;
			}
			captured.push_back({ registryActiveFlags[i], slot });
		}
		activeCompileFlags = std::move(captured);
	}
	{
		BT_ZONE_SCOPE("MaterialManager::CommitGpuVisibleSnapshot::PublishRasterBuckets");
		RegistryLock registryLock(m_registryMutex);
		rasterBucketFlags.reserve(m_rasterBucketsUsed);
		for (unsigned int bucket = 0; bucket < m_rasterBucketsUsed; ++bucket) {
			rasterBucketFlags.push_back(bucket < m_bucketToRasterFlagMapping.size()
				? m_bucketToRasterFlagMapping[bucket]
				: MaterialRasterFlags::MaterialRasterFlagsNone);
		}
	}

	if constexpr (kEnableMaterialStateGraph) if (const auto source = br::render::PublishedStateSource::ProcessSource()) {
		if (const auto published = source->Load()) {
			if (const auto materialState = published->materials.payload.Get<br::render::PublishedMaterialState>()) {
				const auto revision = published->materials.revision;
				// Acknowledgement advances several journals and buffer-family retirement
				// cursors. Replaying it every render update was both unnecessary and a
				// sizeable host-thread cost while a material revision remained current.
				if (revision > m_acknowledgedMaterialPublishedRevision && m_materialBufferFamilies[0]) {
					m_materialBaseJournal.Acknowledge(materialState->baseTable);
					m_materialEvalJournal.Acknowledge(materialState->evalTable);
					m_materialOpenPbrJournal.Acknowledge(materialState->openPbrTable);
					m_materialSlabJournal.Acknowledge(materialState->slabTable);
					m_materialBindingSpanJournal.Acknowledge(materialState->bindingSpanTable);
					m_materialCoverageJournal.Acknowledge(materialState->coverageTable);
					m_materialBufferFamilies[0]->Acknowledge(materialState->baseTable);
					m_materialBufferFamilies[1]->Acknowledge(materialState->evalTable);
					m_materialBufferFamilies[2]->Acknowledge(materialState->openPbrTable);
					m_materialBufferFamilies[3]->Acknowledge(materialState->slabTable);
					m_materialBufferFamilies[4]->Acknowledge(materialState->bindingSpanTable);
					m_materialBufferFamilies[5]->Acknowledge(materialState->coverageTable);
					m_slabPrograms.Acknowledge(materialState->materialRowsRevision);
					m_bindingSpans.Acknowledge(materialState->materialRowsRevision);
					m_acknowledgedMaterialPublishedRevision = revision;
				}
			}
		}
	}
	if constexpr (kEnableMaterialStateGraph) if (m_rendererStateRequests) {
		// The four per-slot tables and their MaterialTable root are one mutable
		// publication epoch. Keep newer row mutations in the authoritative journals
		// until the previously admitted root is render-visible and acknowledged.
		// Admitting another root earlier retains another exact four-backing closure;
		// under streaming churn that exhausts the bounded rings and strands the
		// render-visible table at an early (often startup-only) row extent.
		if (m_materialStateRevision > m_acknowledgedMaterialPublishedRevision) {
			basic_telemetry::AddCounter("SARP.Material.GraphSnapshotMailboxCoalesced");
			return 0;
		}
		std::uint64_t fingerprint = publishedSlots;
		const auto mix = [&fingerprint](std::uint64_t value) {
			fingerprint ^= value + 0x9e3779b97f4a7c15ull + (fingerprint << 6u) + (fingerprint >> 2u);
		};
		for (const auto& entry : activeCompileFlags) {
			mix(static_cast<std::uint64_t>(entry.flags));
			mix(entry.slot);
		}
		for (const auto flags : rasterBucketFlags) mix(static_cast<std::uint64_t>(flags));
		mix(m_materialRowsRevision.load(std::memory_order_acquire));
		if (fingerprint != m_pendingMaterialStateFingerprint) {
			m_pendingMaterialStateFingerprint = fingerprint;
			m_materialStateStableFrames = 0;
		} else if (m_materialStateStableFrames < 4u) {
			++m_materialStateStableFrames;
		}
		if (fingerprint != m_materialStateFingerprint) {
			++m_materialStateDirtyFrames;
		} else {
			m_materialStateDirtyFrames = 0;
		}
		// Prefer a short quiet window during bulk creation, but cap the debounce.
		// Texture adoption can change at least one row every frame for a long time;
		// waiting for global quiescence would leave the active table pointing at
		// descriptors displaced by newer texture bindings indefinitely.
		if (fingerprint != m_materialStateFingerprint &&
			(forceGraphSnapshot || m_materialStateStableFrames >= 4u ||
				m_materialStateDirtyFrames >= 4u)) {
			basic_telemetry::AddCounter("SARP.Material.GraphSnapshotAttempts");
			m_materialStateFingerprint = fingerprint;
			m_materialStateDirtyFrames = 0;
			if (!m_uploadService) {
				spdlog::error("Material graph publication skipped: upload service unavailable");
				return m_materialStateRevision;
			}
			auto baseCapture = m_materialBaseJournal.CaptureDesired();
			auto evalCapture = m_materialEvalJournal.CaptureDesired();
			auto openPbrCapture = m_materialOpenPbrJournal.CaptureDesired();
			auto slabCapture = m_materialSlabJournal.CaptureDesired();
			auto coverageCapture = m_materialCoverageJournal.CaptureDesired();
			// Last: it then holds every span the captured rows name (JournalMaterialRow writes spans first).
			auto bindingSpanCapture = m_materialBindingSpanJournal.CaptureDesired();
			const auto bindingSpanSequence = bindingSpanCapture.writeSequence;
			const auto bindingSpanCount = bindingSpanCapture.elementCount;
			const auto rowsRevision = baseCapture.writeSequence;
			// The four tables form one material version. Worker admission may
			// append a row between these individually locked captures; defer that
			// sample instead of submitting different bytes under one revision. Slot
			// allocation can also run ahead of immutable row completion; requesting a
			// root for that partial extent creates a permanently obsolete retrying
			// version that prevents its successor from owning the address.
			// Slot allocation runs on admission workers under the registry lock, so
			// read the row extent once. The root validates its exact table versions
			// against this count; re-reading it after the captures could name a slot
			// allocated in between, and that root would retry forever.
			const auto materialRowCount = [&] {
				RegistryLock registryLock(m_registryMutex);
				return m_materialSlotsUsed;
			}();
			if (rowsRevision == 0 || evalCapture.writeSequence != rowsRevision ||
				openPbrCapture.writeSequence != rowsRevision ||
				slabCapture.writeSequence != rowsRevision ||
				coverageCapture.writeSequence != rowsRevision ||
				m_materialRowsRevision.load(std::memory_order_acquire) != rowsRevision ||
				baseCapture.elementCount != materialRowCount ||
				evalCapture.elementCount != materialRowCount ||
				openPbrCapture.elementCount != materialRowCount ||
				slabCapture.elementCount != materialRowCount ||
				coverageCapture.elementCount != materialRowCount) {
				m_materialStateFingerprint = 0;
				m_materialStateDirtyFrames = 4;
				basic_telemetry::AddCounter("SARP.Material.GraphCaptureRaceDeferred");
				// A race clears within a frame or two. One that lasts keeps the table root unpublished, and every frame waits on
				// it (the renderer's "frame waits for publications"): say which side disagrees.
				const auto now = std::chrono::steady_clock::now();
				if (m_materialCaptureDeferredSince == std::chrono::steady_clock::time_point{}) m_materialCaptureDeferredSince = now;
				if (now - m_materialCaptureDeferredSince > std::chrono::seconds(1) && now - m_materialCaptureDeferredLogged > std::chrono::seconds(2)) {
					m_materialCaptureDeferredLogged = now;
					spdlog::warn("Material table capture deferred for {} ms: rows revision {} (eval {}, openPbr {}, slab {}, last row write {}), "
						"row counts base {} eval {} openPbr {} slab {}, slots used {}",
						std::chrono::duration_cast<std::chrono::milliseconds>(now - m_materialCaptureDeferredSince).count(), rowsRevision,
						evalCapture.writeSequence, openPbrCapture.writeSequence, slabCapture.writeSequence,
						m_materialRowsRevision.load(std::memory_order_acquire), baseCapture.elementCount, evalCapture.elementCount,
						openPbrCapture.elementCount, slabCapture.elementCount, materialRowCount);
				}
				return m_materialStateRevision;
			}
			m_materialCaptureDeferredSince = {};
			std::array<br::render::ArtifactRequestResult, 6> tableRequests{};
			const bool reuseTableHandles = m_materialTableHandleRowsRevision == rowsRevision &&
				std::ranges::all_of(m_materialTableHandles, [](const auto& handle) {
					return static_cast<bool>(handle);
				});
			if (reuseTableHandles) {
				for (std::size_t index = 0; index < tableRequests.size(); ++index) {
					tableRequests[index].status = br::render::ArtifactRequestStatus::AlreadyDesired;
					tableRequests[index].version = m_materialTableHandles[index].version;
					tableRequests[index].lease = m_materialTableHandles[index].lease;
				}
				basic_telemetry::AddCounter("SARP.Material.GraphTableVersionsReused", tableRequests.size());
			} else {
				tableRequests[0] = m_materialBufferFamilies[0]->RequestCapture(
					*m_rendererStateRequests, m_uploadService, rowsRevision,
					std::move(baseCapture));
				tableRequests[1] = m_materialBufferFamilies[1]->RequestCapture(
					*m_rendererStateRequests, m_uploadService, rowsRevision,
					std::move(evalCapture));
				tableRequests[2] = m_materialBufferFamilies[2]->RequestCapture(
					*m_rendererStateRequests, m_uploadService, rowsRevision,
					std::move(openPbrCapture));
				tableRequests[3] = m_materialBufferFamilies[3]->RequestCapture(
					*m_rendererStateRequests, m_uploadService, rowsRevision,
					std::move(slabCapture));
				tableRequests[4] = m_materialBufferFamilies[4]->RequestCapture(
					*m_rendererStateRequests, m_uploadService, bindingSpanSequence,
					std::move(bindingSpanCapture));
				tableRequests[5] = m_materialBufferFamilies[5]->RequestCapture(
					*m_rendererStateRequests, m_uploadService, rowsRevision,
					std::move(coverageCapture));
			}
			const auto& baseRequest = tableRequests[0];
			const auto& evalRequest = tableRequests[1];
			const auto& openPbrRequest = tableRequests[2];
			const auto& slabRequest = tableRequests[3];
			const auto& bindingSpanRequest = tableRequests[4];
			const auto& coverageRequest = tableRequests[5];
			if (!baseRequest || !evalRequest || !openPbrRequest || !slabRequest || !bindingSpanRequest || !coverageRequest) {
				spdlog::error(
					"Material graph table request rejected: rows={} base={} eval={} openPbr={} slab={} spans={} coverage={}",
					rowsRevision,
					static_cast<unsigned>(baseRequest.status),
					static_cast<unsigned>(evalRequest.status),
					static_cast<unsigned>(openPbrRequest.status),
					static_cast<unsigned>(slabRequest.status),
					static_cast<unsigned>(bindingSpanRequest.status),
					static_cast<unsigned>(coverageRequest.status));
				m_materialStateFingerprint = 0;
				m_materialStateDirtyFrames = 4;
				return m_materialStateRevision;
			}
			if (!reuseTableHandles) {
				m_materialTableHandleRowsRevision = rowsRevision;
				for (std::size_t index = 0; index < tableRequests.size(); ++index)
					m_materialTableHandles[index] = tableRequests[index].Handle();
			}
			auto input = std::make_shared<br::render::MaterialStateBuildInput>();
			input->sourceFingerprint = fingerprint;
			input->materialRowsRevision = rowsRevision;
			input->materialRowCount = materialRowCount;
			// Texture mip residency is owned by TextureStreamingManager. The descriptor
			// indices captured in the material rows already name usable coarse-mip
			// bindings and remain stable while streaming upgrades their contents. Do not
			// make table publication wait for every texture's asynchronous graph state.
			input->slotsUsed = publishedSlots;
			input->activeCompileFlags = activeCompileFlags;
			input->rasterBucketFlags = rasterBucketFlags;
			input->baseTableKey = m_materialBufferFamilies[0]->Configuration().address;
			input->evalTableKey = m_materialBufferFamilies[1]->Configuration().address;
			input->openPbrTableKey = m_materialBufferFamilies[2]->Configuration().address;
			input->slabTableKey = m_materialBufferFamilies[3]->Configuration().address;
			input->bindingSpanTableKey = m_materialBufferFamilies[4]->Configuration().address;
			input->coverageTableKey = m_materialBufferFamilies[5]->Configuration().address;
			input->bindingSpanSequence = bindingSpanSequence;
			input->bindingSpanCount = bindingSpanCount;
			const auto revision = ++m_materialStateRevision;
			std::vector<br::render::ArtifactRequirement> requirements{
				br::render::Exact(baseRequest.version, br::render::ArtifactReadiness::UploadSubmitted),
				br::render::Exact(evalRequest.version, br::render::ArtifactReadiness::UploadSubmitted),
				br::render::Exact(openPbrRequest.version, br::render::ArtifactReadiness::UploadSubmitted),
				br::render::Exact(slabRequest.version, br::render::ArtifactReadiness::UploadSubmitted),
				br::render::Exact(bindingSpanRequest.version, br::render::ArtifactReadiness::UploadSubmitted),
				br::render::Exact(coverageRequest.version, br::render::ArtifactReadiness::UploadSubmitted)
			};
			const auto materialRequest = m_rendererStateRequests->SubmitLatest({
				{ br::render::ArtifactKind::MaterialTable, 0, 0 }, revision, requirements,
				br::render::ArtifactPayload::Make<br::render::MaterialStateBuildInput>(std::move(input)),
				fingerprint == 0 ? 1u : fingerprint });
			if (materialRequest) {
				m_materialStateHandle = materialRequest.Handle();
				basic_telemetry::AddCounter("SARP.Material.GraphSnapshotRequests");
				basic_telemetry::Record("SARP.Material.RowsAppliedPerGraphSnapshot",
					m_materialRowsAppliedSinceGraphSnapshot);
				m_materialRowsAppliedSinceGraphSnapshot = 0;
			} else {
				// Admission did not consume this desired state. Reopen the
				// latest-wins mailbox; otherwise the committed fingerprint makes
				// every later frame believe this unpublished snapshot is current.
				m_materialStateFingerprint = 0;
				m_materialStateDirtyFrames = 4;
				basic_telemetry::AddCounter("SARP.Material.GraphSnapshotAdmissionRejected");
				static std::atomic<std::uint32_t> loggedRejections{ 0 };
				if (loggedRejections.fetch_add(1, std::memory_order_relaxed) < 8u)
					spdlog::warn("Material table root rejected at admission: revision {} status {}", revision, static_cast<unsigned>(materialRequest.status));
			}
		}
	}
	return m_materialStateRevision != 0 &&
		m_materialStateFingerprint == m_pendingMaterialStateFingerprint
		? m_materialStateRevision : 0;
}

void MaterialManager::NoteRowRefused(const br::render::MaterialRowArtifact& row, const char* reason) {
	if (m_rowsRefused.fetch_add(1, std::memory_order_relaxed) < 16u)
		spdlog::warn("Material row refused ({}): material {} slot {} source revision {}", reason, row.materialID, row.materialSlot, row.sourceRevision);
}

std::string MaterialManager::DescribeSnapshotCommit() const {
	auto text = std::format("commit attempts {} scheduled {} desired revision {} acknowledged {}; rows requested {} applied {} refused {}",
		m_snapshotCommitAttempts.load(std::memory_order_relaxed), m_snapshotCommitScheduled.load(std::memory_order_acquire), m_materialStateRevision,
		m_acknowledgedMaterialPublishedRevision, m_rowRequestsAccepted.load(std::memory_order_relaxed), m_rowsApplied.load(std::memory_order_relaxed),
		m_rowsRefused.load(std::memory_order_relaxed));
	if (const auto material = m_lastRequestedRowMaterial.load(std::memory_order_relaxed); material && m_rendererStateRequests) {
		const auto row = m_rendererStateRequests->Diagnose({ br::render::ArtifactKind::Material, material, 0 });
		text += std::format("; last row material {}: desired {} revision {} readiness {} blockers {} error '{}' chain '{}'", material,
			row.desiredRevision, row.artifact.revision, static_cast<unsigned>(row.artifact.readiness), row.blockers.size(), row.error,
			row.blockerChain);
		for (const auto& blocker : row.blockers) {
			const auto current = m_rendererStateRequests->Diagnose(blocker.key);
			text += std::format("; blocker kind {} id {} needs {} has {} readiness {} desired {} chain '{}'", static_cast<unsigned>(blocker.key.kind),
				blocker.key.primaryID, blocker.minimumRevision, current.artifact.revision, static_cast<unsigned>(current.artifact.readiness),
				current.desiredRevision, current.blockerChain);
			if (blocker.key.kind == br::render::ArtifactKind::TextureBinding && current.desiredRevision == 0) {
				// No binding asked for yet: the texture's residency has not finished.
				if (m_textureStreamingManager)
					text += " (" + m_textureStreamingManager->DescribePipelineTexture(static_cast<std::uint32_t>(blocker.key.primaryID)) + ")";
			}
		}
	}
	return text;
}

void MaterialManager::ScheduleGpuVisibleSnapshotCommit(bool forceGraphSnapshot) {
	if (forceGraphSnapshot) m_forceSnapshotCommit.store(true, std::memory_order_release);
	bool expected = false;
	if (!m_snapshotCommitScheduled.compare_exchange_strong(
		expected, true, std::memory_order_acq_rel)) return;
	const bool submitted = m_snapshotCommitScope.Valid() &&
		TaskSchedulerManager::GetInstance().Submit(
			m_snapshotCommitScope, TaskLane::Streaming, TaskDomain::MaterialAcceptance,
			"MaterialManager::CommitGpuVisibleSnapshot",
			[this](const br::TaskContext& context) {
				if (!context.StopRequested()) {
					const bool force = m_forceSnapshotCommit.exchange(
						false, std::memory_order_acq_rel);
					(void)CommitGpuVisibleSnapshot(force);
				}
				m_snapshotCommitScheduled.store(false, std::memory_order_release);
				// Close the producer race: a force request arriving after the exchange
				// above must schedule a successor even if it observed this task active.
				if (!context.StopRequested() &&
					m_forceSnapshotCommit.load(std::memory_order_acquire)) {
					ScheduleGpuVisibleSnapshotCommit(true);
				}
			});
	if (!submitted) m_snapshotCommitScheduled.store(false, std::memory_order_release);
}

bool MaterialManager::TryActivatePublishedMaterialState(
	const std::shared_ptr<const br::render::PublishedRendererState>& published) {
	const auto materialState = published
		? published->materials.payload.Get<br::render::PublishedMaterialState>() : nullptr;
	if (!materialState || !materialState->baseTable || !materialState->evalTable ||
		!materialState->openPbrTable || !materialState->slabTable || !materialState->bindingSpanTable ||
		!materialState->coverageTable || published->materials.revision == 0 ||
		published->materials.revision < m_activeMaterialPublishedRevision) {
		return false;
	}
	// A published material state is immutable and closed over the exact texture
	// binding and upload revisions used to build it.  Do not require it to equal
	// the newest desired revision here: texture streaming can invalidate the next
	// revision every frame, and that latest-only gate prevented every completed
	// intermediate state from ever becoming active.  Activate coherent revisions
	// monotonically while the graph continues preparing the newest state.
	for (const auto& resolver : m_materialTableResolvers) {
		if (!resolver) {
			return false;
		}
	}
	if (published->materials.revision == m_activeMaterialPublishedRevision) {
		return true;
	}
	m_materialGraphActive = true;
	m_activeMaterialPublishedRevision = published->materials.revision;
	return true;
}

unsigned int MaterialManager::AcquireCompileFlagsSlot(MaterialCompileFlags flags, unsigned int count) {
	ZoneScopedN("MaterialManager::AcquireCompileFlagsSlot");
	if (count == 0u) {
		throw std::invalid_argument("AcquireCompileFlagsSlot requires a non-zero count");
	}
	RegistryLock registryLock(m_registryMutex);
	const auto result = m_compileFlagsRegistry.Acquire(flags, count);
	// This is an authoring mutation only. GPU scratch capacity is reconciled by
	// CommitGpuVisibleSnapshot, which publishes the matching material revision;
	// resizing a live scratch buffer from an import worker races frame recording.
	return result.slot;
}

bool MaterialManager::ReleaseCompileFlagsSlot(MaterialCompileFlags flags, unsigned int count) {
	ZoneScopedN("MaterialManager::ReleaseCompileFlagsSlot");
	RegistryLock registryLock(m_registryMutex);
	if (!m_compileFlagsRegistry.Release(flags, count)) {
		spdlog::error(
			"MaterialManager::ReleaseCompileFlagsSlot rejected flags=0x{:X} count={}",
			static_cast<uint64_t>(flags),
			count);
		return false;
	}
	return true;
}

unsigned int MaterialManager::GetRasterBucketCount() const {
	RegistryLock registryLock(m_registryMutex);
	return m_rasterBucketsUsed;
}

unsigned int MaterialManager::GetRasterBucketForFlags(MaterialRasterFlags rasterFlags) const {
	RegistryLock registryLock(m_registryMutex);
	return GetRasterBucketForFlagsLocked(rasterFlags);
}

unsigned int MaterialManager::GetRasterBucketForFlagsLocked(MaterialRasterFlags rasterFlags) const {
	const auto it = m_rasterFlagToBucketMapping.find(static_cast<uint32_t>(rasterFlags));
	if (it != m_rasterFlagToBucketMapping.end()) {
		return it->second;
	}
	spdlog::error("Raster flags not found in mapping!");
	return 0;
}

MaterialRasterFlags MaterialManager::GetRasterFlagsForBucket(unsigned int bucketIndex) const {
	RegistryLock registryLock(m_registryMutex);
	if (bucketIndex < m_bucketToRasterFlagMapping.size()) {
		return m_bucketToRasterFlagMapping[bucketIndex];
	}
	spdlog::error("Bucket index out of range!");
	return MaterialRasterFlags::MaterialRasterFlagsNone;
}

unsigned int MaterialManager::AcquireRasterBucket(MaterialRasterFlags rasterFlags, unsigned int count) {
	if (count == 0u) {
		// A lookup is still a read of registry state: another thread may be
		// inserting a bucket, and rehashing the map underneath this find is a
		// crash rather than a stale answer.
		RegistryLock registryLock(m_registryMutex);
		return GetRasterBucketForFlagsLocked(rasterFlags);
	}
	RegistryLock registryLock(m_registryMutex);

	unsigned int slot;
	auto it = m_rasterFlagToBucketMapping.find(static_cast<uint32_t>(rasterFlags));
	if (it != m_rasterFlagToBucketMapping.end()) {
		slot = it->second;
		m_rasterBucketUsageCounts[slot] += count;
		return slot;
	}
	if (!m_freeRasterBuckets.empty()) {
		slot = m_freeRasterBuckets.back();
		m_freeRasterBuckets.pop_back();
		m_bucketToRasterFlagMapping[slot] = rasterFlags;
		m_rasterBucketUsageCounts[slot] = count;
	}
	else {
		slot = m_rasterBucketsUsed++;
		m_bucketToRasterFlagMapping.push_back(rasterFlags);
		m_rasterBucketUsageCounts.push_back(count);
	}

	m_rasterFlagToBucketMapping[static_cast<uint32_t>(rasterFlags)] = slot;
	return slot;
}

void MaterialManager::ReleaseRasterBucket(MaterialRasterFlags rasterFlags) {
	RegistryLock registryLock(m_registryMutex);
	const auto it = m_rasterFlagToBucketMapping.find(static_cast<uint32_t>(rasterFlags));
	if (it == m_rasterFlagToBucketMapping.end()) {
		spdlog::error("Raster flags not found in mapping during release!");
		return;
	}

	const unsigned int slot = it->second;
	if (slot >= m_rasterBucketUsageCounts.size() || m_rasterBucketUsageCounts[slot] == 0u) {
		spdlog::error("Raster bucket usage underflow for slot {}!", slot);
		return;
	}

	m_rasterBucketUsageCounts[slot]--;
	if (m_rasterBucketUsageCounts[slot] != 0u) {
		return;
	}

	m_rasterFlagToBucketMapping.erase(it);
	m_bucketToRasterFlagMapping[slot] = MaterialRasterFlagsNone;
	m_freeRasterBuckets.push_back(slot);

	while (m_rasterBucketsUsed > 0u) {
		const unsigned int tailSlot = m_rasterBucketsUsed - 1u;
		if (tailSlot >= m_rasterBucketUsageCounts.size() ||
			m_rasterBucketUsageCounts[tailSlot] != 0u ||
			m_bucketToRasterFlagMapping[tailSlot] != MaterialRasterFlagsNone) {
			break;
		}

		m_rasterBucketsUsed--;
		m_bucketToRasterFlagMapping.pop_back();
		m_rasterBucketUsageCounts.pop_back();
		m_freeRasterBuckets.erase(
			std::remove(m_freeRasterBuckets.begin(), m_freeRasterBuckets.end(), tailSlot),
			m_freeRasterBuckets.end());
	}
}
