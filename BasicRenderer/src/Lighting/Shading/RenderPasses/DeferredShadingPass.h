#pragma once

#include <ORGCORTAO/Cortao.h>
#include <array>
#include <functional>
#include <chrono>
#include <atomic>
#include <spdlog/spdlog.h>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Resources/PixelBuffer.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Scene/Scene.h"
#include "Runtime/Settings/SettingsManager.h"
#include "Pipeline/PassSupport/RecordHelpers.h"
#include "Pipeline/PassSupport/PassRevision.h"
#include "Runtime/Settings/RendererSettingsHelpers.h"
#include "PostProcessing/AmbientOcclusion/AmbientOcclusionSettings.h"
#include "Integrations/VirtualShadows/BrVsmBindings.h"
#include "Lighting/Shading/RenderPasses/SlabTileClassificationPasses.h"
#include "Pipeline/PipelineState/PipelineDescs.h"
#include <ORGVirtualShadowMaps/VsmReceiver.h>
#include <ORGMaterials/ClosureLighting.h>
#include "Integrations/Materials/BrSurfaceNames.h"
#include <ORGMaterials/Materials.h>
#include "Lighting/Subsurface/RenderPasses/ScreenSpaceSubsurfacePass.h"

// The deferred pipelines are the graph's: its shadowing mode and the global PSO flags at build. A setting that changes either
// rebuilds the graph (docs/renderer-architecture.md, "Pipelines").
// Slab dispatch classification (P4.2): the argument buffer and signature when it is on.
struct DeferredShadingBindings {
	br::render::slab_tiles::DeferredDispatch dispatch = br::render::slab_tiles::DeferredDispatch::Grid;
	org::ResourceBindingToken tileArgs;
	br::CommandSignatureState signature;
	// OP10.8: the screen-space subsurface's split targets (ScreenSpaceSubsurfacePass.h), when the graph has that pass.
	bool screenSpaceSubsurface = false;
	org::DeclaredViewToken subsurfaceIrradiance, subsurfaceParameters;
	bool splitSunShadow = false;
	org::DeclaredViewToken sunShadow;
};

struct DeferredShadingFrame {
	br::PipelineState pipeline;
	// Classified dispatch: `pipeline` shades the complex tiles (tiles mode) or the small pixel list (pixels modes); these the
	// simple class and the general pixel list (lighting classes, storage layout 7).
	br::PipelineState simplePipeline;
	br::PipelineState generalPipeline;
	br::PipelineState general4Pipeline; // the general class's 4-closure pixels (compiled programs; Materials_Program_Bins.md)
	br::PipelineState singlePipeline;   // the pixels of one closure with extensions, pixels modes (D133)
	br::PipelineState smallExtendedPipeline; // the pixels of two closures with extensions, pixels modes (D176)
	br::PipelineState generalExtendedPipeline;  // the pixels of 3 closures with extensions, pixels modes
	br::PipelineState general4ExtendedPipeline; // the pixels of 4 closures with extensions
	br::PipelineState plainSinglePipeline; // the complex pixels of one closure without extensions, pixels modes
	br::PipelineState sunShadowPipeline;   // the sun's shadow of the simple pipeline's pixels, before it; none without the split
	uint32_t tileCount = 0;
	ShadowingMode shadowingMode = ShadowingMode::None;
	bool punctualLights = true;
	ScreenSpaceAOMode screenSpaceAO = ScreenSpaceAOMode::Off;
	bool skybox = false;
	uint32_t groupsX = 0, groupsY = 0;
	bool rayTracedSunShadow = false;
	bool operator==(const DeferredShadingFrame& other) const {
		return pipeline.PeekPayload() == other.pipeline.PeekPayload() && pipeline.GetGeneration() == other.pipeline.GetGeneration()
			&& simplePipeline.PeekPayload() == other.simplePipeline.PeekPayload()
			&& simplePipeline.GetGeneration() == other.simplePipeline.GetGeneration()
			&& generalPipeline.PeekPayload() == other.generalPipeline.PeekPayload()
			&& generalPipeline.GetGeneration() == other.generalPipeline.GetGeneration()
			&& general4Pipeline.PeekPayload() == other.general4Pipeline.PeekPayload()
			&& general4Pipeline.GetGeneration() == other.general4Pipeline.GetGeneration()
			&& singlePipeline.PeekPayload() == other.singlePipeline.PeekPayload()
			&& singlePipeline.GetGeneration() == other.singlePipeline.GetGeneration()
			&& smallExtendedPipeline.PeekPayload() == other.smallExtendedPipeline.PeekPayload()
			&& smallExtendedPipeline.GetGeneration() == other.smallExtendedPipeline.GetGeneration()
			&& generalExtendedPipeline.PeekPayload() == other.generalExtendedPipeline.PeekPayload()
			&& generalExtendedPipeline.GetGeneration() == other.generalExtendedPipeline.GetGeneration()
			&& general4ExtendedPipeline.PeekPayload() == other.general4ExtendedPipeline.PeekPayload()
			&& general4ExtendedPipeline.GetGeneration() == other.general4ExtendedPipeline.GetGeneration()
			&& plainSinglePipeline.PeekPayload() == other.plainSinglePipeline.PeekPayload()
			&& plainSinglePipeline.GetGeneration() == other.plainSinglePipeline.GetGeneration()
			&& sunShadowPipeline.PeekPayload() == other.sunShadowPipeline.PeekPayload()
			&& sunShadowPipeline.GetGeneration() == other.sunShadowPipeline.GetGeneration() && tileCount == other.tileCount
			&& shadowingMode == other.shadowingMode && punctualLights == other.punctualLights && screenSpaceAO == other.screenSpaceAO
			&& skybox == other.skybox && groupsX == other.groupsX && groupsY == other.groupsY
			&& rayTracedSunShadow == other.rayTracedSunShadow;
	}
};

