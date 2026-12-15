#include "Integrations/Terrain/BrTerrain.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <utility>

#include "BasicRenderer/Diagnostics/OutputTypes.h"
#include "BasicRenderer/Diagnostics/TerrainRvtTelemetry.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BuiltinResources.h"
#include "Integrations/BrModuleShaderRoots.h"
#include "Integrations/Materials/Programs/BrProviderResources.h"
#include "Render/PassBuilders.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Settings/SettingsManager.h"
#include "Terrain/Residency/TerrainStateArtifacts.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Assets/MaterialOverlay.h>
#include <Materials/ProviderLibrary.h>

#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>

#include <spdlog/spdlog.h>

namespace br::render {

	void RegisterBrTerrainOverlaySource() {
		static std::once_flag once;
		std::call_once(once, [] {
			if (const char* value = std::getenv("BR_TERRAIN_OVERLAY_SOURCE"); value && value[0] == '0') {
				spdlog::info("Terrain: the terrain overlay source is not registered (BR_TERRAIN_OVERLAY_SOURCE=0)");
				return;
			}
			::materials::OverlaySourceDesc source;
			source.name = kTerrainOverlaySourceName;
			source.op = slab::OverlayOperator::MixOver;
			source.shape = ::materials::OverlaySlabShape();
			source.include = "MaterialsHost/terrain_overlay_source.hlsli";
			source.distanceFunction = "BrTerrainOverlayDistance";
			source.surfaceFunction = "BrTerrainOverlaySurface";
			source.resources = { std::string(terrain::kSamplingResources) };
			std::string error;
			if (!RegisterMaterialOverlaySource(std::move(source), &error)) spdlog::error("Terrain: the terrain overlay source: {}", error);
		});
	}

	void RegisterBrTerrainProviders() {
		static std::once_flag once;
		std::call_once(once, [] {
			// What the nodes read: the module's sampling resources, the RVT's among them (optional: declared where the graph has it).
			RegisterBrProviderResourceInterface(std::string(terrain::kSamplingResources), terrain::SamplingInterfaceResources(true));
			const std::filesystem::path library = BrModuleShaderDirectory(terrain::kShaderPrefix) / std::string(terrain::kProviderLibrary);
			const auto registered = ::materials::RegisterProviderLibrary(library, terrain::kHostShaderPrefix);
			if (!registered.Ok()) {
				spdlog::error("Terrain: the provider library {} does not register; terrain renders through the proxy:\n{}", library.string(),
					slab::mg::FormatDiagnostics(registered.diagnostics));
				return;
			}
			spdlog::info("Terrain: provider library {} registered ({} providers)", library.string(), registered.names.size());
		});
	}

	namespace {

		uint32_t SettingU32(const char* name, uint32_t fallback) {
			try { return SettingsManager::GetInstance().cachedSettingValue<uint32_t>(name); }
			catch (...) { return fallback; }
		}
		float SettingFloat(const char* name, float fallback) {
			try { return SettingsManager::GetInstance().cachedSettingValue<float>(name); }
			catch (...) { return fallback; }
		}
		bool SettingBool(const char* name, bool fallback) {
			try { return SettingsManager::GetInstance().getSettingGetter<bool>(name)(); }
			catch (...) { return fallback; }
		}

		// Block-compressed atlases are written through a UAV of one R32G32B32A32_UINT texel per block: relaxed format casting
		// (D3D12; Vulkan reports it unsupported).
		bool CompressionSupported() {
			static const bool supported = [] {
				::EnhancedBarriersFeatureInfo info{};
				const bool queried = rhi::IsOk(DeviceManager::GetInstance().GetDevice().QueryFeatureInfo(&info.header));
				return queried && info.relaxedFormatCasting;
			}();
			return supported;
		}

