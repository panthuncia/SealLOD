#pragma once

#include <CORTAO/Cortao.h>
#include <functional>
#include <chrono>
#include <atomic>
#include <spdlog/spdlog.h>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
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
#include <VSM/VsmReceiver.h>
#include <Materials/ClosureLighting.h>
#include <Materials/Materials.h>

// The deferred pipeline follows the global PSO flags, so it is chosen per frame.
// Slab dispatch classification (P4.2): the argument buffer and signature when it is on.
struct DeferredShadingBindings {
	br::render::slab_tiles::DeferredDispatch dispatch = br::render::slab_tiles::DeferredDispatch::Grid;
	org::ResourceBindingToken tileArgs;
	br::CommandSignatureState signature;
};

struct DeferredShadingFrame {
	br::PipelineState pipeline;
	// Classified dispatch: `pipeline` shades the complex tiles (tiles mode) or the small pixel list (pixels modes); these the
	// simple class and the general pixel list (lighting classes, storage layout 7).
	br::PipelineState simplePipeline;
	br::PipelineState generalPipeline;
	br::PipelineState general4Pipeline; // the general class's 4-closure pixels (compiled programs; Materials_Program_Bins.md)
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
			&& general4Pipeline.GetGeneration() == other.general4Pipeline.GetGeneration() && tileCount == other.tileCount
			&& shadowingMode == other.shadowingMode && punctualLights == other.punctualLights && screenSpaceAO == other.screenSpaceAO
			&& skybox == other.skybox && groupsX == other.groupsX && groupsY == other.groupsY
			&& rayTracedSunShadow == other.rayTracedSunShadow;
	}
};

class DeferredShadingPass : public org::TypedRenderGraphPass<DeferredShadingPass, DeferredShadingFrame, DeferredShadingBindings> {
public:
	explicit DeferredShadingPass(bool skyboxEnabled = false, bool stochasticLighting = false,
		br::render::slab_tiles::DeferredDispatch dispatch = br::render::slab_tiles::DeferredDispatch::Grid)
		: m_skyboxEnabled(skyboxEnabled), m_stochasticLighting(stochasticLighting), m_dispatch(dispatch) {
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
		// Receiver counters go to Vsm::Stats, and the flicker telemetry to Vsm::ReceiverHistory, which the atlas makes with frame
		// telemetry on; both exist only with the virtual shadow map.
		m_virtualShadowReceiverTelemetry = m_virtualShadowMaps &&
			!br::runtime::renderer_settings::CLodVirtualShadowFrameTelemetryPath().empty();
	}

	DeferredShadingBindings Declare(org::PassBuilder& builder) {
		DeferredShadingBindings bindings;
		bindings.dispatch = m_dispatch;
		if (m_dispatch != br::render::slab_tiles::DeferredDispatch::Grid) {
			bindings.tileArgs = builder.IndirectArguments(::materials::res::Slab::TileArgs);
			bindings.signature = br::render::DeclareCommandSignature(br::render::RawDispatchCommandSignature());
			builder.ShaderResource(::materials::res::Slab::TileList, ::materials::res::Slab::PixelList);
		}
		builder.ShaderResource(Builtin::CameraBuffer,
			Builtin::Environment::PrefilteredCubemapsGroup,
			Builtin::Light::ActiveLightIndices,
			Builtin::Light::InfoBuffer,
			Builtin::Light::DirectionalLightCascadeBuffer,
			Builtin::Environment::InfoBuffer,
			Builtin::Environment::IrradianceSHBuffer,
			Builtin::PerMaterialOpenPBRDataBuffer,
			Builtin::Environment::CurrentCubemap,
			Builtin::Noise::BlueNoise2D);
		// The stored surface (header, record offset, pool) and the closure tables (FormSurfaceLoad).
		::materials::DeclareClosureLighting(builder, {});
		builder.ShaderResource(Subresources(Builtin::PrimaryCamera::LinearDepthMap, org::Mip{ 0, 1 }));
		builder.UnorderedAccess(Builtin::Color::HDRColorTarget,
				Builtin::DebugVisualization,
				Builtin::Surface::Motion);

			if (m_virtualShadowMaps) {
				// The VSM's receiver reads (vsm.receiver) under the renderer's names; its statistics and receiver history
				// with the telemetry.
				vsm::DeclareReceiverReads(builder, { .telemetry = m_virtualShadowReceiverTelemetry, .bindings = &br::render::BrVsmBindings() });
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
			builder.ShaderResource(cortao::res::OutputAO);
		}

		builder.ConstantBuffer(Builtin::PerFrameBuffer);
		builder.PreferQueue(org::QueueKind::Compute);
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
			}
			br::render::AppendPipelineRevision(out, m_frame.general4Pipeline);
		}
	}

	DeferredShadingFrame Prepare(const DeferredShadingBindings&, const org::PassPrepareContext& preparation) {
		const auto* update = preparation.preparationData->Get<UpdateContext>();
		const auto* render = preparation.preparationData->Get<RenderContext>();
		if (!update && !render) throw std::logic_error("DeferredShadingPass requires frame context");
		return m_frame;
	}