class DeferredShadingPass : public org::TypedRenderGraphPass<DeferredShadingPass, DeferredShadingFrame, DeferredShadingBindings> {
public:
	explicit DeferredShadingPass(bool skyboxEnabled = false, bool stochasticLighting = false,
		br::render::slab_tiles::DeferredDispatch dispatch = br::render::slab_tiles::DeferredDispatch::Grid,
		std::shared_ptr<ScreenSpaceSubsurfaceResources> screenSpaceSubsurface = nullptr)
		: m_screenSpaceSubsurface(std::move(screenSpaceSubsurface)), m_skyboxEnabled(skyboxEnabled), m_stochasticLighting(stochasticLighting),
		  m_dispatch(dispatch) {
		auto& settingsManager = SettingsManager::GetInstance();
		m_imageBasedLightingEnabled = settingsManager.getSettingGetter<bool>("enableImageBasedLighting")();
		m_punctualLightingEnabled = settingsManager.getSettingGetter<bool>("enablePunctualLighting")();
		// enableShadows follows ClusterLodShadowTechnique, and the graph is rebuilt when it changes. Stochastic lighting
		// shadows every light itself, the sun included, and no shadow map exists then.
		m_virtualShadowMaps = settingsManager.getSettingGetter<bool>("enableShadows")() && !stochasticLighting;
		// The screen-space AO output is declared for the technique the graph was built with.
		m_screenSpaceAOMode = br::ambient_occlusion::ReadScreenSpaceAOMode();
		m_rayTracedSunShadow = settingsManager.getSettingGetter<bool>("enableRayTracedShadows")()
			&& DeviceManager::GetInstance().GetCLodRayTracingSupported() && !stochasticLighting;
		m_clusteredLightingEnabled = settingsManager.getSettingGetter<bool>("enableClusteredLighting")();
		// Receiver counters go to org::vsm::res::Stats, and the flicker telemetry to org::vsm::res::ReceiverHistory, which the atlas makes with frame
		// telemetry on; both exist only with the virtual shadow map.
		m_virtualShadowReceiverTelemetry = m_virtualShadowMaps &&
			!br::runtime::renderer_settings::CLodVirtualShadowFrameTelemetryPath().empty();
		if (SplitSunShadow()) {
			const auto resolution = settingsManager.getSettingGetter<DirectX::XMUINT2>("renderResolution")();
			org::TextureDescription description;
			description.contentLifetime = rhi::ContentLifetime::Transient;
			description.channels = 1;
			// Full precision, so that the split changes no pixel.
			description.format = rhi::Format::R32_Float;
			description.hasSRV = description.hasUAV = true;
			description.imageDimensions.emplace_back(resolution.x, resolution.y, 0, 0);
			m_sunShadow = org::PixelBuffer::CreateSharedUnmaterialized(description);
			m_sunShadow->SetName("Deferred sun shadow");
		}
	}