		// The terrain settings' getters, made once.
		struct BrTerrainSettings {
			std::function<bool()> stochastic, stochasticDiffuse, stochasticNormal, stochasticDerivativeNormals, gaussian, parallax,
				terrainParallax, rvt, forceDirect;
			std::function<float()> blendCurve, parallaxHeightScale, fadeStart, fadeEnd;
			std::function<uint32_t()> parallaxMaxSteps, debugView;
			BrTerrainSettings() {
				auto& settings = SettingsManager::GetInstance();
				stochastic = settings.getSettingGetter<bool>("enableTerrainStochasticSampling");
				stochasticDiffuse = settings.getSettingGetter<bool>("enableTerrainStochasticDiffuseSampling");
				stochasticNormal = settings.getSettingGetter<bool>("enableTerrainStochasticNormalSampling");
				stochasticDerivativeNormals = settings.getSettingGetter<bool>("enableTerrainStochasticDerivativeNormalSampling");
				blendCurve = settings.getSettingGetter<float>("terrainStochasticBlendCurve");
				gaussian = settings.getSettingGetter<bool>("enableTerrainGaussianStochasticSampling");
				parallax = settings.getSettingGetter<bool>("enableParallaxOcclusionMapping");
				terrainParallax = settings.getSettingGetter<bool>("enableTerrainParallaxOcclusionMapping");
				parallaxHeightScale = settings.getSettingGetter<float>("terrainParallaxHeightScale");
				parallaxMaxSteps = settings.getSettingGetter<uint32_t>("terrainParallaxMaxSteps");
				fadeStart = settings.getSettingGetter<float>("terrainParallaxFadeStartDistance");
				fadeEnd = settings.getSettingGetter<float>("terrainParallaxFadeEndDistance");
				rvt = settings.getSettingGetter<bool>("enableTerrainRvt");
				forceDirect = settings.getSettingGetter<bool>("forceDirectTerrainRvtFallback");
				debugView = settings.getSettingGetter<uint32_t>("terrainRvtDebugView");
			}
		};

	} // namespace

	float BrTerrainReyesNormalBlend() {
		return std::clamp(SettingFloat(kTerrainReyesNormalBlendSettingName, kTerrainReyesNormalBlendDefault), 0.0f, 1.0f);
	}

	uint32_t BrTerrainReyesNormalMipBias() {
		return (std::min)(SettingU32(kTerrainReyesNormalMipBiasSettingName, kTerrainReyesNormalMipBiasDefault), kTerrainReyesNormalMipBiasMax);
	}

	terrain::RvtConfig BrTerrainRvtConfig() {
		terrain::RvtConfig config;
		config.pageSize = SettingU32("terrainRvtPageSize", 128u);
		config.borderTexels = SettingU32("terrainRvtBorderTexels", 4u);
		config.atlasPagesWide = SettingU32("terrainRvtPhysicalAtlasPagesWide", 0u);
		config.atlasPagesHigh = SettingU32("terrainRvtPhysicalAtlasPagesHigh", 0u);
		config.atlasPoolCount = SettingU32("terrainRvtPhysicalAtlasPoolCount", 1u);
		config.clipPageTableResolution = SettingU32("terrainRvtClipPageTableResolution", 128u);
		config.maxTerrainSets = SettingU32("terrainRvtMaxTerrainSets", 8u);
		config.maxClipLevels = SettingU32("terrainRvtMaxClipLevels", 24u);
		config.maxGeneratedPagesPerFrame = SettingU32("terrainRvtMaxGeneratedPagesPerFrame", 64u);
		config.compression = SettingBool("terrainRvtCompression", true);
		config.mipCount = SettingU32("terrainRvtMipCount", 14u);
		config.mipOffset = SettingFloat("terrainRvtMipOffset", 0.0f);
		config.sourceTexelsPerWorld = SettingFloat("terrainRvtSourceTexelsPerWorld", 24.0f);
		config.refreshStalePages = SettingBool("terrainRvtRefreshStalePages", true);
		// Clamped warns once when compression was asked for and cannot be had.
		return config.Clamped(CompressionSupported());
	}

