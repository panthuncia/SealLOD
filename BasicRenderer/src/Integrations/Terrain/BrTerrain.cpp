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
#include "Integrations/Materials/MaterialDescriptionGraph.h"
#include "Integrations/Materials/Programs/BrProviderResources.h"
#include "Render/PassBuilders.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Settings/SettingsManager.h"
#include "Terrain/Residency/TerrainStateArtifacts.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Assets/MaterialOverlay.h>
#include <BasicRenderer/Assets/ContributorProgram.h>
#include <ORGMaterials/ContributorProgram.h>
#include <ORGMaterials/Materials.h>
#include <ORGMaterials/ProviderLibrary.h>
#include <ORGModuleServices/Modules/ShaderInterfaceDeclare.h>
#if BASICRENDERER_HAS_MTLX
#include <ORGMaterials/MaterialsMtlx.h>
#endif
#include "Integrations/Terrain/BrTerrainLayerList.h"

#include <cstdlib>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <string_view>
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
			::org::materials::OverlaySourceDesc source;
			source.name = kTerrainOverlaySourceName;
			source.op = org::materials::slab::OverlayOperator::MixOver;
			source.shape = ::org::materials::OverlaySlabShape();
			source.include = "MaterialsHost/terrain_overlay_source.hlsli";
			source.distanceFunction = "BrTerrainOverlayDistance";
			source.surfaceFunction = "BrTerrainOverlaySurface";
			source.resources = { std::string(org::terrain::kSamplingResources) };
			std::string error;
			if (!RegisterMaterialOverlaySource(std::move(source), &error)) spdlog::error("Terrain: the terrain overlay source: {}", error);
		});
	}

	void RegisterBrTerrainProviders() {
		static std::once_flag once;
		std::call_once(once, [] {
			// What the nodes read: the module's sampling resources, the RVT's among them (optional: declared where the graph has it).
			RegisterBrProviderResourceInterface(std::string(org::terrain::kSamplingResources), org::terrain::SamplingInterfaceResources(true));
			// The record list terrain.layers' exports (BrTerrainLayerList.h), which the library's declaration names.
			RegisterBrTerrainLayerListResources();
			const std::filesystem::path library = BrModuleShaderDirectory(org::terrain::kShaderPrefix) / std::string(org::terrain::kProviderLibrary);
			const auto registered = ::org::materials::RegisterProviderLibrary(library, org::terrain::kHostShaderPrefix);
			if (!registered.Ok()) {
				spdlog::error("Terrain: the provider library {} does not register; terrain renders through the proxy:\n{}", library.string(),
					org::materials::graph::FormatDiagnostics(registered.diagnostics));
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

	org::terrain::RvtConfig BrTerrainRvtConfig() {
		org::terrain::RvtConfig config;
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

	void EnsureBrTerrainPersistent(org::terrain::Persistent& persistent, bool rvt) {
		org::terrain::EnsurePersistent(persistent, BrTerrainRvtConfig(), rvt);
	}

	void DeclareBrTerrainTextures(org::PassBuilder& builder) {
		// The per-frame constants: the material sampler reads the debug output type (ShouldTrackMaterialSelectedMipDebug).
		builder.ConstantBuffer(Builtin::PerFrameBuffer);
		builder.ShaderResource(Builtin::Material::TextureStreamingMetadataBuffer);
		builder.UnorderedAccess(Builtin::Material::TextureStreamingFeedbackBuffer);
	}

	std::shared_ptr<const org::terrain::Frame> MakeBrTerrainFrame(const UpdateContext& update) {
		static const BrTerrainSettings settings;
		auto frame = std::make_shared<org::terrain::Frame>();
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

	TerrainMaterialForm BrTerrainMaterialFormInUse() {
		static const TerrainMaterialForm form = [] {
			const char* value = std::getenv("BR_TERRAIN_FORM");
			const std::string text = value ? value : "";
			const auto parsed = text == "land" ? TerrainMaterialForm::Land : TerrainMaterialForm::CustomNode;
			if (!text.empty() && text != "land" && text != "custom")
				spdlog::warn("Terrain: BR_TERRAIN_FORM={} is not custom or land; the custom-node form", text);
			spdlog::info("Terrain: the material's {} form (BR_TERRAIN_FORM)", BrTerrainMaterialFormName(parsed));
			return parsed;
		}();
		return form;
	}

	const char* BrTerrainMaterialFormName(TerrainMaterialForm form) {
		return form == TerrainMaterialForm::Land ? "land" : "custom";
	}

	namespace {

		std::mutex g_sourcesMutex;
		std::optional<BrTerrainMaterialSources> g_sources;

		BrTerrainMaterialSources TerrainMaterialSources() {
			std::scoped_lock lock(g_sourcesMutex);
			if (g_sources) return *g_sources;
			BrTerrainMaterialSources sources;
#if BASICRENDERER_HAS_MTLX
			const std::filesystem::path materials = BrModuleShaderDirectory(::org::materials::kShaderPrefix);
			sources.mtlxLibraries = ::org::materials::mtlx::Libraries::StagedLibraries(materials);
			sources.orgmlib = ::org::materials::mtlx::Libraries::StagedOrgmlib(materials);
#endif
			sources.terrainShaders = BrModuleShaderDirectory(org::terrain::kShaderPrefix);
			return sources;
		}

		struct LoadedTerrainMaterial {
			std::shared_ptr<const org::materials::graph::MaterialGraph> forms[2];
			std::string error;
		};

		const LoadedTerrainMaterial& LoadedTerrainMaterialForms() {
			static const LoadedTerrainMaterial loaded = [] {
				LoadedTerrainMaterial made;
#if BASICRENDERER_HAS_MTLX
				const BrTerrainMaterialSources sources = TerrainMaterialSources();
				const std::filesystem::path document = sources.terrainShaders / std::string(org::terrain::kMaterialDocument);
				try {
					const auto libraries = ::org::materials::mtlx::Libraries::Load(sources.mtlxLibraries, sources.orgmlib, BrTerrainMaterialLibraries());
					const ::org::materials::mtlx::LoadResult result = ::org::materials::mtlx::LoadFile(*libraries, document);
					for (const auto form : { TerrainMaterialForm::CustomNode, TerrainMaterialForm::Land }) {
						const std::string_view name = form == TerrainMaterialForm::Land ? org::terrain::kLandMaterial : org::terrain::kCustomNodeMaterial;
						const ::org::materials::mtlx::LoadedMaterial* material = result.Find(name);
						if (!material || material->proxy) {
							std::string why = org::materials::graph::FormatDiagnostics(result.diagnostics);
							if (material) why += org::materials::graph::FormatDiagnostics(material->diagnostics);
							made.error += std::string(name) + " does not load from " + document.string() + ":\n" + why;
							continue;
						}
						made.forms[form == TerrainMaterialForm::Land ? 1 : 0] = std::make_shared<const org::materials::graph::MaterialGraph>(material->graph);
					}
				} catch (const std::exception& e) {
					made.error = document.string() + ": " + e.what();
				}
#else
				made.error = "this build has no MaterialX (BASICRENDERER_WITH_MATERIALX): the terrain material's document cannot load";
#endif
				if (!made.error.empty()) spdlog::error("Terrain: {}", made.error);
				else spdlog::info("Terrain: material document {} loaded (forms custom and land)", std::string(org::terrain::kMaterialDocument));
				return made;
			}();
			return loaded;
		}

	} // namespace

	void SetBrTerrainMaterialSources(BrTerrainMaterialSources sources) {
		std::scoped_lock lock(g_sourcesMutex);
		g_sources = std::move(sources);
	}

	BrTerrainMaterialSources BrTerrainMaterialSourcesInUse() {
		return TerrainMaterialSources();
	}

	std::vector<std::filesystem::path> BrTerrainMaterialLibraries() {
		const BrTerrainMaterialSources sources = TerrainMaterialSources();
		return { sources.terrainShaders / std::string(org::terrain::kProviderLibrary), sources.terrainShaders / std::string(org::terrain::kLandLibrary) };
	}

	std::shared_ptr<const org::materials::graph::MaterialGraph> BrTerrainMaterialGraph(TerrainMaterialForm form) {
		const LoadedTerrainMaterial& loaded = LoadedTerrainMaterialForms();
		const auto& graph = loaded.forms[form == TerrainMaterialForm::Land ? 1 : 0];
		if (!graph) throw std::runtime_error("the terrain material's " + std::string(BrTerrainMaterialFormName(form)) + " form: " + loaded.error);
		return graph;
	}

	std::optional<org::terrain::Options::HostBake> BrTerrainLandRvtBake() {
		// Made once: the bake row's program and block do not change within a run.
		static const std::optional<org::terrain::Options::HostBake> made = []() -> std::optional<org::terrain::Options::HostBake> {
			try {
				br::materials::TerrainGraphArguments row;
				row.sampleFlags = br::materials::kTerrainSampleGeometricDisplacement;
				const org::materials::graph::MaterialGraph graph = br::materials::BuildTerrainMaterialGraph(row, TerrainMaterialForm::Land);
				ContributorProgramHost host = GetContributorProgramHost();
				host.options.usageName = "terrain RVT bake";
				const ::org::materials::ContributorProgram program = ::org::materials::RegisterContributorProgram(graph, *host.providers, host.options);
				if (!program.ok) {
					spdlog::error("Terrain: the RVT's bake program does not compile ({}); the RVT bakes the module's evaluation", program.error);
					return std::nullopt;
				}
				org::terrain::Options::HostBake b;
				b.enabled = true;
				b.defines = program.defines;
				std::wstring block;
				for (size_t i = 0; i + 3 < program.block.size(); i += 4) {
					if (!block.empty()) block += L",";
					block += std::format(L"uint4({}u,{}u,{}u,{}u)", program.block[i], program.block[i + 1], program.block[i + 2], program.block[i + 3]);
				}
				const size_t rows = program.block.size() / 4;
				b.defines.push_back({ L"MATERIALS_PROGRAM_INLINE_ROWS", std::to_wstring(rows == 0 ? 1 : rows) });
				b.defines.push_back({ L"MATERIALS_PROGRAM_INLINE_BLOCK", rows == 0 ? std::wstring(L"uint4(0u,0u,0u,0u)") : block });
				b.declare = [](org::PassBuilder& builder) {
					using org::modules::ShaderInterfaceAccess;
					for (const std::string_view name : { ::org::materials::res::Slab::GgxAlbedo, ::org::materials::res::Slab::FonAlbedo,
							 ::org::materials::res::Slab::SpecularMoments, ::org::materials::res::Slab::FuzzTable, ::org::materials::res::Slab::DielectricAlbedo, org::terrain::kLayerListRecordsExport,
							 org::terrain::kLayerListStateExport })
						org::modules::DeclareShaderInterfaceResource(builder, { .name = std::string(name), .access = ShaderInterfaceAccess::ShaderResource });
				};
				spdlog::info("Terrain: the RVT bakes the land form's program {:016x} ({} block rows)", program.key, rows);
				return b;
			} catch (const std::exception& e) {
				spdlog::error("Terrain: the RVT's bake program: {}; the RVT bakes the module's evaluation", e.what());
				return std::nullopt;
			}
		}();
		return made;
	}

	org::terrain::Options::HostBake BrTerrainRvtBake() {
		org::terrain::Options::HostBake bake;
		if (BrTerrainMaterialFormInUse() != TerrainMaterialForm::Land) return bake;
		// BR_TERRAIN_HOST_BAKE=0 keeps the module's own bake under the land form (a comparison switch: what the bake changes).
		static const bool hostBake = [] {
			const char* value = std::getenv("BR_TERRAIN_HOST_BAKE");
			const bool on = !value || std::string_view(value) != "0";
			if (!on) spdlog::info("Terrain: the RVT bakes the module's evaluation under the land form (BR_TERRAIN_HOST_BAKE=0)");
			return on;
		}();
		if (!hostBake) return bake;
		const std::optional<org::terrain::Options::HostBake> made = BrTerrainLandRvtBake();
		return made ? *made : bake;
	}

	std::unique_ptr<org::IRenderGraphExtension> MakeBrTerrainExtension(std::shared_ptr<const org::terrain::Persistent> persistent, bool rvt,
		org::ExternalInsertPoint insertPoint) {
		org::terrain::Options options;
		if (auto* host = CLodModuleHost()) options.host = host;
		else options.host = &BrDefaultModuleHost();
		options.shaderDirectory = BrModuleShaderDirectory(org::terrain::kShaderPrefix);
		options.persistent = std::move(persistent);
		options.rvt = rvt;
		options.rvtConfig = rvt ? options.persistent->rvtShape : BrTerrainRvtConfig();
		options.telemetry = IsTerrainRvtTelemetryDebugEnabled();
		options.insertPoint = std::move(insertPoint);
		options.techniquePath = "Primary Visibility::Terrain RVT";
		options.declareTextures = DeclareBrTerrainTextures;
		// The graph form bakes its own program into the RVT.
		if (rvt) options.rvtBake = BrTerrainRvtBake();
		return org::terrain::MakeExtension(std::move(options));
	}

} // namespace br::render