private:
	DeferredShadingFrame MakeFrame(const UpdateContext* update, const RenderContext* render) const {
		const auto globalFlags = update ? update->globalPSOFlags : render->globalPSOFlags;
		const auto resolution = update ? update->renderResolution : render->renderResolution;
		const auto& lighting = update ? update->lighting : render->lighting;
		DeferredShadingFrame frame{};
		// The shadow map's resources are declared only when it was on at graph build, and stochastic lighting's only when its
		// passes were built.
		if (lighting.shadowingMode == ShadowingMode::StochasticRayTraced && m_stochasticLighting) {
			frame.shadowingMode = ShadowingMode::StochasticRayTraced;
		} else if (lighting.shadowingMode != ShadowingMode::None && m_virtualShadowMaps) {
			frame.shadowingMode = ShadowingMode::VirtualShadowMaps;
		} else {
			frame.shadowingMode = ShadowingMode::None;
		}
		using br::render::slab_tiles::DeferredDispatch;
		// Variants (PSOManager::CreateDeferredPSO): 0 grid, 1 tile list, 2 tile list simple, 3 pixel list small, 4 grid simple,
		// 5 pixel list general, 6 pixel list general4.
		const uint32_t variant = m_dispatch == DeferredDispatch::Tiles ? 1u : m_dispatch == DeferredDispatch::Grid ? 0u : 3u;
		frame.pipeline = DeferredPipeline(globalFlags, static_cast<uint32_t>(frame.shadowingMode), variant);
		if (m_dispatch != DeferredDispatch::Grid) {
			frame.simplePipeline = DeferredPipeline(globalFlags, static_cast<uint32_t>(frame.shadowingMode),
				m_dispatch == DeferredDispatch::PixelsGrid ? 4u : 2u);
		}
		if (m_dispatch == DeferredDispatch::Pixels || m_dispatch == DeferredDispatch::PixelsGrid) {
			frame.generalPipeline = DeferredPipeline(globalFlags, static_cast<uint32_t>(frame.shadowingMode), 5u);
		}
		// Every classified mode lists the 4-closure pixels (the tiles mode too, OP5 stage 3g).
		if (m_dispatch != DeferredDispatch::Grid) {
			frame.general4Pipeline = DeferredPipeline(globalFlags, static_cast<uint32_t>(frame.shadowingMode), 6u);
		}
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
		using namespace br::render::slab_tiles;
		if (bindings.dispatch == DeferredDispatch::Grid) {
			br::render::DispatchCompute(context, frame.pipeline, constants, frame.groupsX, frame.groupsY);
			return;
		}
		// The complex classes first (the longer groups start earliest): the general4 and general pixels, then the small ones (or
		// the complex tiles); then the simple class. The tiles mode lists the general4 pixels too (OP5 stage 3g).
		constants[MiscDeferredTileListBase] = 2u * GeneralPixelListBase(frame.tileCount);
		br::render::DispatchComputeIndirect(context, frame.general4Pipeline, constants, bindings.signature, bindings.tileArgs,
			kGeneral4PixelsArgsOffset);
		if (bindings.dispatch != DeferredDispatch::Tiles) {
			constants[MiscDeferredTileListBase] = GeneralPixelListBase(frame.tileCount);
			br::render::DispatchComputeIndirect(context, frame.generalPipeline, constants, bindings.signature, bindings.tileArgs,
				kGeneralPixelsArgsOffset);
		}
		constants[MiscDeferredTileListBase] = 0u;
		br::render::DispatchComputeIndirect(context, frame.pipeline, constants, bindings.signature, bindings.tileArgs,
			bindings.dispatch == DeferredDispatch::Tiles ? kComplexTilesArgsOffset : kSmallPixelsArgsOffset);
		if (bindings.dispatch == DeferredDispatch::PixelsGrid) {
			br::render::DispatchCompute(context, frame.simplePipeline, constants, frame.groupsX, frame.groupsY);
			return;
		}
		constants[MiscDeferredTileListBase] = frame.tileCount;
		br::render::DispatchComputeIndirect(context, frame.simplePipeline, constants, bindings.signature, bindings.tileArgs,
			kSimpleTilesArgsOffset);
	}

private:
	// The variant compiled for the frame's shadowing mode (PSOManager::GetDeferredPSO).
	const br::PipelineState& DeferredPipeline(UINT globalFlags, uint32_t shadowingMode, uint32_t variant) const {
		auto& manager = PSOManager::GetInstance();
		const auto generation = manager.PipelineCacheGeneration();
		CachedPipeline& cached = m_cachedPipelines[std::min<uint32_t>(variant, 6u)];
		if (cached.pipeline && cached.flags == globalFlags && cached.shadowingMode == shadowingMode && cached.generation == generation)
			return *cached.pipeline;
		cached.pipeline = &manager.GetDeferredPSO(globalFlags, shadowingMode, variant);
		cached.flags = globalFlags;
		cached.shadowingMode = shadowingMode;
		cached.generation = generation;
		return *cached.pipeline;
	}
	struct CachedPipeline {
		const br::PipelineState* pipeline = nullptr;
		UINT flags = 0;
		uint32_t shadowingMode = 0;
		uint64_t generation = 0;
	};
	mutable CachedPipeline m_cachedPipelines[7];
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