	void EnsureBrTerrainPersistent(terrain::Persistent& persistent, bool rvt) {
		terrain::EnsurePersistent(persistent, BrTerrainRvtConfig(), rvt);
	}

	void DeclareBrTerrainTextures(org::PassBuilder& builder) {
		// The per-frame constants: the material sampler reads the debug output type (ShouldTrackMaterialSelectedMipDebug).
		builder.ConstantBuffer(Builtin::PerFrameBuffer);
		builder.ShaderResource(Builtin::Material::TextureStreamingMetadataBuffer);
		builder.UnorderedAccess(Builtin::Material::TextureStreamingFeedbackBuffer);
	}

	std::shared_ptr<const terrain::Frame> MakeBrTerrainFrame(const UpdateContext& update) {
		static const BrTerrainSettings settings;
		auto frame = std::make_shared<terrain::Frame>();
		auto& c = frame->constants;
		const auto& camera = update.primaryCamera.info.positionWorldSpace;
		c.cameraPositionWS = { camera.x, camera.y, camera.z };
		c.frameIndex = static_cast<uint32_t>(update.frameNumber);
		c.rvtEnabled = settings.rvt() ? 1u : 0u;
		c.rvtForceDirect = settings.forceDirect() ? 1u : 0u;
		c.rvtDebugView = settings.debugView();
		c.rvtTelemetry = IsTerrainRvtTelemetryDebugEnabled() ? 1u : 0u;
		c.stochasticSampling = settings.stochastic() ? 1u : 0u;
		c.stochasticDiffuse = settings.stochasticDiffuse() ? 1u : 0u;
		c.stochasticNormal = settings.stochasticNormal() ? 1u : 0u;
		c.stochasticDerivativeNormals = settings.stochasticDerivativeNormals() ? 1u : 0u;
		c.gaussianStochastic = settings.gaussian() ? 1u : 0u;
		c.stochasticBlendCurve = settings.blendCurve();
		c.parallax = (settings.parallax() && settings.terrainParallax()) ? 1u : 0u;
		c.parallaxHeightScale = settings.parallaxHeightScale();
		c.parallaxMaxSteps = settings.parallaxMaxSteps();
		c.parallaxFadeStart = settings.fadeStart();
		c.parallaxFadeEnd = settings.fadeEnd();
		c.debugGeometricHeight = update.outputType == static_cast<unsigned int>(OutputType::TERRAIN_GEOMETRIC_HEIGHT) ? 1u : 0u;
		frame->rvt = BrTerrainRvtConfig();
		// The published terrain's generation: TerrainManager advances it for every SetActiveTerrain and ClearActiveTerrain.
		if (update.publishedRendererState) {
			if (const auto terrainState = update.publishedRendererState->terrain.payload.Get<PublishedTerrainState>())
				frame->contentRevision = terrainState->terrainGeneration;
		}
		return frame;
	}

	std::unique_ptr<org::IRenderGraphExtension> MakeBrTerrainExtension(std::shared_ptr<const terrain::Persistent> persistent, bool rvt,
		org::ExternalInsertPoint insertPoint) {
		terrain::Options options;
		if (auto* host = CLodModuleHost()) options.host = host;
		else options.host = &BrDefaultModuleHost();
		options.shaderDirectory = BrModuleShaderDirectory(terrain::kShaderPrefix);
		options.persistent = std::move(persistent);
		options.rvt = rvt;
		options.rvtConfig = rvt ? options.persistent->rvtShape : BrTerrainRvtConfig();
		options.telemetry = IsTerrainRvtTelemetryDebugEnabled();
		options.insertPoint = std::move(insertPoint);
		options.techniquePath = "Primary Visibility::Terrain RVT";
		options.declareTextures = DeclareBrTerrainTextures;
		return terrain::MakeExtension(std::move(options));
	}

} // namespace br::render
