#include "Integrations/Terrain/BrTerrain.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <utility>

#include "BasicRenderer/Diagnostics/OutputTypes.h"
#include "BasicRenderer/Diagnostics/TerrainRvtTelemetry.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BuiltinResources.h"
#include "Render/PassBuilders.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Settings/SettingsManager.h"
#include "Terrain/Residency/TerrainStateArtifacts.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>

namespace br::render {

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

		// Each frame's UpdateContext and the terrain settings, read once a frame however many passes ask.
		class BrTerrainFrameSource final : public terrain::IFrameSource {
		public:
			BrTerrainFrameSource() {
				auto& settings = SettingsManager::GetInstance();
				m_stochastic = settings.getSettingGetter<bool>("enableTerrainStochasticSampling");
				m_stochasticDiffuse = settings.getSettingGetter<bool>("enableTerrainStochasticDiffuseSampling");
				m_stochasticNormal = settings.getSettingGetter<bool>("enableTerrainStochasticNormalSampling");
				m_stochasticDerivativeNormals = settings.getSettingGetter<bool>("enableTerrainStochasticDerivativeNormalSampling");
				m_blendCurve = settings.getSettingGetter<float>("terrainStochasticBlendCurve");
				m_gaussian = settings.getSettingGetter<bool>("enableTerrainGaussianStochasticSampling");
				m_parallax = settings.getSettingGetter<bool>("enableParallaxOcclusionMapping");
				m_terrainParallax = settings.getSettingGetter<bool>("enableTerrainParallaxOcclusionMapping");
				m_parallaxHeightScale = settings.getSettingGetter<float>("terrainParallaxHeightScale");
				m_parallaxMaxSteps = settings.getSettingGetter<uint32_t>("terrainParallaxMaxSteps");
				m_fadeStart = settings.getSettingGetter<float>("terrainParallaxFadeStartDistance");
				m_fadeEnd = settings.getSettingGetter<float>("terrainParallaxFadeEndDistance");
				m_rvt = settings.getSettingGetter<bool>("enableTerrainRvt");
				m_forceDirect = settings.getSettingGetter<bool>("forceDirectTerrainRvtFallback");
				m_debugView = settings.getSettingGetter<uint32_t>("terrainRvtDebugView");
			}

			std::shared_ptr<const terrain::Frame> ReadFrame(const org::IHostExecutionData* hostData) const override {
				const auto* update = hostData ? hostData->Get<UpdateContext>() : nullptr;
				if (!update) return nullptr;
				const uint64_t key = update->frameNumber ^ (uint64_t{ update->stagedRun } << 40);
				std::scoped_lock lock(m_mutex);
				if (m_last && m_lastKey == key) return m_last;
				auto frame = std::make_shared<terrain::Frame>();
				auto& c = frame->constants;
				const auto& camera = update->primaryCamera.info.positionWorldSpace;
				c.cameraPositionWS = { camera.x, camera.y, camera.z };
				c.frameIndex = static_cast<uint32_t>(update->frameNumber);
				c.rvtEnabled = m_rvt() ? 1u : 0u;
				c.rvtForceDirect = m_forceDirect() ? 1u : 0u;
				c.rvtDebugView = m_debugView();
				c.rvtTelemetry = IsTerrainRvtTelemetryDebugEnabled() ? 1u : 0u;
				c.stochasticSampling = m_stochastic() ? 1u : 0u;
				c.stochasticDiffuse = m_stochasticDiffuse() ? 1u : 0u;
				c.stochasticNormal = m_stochasticNormal() ? 1u : 0u;
				c.stochasticDerivativeNormals = m_stochasticDerivativeNormals() ? 1u : 0u;
				c.gaussianStochastic = m_gaussian() ? 1u : 0u;
				c.stochasticBlendCurve = m_blendCurve();
				c.parallax = (m_parallax() && m_terrainParallax()) ? 1u : 0u;
				c.parallaxHeightScale = m_parallaxHeightScale();
				c.parallaxMaxSteps = m_parallaxMaxSteps();
				c.parallaxFadeStart = m_fadeStart();
				c.parallaxFadeEnd = m_fadeEnd();
				c.debugGeometricHeight = update->outputType == static_cast<unsigned int>(OutputType::TERRAIN_GEOMETRIC_HEIGHT) ? 1u : 0u;
				frame->rvt = BrTerrainRvtConfig();
				// The published terrain's generation: TerrainManager advances it for every SetActiveTerrain and ClearActiveTerrain.
				if (update->publishedRendererState) {
					if (const auto terrainState = update->publishedRendererState->terrain.payload.Get<PublishedTerrainState>())
						frame->contentRevision = terrainState->terrainGeneration;
				}
				m_last = std::move(frame);
				m_lastKey = key;
				return m_last;
			}

		private:
			std::function<bool()> m_stochastic, m_stochasticDiffuse, m_stochasticNormal, m_stochasticDerivativeNormals, m_gaussian,
				m_parallax, m_terrainParallax, m_rvt, m_forceDirect;
			std::function<float()> m_blendCurve, m_parallaxHeightScale, m_fadeStart, m_fadeEnd;
			std::function<uint32_t()> m_parallaxMaxSteps, m_debugView;
			mutable std::mutex m_mutex;
			mutable std::shared_ptr<const terrain::Frame> m_last;
			mutable uint64_t m_lastKey = 0;
		};

	} // namespace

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

	void DeclareBrTerrainSampling(org::PassBuilder& builder, bool rvt) {
		terrain::DeclareSampling(builder, rvt);
	}

	std::unique_ptr<org::IRenderGraphExtension> MakeBrTerrainExtension(std::shared_ptr<const terrain::Persistent> persistent, bool rvt,
		org::ExternalInsertPoint insertPoint) {
		static const auto frameSource = std::make_shared<const BrTerrainFrameSource>();
		terrain::Options options;
		if (auto* host = CLodModuleHost()) options.host = host;
		else options.host = &BrDefaultModuleHost();
		options.frameSource = frameSource;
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