	DeferredShadingBindings Declare(org::PassBuilder& builder) {
		DeferredShadingBindings bindings;
		bindings.dispatch = m_dispatch;
		if (m_dispatch != br::render::slab_tiles::DeferredDispatch::Grid) {
			bindings.tileArgs = builder.IndirectArguments(Builtin::SlabTiles::TileArgs);
			bindings.signature = br::render::DeclareCommandSignature(br::render::RawDispatchCommandSignature());
			builder.ShaderResource(Builtin::SlabTiles::TileList, Builtin::SlabTiles::PixelList);
		}
		builder.ShaderResource(Builtin::CameraBuffer,
			Builtin::Environment::PrefilteredCubemapsGroup,
			Builtin::Light::ActiveLightIndices,
			Builtin::Light::InfoBuffer,
			Builtin::Light::DirectionalLightCascadeBuffer,
			Builtin::Environment::InfoBuffer,
			Builtin::Environment::IrradianceSHBuffer,
			Builtin::Environment::CurrentCubemap,
			Builtin::Noise::BlueNoise2D);
		// The stored surface (header, record offset, pool) and the closure tables (FormSurfaceLoad).
		::org::materials::DeclareClosureLighting(builder, { .naming = br::render::BrSurfaceHostNaming() });
		builder.ShaderResource(Subresources(Builtin::PrimaryCamera::LinearDepthMap, org::Mip{ 0, 1 }));
		builder.UnorderedAccess(Builtin::Color::HDRColorTarget,
				Builtin::DebugVisualization,
				Builtin::Surface::Motion);

			if (m_virtualShadowMaps) {
				// The VSM's receiver reads (vsm.receiver) under the renderer's names; its statistics and receiver history
				// with the telemetry.
				org::vsm::DeclareReceiverReads(builder, { .telemetry = m_virtualShadowReceiverTelemetry, .bindings = &br::render::BrVsmBindings() });
			}

		if (m_clusteredLightingEnabled) {
			builder.ShaderResource(Builtin::Light::GridCells, Builtin::Light::GridIndices);
		}

		if (m_rayTracedSunShadow) {
			builder.ShaderResource(Builtin::RayTracing::SunShadow);
		}
		if (m_stochasticLighting) {
			builder.ShaderResource(Builtin::StochasticLighting::Diffuse, Builtin::StochasticLighting::Specular);
		}
		if (m_screenSpaceAOMode == ScreenSpaceAOMode::XeGTAO) {
			builder.ShaderResource(Builtin::GTAO::OutputAOTerm);
		} else if (m_screenSpaceAOMode == ScreenSpaceAOMode::CORTAO) {
			builder.ShaderResource(org::cortao::res::OutputAO);
		}

		builder.ConstantBuffer(Builtin::PerFrameBuffer);
		builder.PreferQueue(org::QueueKind::Compute);
		if (m_screenSpaceSubsurface) {
			bindings.screenSpaceSubsurface = true;
			bindings.subsurfaceIrradiance = builder.UnorderedAccess(m_screenSpaceSubsurface->irradiance).View();
			bindings.subsurfaceParameters = builder.UnorderedAccess(m_screenSpaceSubsurface->parameters).View();
		}
		if (SplitSunShadow()) {
			bindings.splitSunShadow = true;
			bindings.sunShadow = builder.UnorderedAccess(m_sunShadow).View();
		}

		// The variants this graph runs: its shadowing mode at the global flags of the build's settings. Declared, so the build
		// waits for them on its own thread while the old graph renders; a frame never compiles or switches variants. A setting
		// that would select others rebuilds the graph (docs/material/Materials_Cutover.md stage 5b).
		const UINT flags = SettingsGlobalPSOFlags();
		const auto variants = Variants();
		for (size_t i = 0; i < variants.size(); ++i) {
			m_pipelines[i] = variants[i] == kNoVariant ? br::PipelineState{}
				: br::render::DeclarePipeline(PSOManager::GetInstance().DeferredPipelineDesc(flags, static_cast<uint32_t>(BuiltShadowingMode()),
					variants[i]));
		}
		return bindings;
	}

	void Initialize() {}

	// Kept recordings (M6 step 5): the frame's choice is made here, each run, and the revision names all of it. Prepare only
	// returns it.
	// (M6 step 6: taken without side effects, so a staged recording takes it too: RenderGraphPass::TakeFrameValues.)
	void TakeFrameValues(const org::UpdateExecutionContext& execution) override {
		const auto* update = execution.hostData ? execution.hostData->Get<UpdateContext>() : nullptr;
		const auto* render = execution.hostData ? execution.hostData->Get<RenderContext>() : nullptr;
		if (!update && !render) return;
		m_frame = MakeFrame(update, render);
	}
	void Revision(std::vector<uint64_t>& out) const {
		br::render::AppendPipelineRevision(out, m_frame.pipeline);
		out.push_back(static_cast<uint64_t>(m_frame.shadowingMode) | (uint64_t(m_frame.screenSpaceAO) << 8u)
			| (uint64_t(m_frame.punctualLights) << 16u) | (uint64_t(m_frame.skybox) << 17u)
			| (uint64_t(m_frame.rayTracedSunShadow) << 18u));
		out.push_back((uint64_t(m_frame.groupsX) << 32u) | m_frame.groupsY);
		out.push_back(static_cast<uint64_t>(m_dispatch));
		if (m_dispatch != br::render::slab_tiles::DeferredDispatch::Grid) {
			br::render::AppendPipelineRevision(out, m_frame.simplePipeline);
			if (m_dispatch != br::render::slab_tiles::DeferredDispatch::Tiles) {
				br::render::AppendPipelineRevision(out, m_frame.generalPipeline);
				br::render::AppendPipelineRevision(out, m_frame.singlePipeline);
				br::render::AppendPipelineRevision(out, m_frame.smallExtendedPipeline);
				br::render::AppendPipelineRevision(out, m_frame.generalExtendedPipeline);
				br::render::AppendPipelineRevision(out, m_frame.plainSinglePipeline);
			}
			br::render::AppendPipelineRevision(out, m_frame.general4Pipeline);
			br::render::AppendPipelineRevision(out, m_frame.general4ExtendedPipeline);
		}
		if (SplitSunShadow()) br::render::AppendPipelineRevision(out, m_frame.sunShadowPipeline);
	}

	DeferredShadingFrame Prepare(const DeferredShadingBindings&, const org::PassPrepareContext& preparation) {
		const auto* update = preparation.preparationData->Get<UpdateContext>();
		const auto* render = preparation.preparationData->Get<RenderContext>();
		if (!update && !render) throw std::logic_error("DeferredShadingPass requires frame context");
		return m_frame;
	}

private:
	DeferredShadingFrame MakeFrame(const UpdateContext* update, const RenderContext* render) const {
		const auto resolution = update ? update->renderResolution : render->renderResolution;
		const auto& lighting = update ? update->lighting : render->lighting;
		DeferredShadingFrame frame{};
		// The graph's variants, compiled for the shadowing mode it was built with (the resources it declared). Until a rebuild for
		// a changed setting attaches, the frame keeps that mode.
		frame.shadowingMode = BuiltShadowingMode();
		frame.pipeline = m_pipelines[0];
		frame.simplePipeline = m_pipelines[1];
		frame.generalPipeline = m_pipelines[2];
		frame.general4Pipeline = m_pipelines[3];
		frame.singlePipeline = m_pipelines[4];
		frame.smallExtendedPipeline = m_pipelines[5];
		frame.generalExtendedPipeline = m_pipelines[6];
		frame.general4ExtendedPipeline = m_pipelines[7];
		frame.plainSinglePipeline = m_pipelines[8];
		frame.sunShadowPipeline = m_pipelines[9];
		frame.punctualLights = lighting.punctualLightingEnabled;
		// Until the graph is rebuilt for a changed setting, only what was declared is read.
		frame.screenSpaceAO = lighting.screenSpaceAOMode == m_screenSpaceAOMode ? m_screenSpaceAOMode : ScreenSpaceAOMode::Off;
		frame.skybox = m_skyboxEnabled;
		frame.groupsX = (resolution.x + 7u) / 8u; frame.groupsY = (resolution.y + 7u) / 8u;
		frame.tileCount = frame.groupsX * frame.groupsY;
		frame.rayTracedSunShadow = m_rayTracedSunShadow;
		return frame;
	}

public:
	static void Record(const DeferredShadingBindings& bindings, const DeferredShadingFrame& frame, org::PassRecordContext& context) {
		br::render::MiscConstants constants{};
		constants[MiscShadowingMode] = static_cast<uint32_t>(frame.shadowingMode);
		constants[MiscEnablePunctualLights] = frame.punctualLights ? 1u : 0u;
		constants[MiscScreenSpaceAOMode] = static_cast<uint32_t>(frame.screenSpaceAO);
		constants[MiscEnableSkybox] = frame.skybox ? 1u : 0u;
		constants[MiscEnableRayTracedSunShadow] = frame.rayTracedSunShadow ? 1u : 0u;
		constants[SS_SUBSURFACE_IRRADIANCE_UAV] = bindings.screenSpaceSubsurface ? context.Index(bindings.subsurfaceIrradiance) : ~0u;
		constants[SS_SUBSURFACE_PARAMETERS_UAV] = bindings.screenSpaceSubsurface ? context.Index(bindings.subsurfaceParameters) : ~0u;
		constants[MiscDeferredSunShadow] = bindings.splitSunShadow ? context.Index(bindings.sunShadow) : ~0u;
		using namespace br::render::slab_tiles;
		if (bindings.dispatch == DeferredDispatch::Grid) {
			br::render::DispatchCompute(context, frame.pipeline, constants, frame.groupsX, frame.groupsY);
			return;
		}
		// The complex classes first (the longer groups start earliest): the general4 and general pixels, then the small ones (or
		// the complex tiles); then the simple class. The tiles mode lists the general4 pixels too (OP5 stage 3g).
		// Every pixel list's shader takes the same base and finds its own list from it (slabPixelLists.hlsli).
		constants[MiscDeferredTileListBase] = GeneralPixelListBase(frame.tileCount);
		br::render::DispatchComputeIndirect(context, frame.general4ExtendedPipeline, constants, bindings.signature, bindings.tileArgs,
			kGeneral4ExtendedPixelsArgsOffset);
		br::render::DispatchComputeIndirect(context, frame.general4Pipeline, constants, bindings.signature, bindings.tileArgs,
			kGeneral4PixelsArgsOffset);
		if (bindings.dispatch != DeferredDispatch::Tiles) {
			br::render::DispatchComputeIndirect(context, frame.generalPipeline, constants, bindings.signature, bindings.tileArgs,
				kGeneralPixelsArgsOffset);
			br::render::DispatchComputeIndirect(context, frame.singlePipeline, constants, bindings.signature, bindings.tileArgs,
				kSinglePixelsArgsOffset);
			br::render::DispatchComputeIndirect(context, frame.generalExtendedPipeline, constants, bindings.signature, bindings.tileArgs,
				kGeneralExtendedPixelsArgsOffset);
			br::render::DispatchComputeIndirect(context, frame.smallExtendedPipeline, constants, bindings.signature, bindings.tileArgs,
				kSmallExtendedPixelsArgsOffset);
			br::render::DispatchComputeIndirect(context, frame.plainSinglePipeline, constants, bindings.signature, bindings.tileArgs,
				kPlainSinglePixelsArgsOffset);
		}
		if (bindings.dispatch == DeferredDispatch::Tiles) constants[MiscDeferredTileListBase] = 0u; // the complex tiles
		br::render::DispatchComputeIndirect(context, frame.pipeline, constants, bindings.signature, bindings.tileArgs,
			bindings.dispatch == DeferredDispatch::Tiles ? kComplexTilesArgsOffset : kSmallPixelsArgsOffset);
		if (bindings.dispatch == DeferredDispatch::PixelsGrid) {
			if (bindings.splitSunShadow) {
				br::render::DispatchCompute(context, frame.sunShadowPipeline, constants, frame.groupsX, frame.groupsY);
				context.UavBarrier();
			}
			br::render::DispatchCompute(context, frame.simplePipeline, constants, frame.groupsX, frame.groupsY);
			return;
		}
		constants[MiscDeferredTileListBase] = frame.tileCount;
		br::render::DispatchComputeIndirect(context, frame.simplePipeline, constants, bindings.signature, bindings.tileArgs,
			kSimpleTilesArgsOffset);
	}

private:
	static constexpr uint32_t kNoVariant = UINT32_MAX;
	// The variants the dispatch runs, in DeferredShadingFrame's order (PSOManager::DeferredPipelineDesc lists them): the pipeline,
	// simple, general, general4, single, small extended, general extended, general4 extended, plain single, the sun's shadow. Every classified mode
	// lists the 4-closure pixels (the tiles mode too, OP5 stage 3g); the pixels modes also list the others by closures and extensions (D133,
	// D176).
	std::array<uint32_t, 10> Variants() const {
		using br::render::slab_tiles::DeferredDispatch;
		const bool grid = m_dispatch == DeferredDispatch::Grid;
		const bool pixels = m_dispatch == DeferredDispatch::Pixels || m_dispatch == DeferredDispatch::PixelsGrid;
		return { m_dispatch == DeferredDispatch::Tiles ? 1u : grid ? 0u : 3u,
			grid ? kNoVariant : m_dispatch == DeferredDispatch::PixelsGrid ? 4u : 2u, pixels ? 5u : kNoVariant, grid ? kNoVariant : 6u,
			pixels ? 7u : kNoVariant, pixels ? 8u : kNoVariant,
			pixels ? 9u : kNoVariant, grid ? kNoVariant : 10u, pixels ? 11u : kNoVariant,
			SplitSunShadow() ? PSOManager::kDeferredSunShadowVariant : kNoVariant };
	}
	// The simple class's grid runs in two dispatches where the sun has a virtual shadow map: its shadow, then the rest (deferred.hlsl,
	// DEFERRED_SUN_SHADOW). Variant 4 is compiled for it in that mode.
	bool SplitSunShadow() const {
		return m_dispatch == br::render::slab_tiles::DeferredDispatch::PixelsGrid && BuiltShadowingMode() == ShadowingMode::VirtualShadowMaps;
	}
	// The mode the graph was built for: what Declare declared resources for.
	ShadowingMode BuiltShadowingMode() const {
		return m_stochasticLighting ? ShadowingMode::StochasticRayTraced
			: m_virtualShadowMaps ? ShadowingMode::VirtualShadowMaps : ShadowingMode::None;
	}
	// The global PSO flags as the renderer derives them each frame (RendererFrameUpdate.cpp), from the build's settings. Each
	// setting here rebuilds the graph when it changes (RendererSettings.cpp).
	static UINT SettingsGlobalPSOFlags() {
		auto& settings = SettingsManager::GetInstance();
		UINT flags = 0;
		if (settings.getSettingGetter<bool>("enableImageBasedLighting")()) flags |= PSOFlags::PSO_IMAGE_BASED_LIGHTING;
		if (settings.getSettingGetter<bool>("enableClusteredLighting")()) flags |= PSOFlags::PSO_CLUSTERED_LIGHTING;
		if (settings.getSettingGetter<bool>("enableScreenSpaceReflections")() ||
			(settings.getSettingGetter<bool>("enableRayTracedReflections")() && DeviceManager::GetInstance().GetCLodRayTracingSupported()))
			flags |= PSOFlags::PSO_SCREENSPACE_REFLECTIONS;
		return flags;
	}
	std::array<br::PipelineState, 10> m_pipelines; // the declared variants, in Variants()' order
	std::shared_ptr<ScreenSpaceSubsurfaceResources> m_screenSpaceSubsurface; // OP10.8: the split's targets, when the graph has the pass
	std::shared_ptr<org::PixelBuffer> m_sunShadow; // the sun's shadow between the two dispatches (SplitSunShadow)
	br::render::slab_tiles::DeferredDispatch m_dispatch = br::render::slab_tiles::DeferredDispatch::Grid;

	bool m_imageBasedLightingEnabled = true;
	bool m_punctualLightingEnabled = true;
	bool m_virtualShadowMaps = true;

	ScreenSpaceAOMode m_screenSpaceAOMode = ScreenSpaceAOMode::Off;
	bool m_rayTracedSunShadow = false;
	bool m_virtualShadowReceiverTelemetry = false;
	bool m_clusteredLightingEnabled = true;
	bool m_skyboxEnabled = false;
	bool m_stochasticLighting = false;
	DeferredShadingFrame m_frame{};
};
