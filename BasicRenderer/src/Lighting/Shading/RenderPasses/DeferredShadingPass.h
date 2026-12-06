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
#include "BasicRenderer/Extensions/RecordHelpers.h"
#include "BasicRenderer/Extensions/PassRevision.h"
#include "Runtime/Settings/RendererSettingsHelpers.h"
#include "PostProcessing/AmbientOcclusion/AmbientOcclusionSettings.h"
#include "Integrations/VirtualShadows/BrVsmBindings.h"
#include <VSM/VsmReceiver.h>

// The deferred pipeline follows the global PSO flags, so it is chosen per frame.
struct DeferredShadingFrame {
	br::PipelineState pipeline;
	ShadowingMode shadowingMode = ShadowingMode::None;
	bool punctualLights = true;
	ScreenSpaceAOMode screenSpaceAO = ScreenSpaceAOMode::Off;
	bool skybox = false;
	uint32_t groupsX = 0, groupsY = 0;
	bool rayTracedSunShadow = false;
	bool operator==(const DeferredShadingFrame& other) const {
		return pipeline.PeekPayload() == other.pipeline.PeekPayload() && pipeline.GetGeneration() == other.pipeline.GetGeneration()
			&& shadowingMode == other.shadowingMode && punctualLights == other.punctualLights && screenSpaceAO == other.screenSpaceAO
			&& skybox == other.skybox && groupsX == other.groupsX && groupsY == other.groupsY
			&& rayTracedSunShadow == other.rayTracedSunShadow;
	}
};

class DeferredShadingPass : public org::TypedRenderGraphPass<DeferredShadingPass, DeferredShadingFrame> {
public:
	explicit DeferredShadingPass(bool skyboxEnabled = false, bool stochasticLighting = false)
		: m_skyboxEnabled(skyboxEnabled), m_stochasticLighting(stochasticLighting) {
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

	void Declare(org::PassBuilder& builder) {
		builder.ShaderResource(Builtin::CameraBuffer,
			Builtin::Environment::PrefilteredCubemapsGroup,
			Builtin::Light::ActiveLightIndices,
			Builtin::Light::InfoBuffer,
			Builtin::Light::DirectionalLightCascadeBuffer,
			Builtin::Environment::InfoBuffer,
			Builtin::PerMaterialOpenPBRDataBuffer,
			Builtin::Surface::BaseColorOpacity,
			Builtin::Surface::NormalRoughness,
			Builtin::Surface::SpecularAo,
			Builtin::Surface::Emissive,
			Builtin::Surface::Identity,
			Builtin::Surface::Payload0,
			Builtin::Surface::Payload1,
			Builtin::Surface::Records,
			Builtin::Environment::CurrentCubemap,
			Builtin::OpenPBR::FuzzLTC,
			Builtin::OpenPBR::IdealMetalEnergyComplement,
			Builtin::OpenPBR::IdealMetalAverageEnergyComplement,
			Builtin::OpenPBR::OpaqueDielectricAverageEnergyComplement,
			Builtin::Noise::BlueNoise2D);
		builder.ShaderResource(Builtin::OpenPBR::OpaqueDielectricEnergyComplement,
			org::SrvView{static_cast<uint32_t>(org::SRVViewType::Texture2DArrayFull)});
		builder.ShaderResource(Subresources(Builtin::PrimaryCamera::LinearDepthMap, org::Mip{ 0, 1 }));
		builder.UnorderedAccess(Builtin::Color::HDRColorTarget,
				Builtin::DebugVisualization,
				Builtin::Surface::Motion);

			if (m_virtualShadowMaps) {
				// The VSM's receiver reads (vsm.receiver.v1) under the renderer's names; its statistics and receiver history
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
	}

	DeferredShadingFrame Prepare(const org::PassPrepareContext& preparation) {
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
		frame.pipeline = DeferredPipeline(globalFlags, static_cast<uint32_t>(frame.shadowingMode));
		frame.punctualLights = lighting.punctualLightingEnabled;
		// Until the graph is rebuilt for a changed setting, only what was declared is read.
		frame.screenSpaceAO = lighting.screenSpaceAOMode == m_screenSpaceAOMode ? m_screenSpaceAOMode : ScreenSpaceAOMode::Off;
		frame.skybox = m_skyboxEnabled;
		frame.groupsX = (resolution.x + 7u) / 8u; frame.groupsY = (resolution.y + 7u) / 8u;
		frame.rayTracedSunShadow = m_rayTracedSunShadow;
		return frame;
	}

public:
	static void Record(const DeferredShadingFrame& frame, org::PassRecordContext& context) {
		br::render::MiscConstants constants{};
		constants[MiscShadowingMode] = static_cast<uint32_t>(frame.shadowingMode);
		constants[MiscEnablePunctualLights] = frame.punctualLights ? 1u : 0u;
		constants[MiscScreenSpaceAOMode] = static_cast<uint32_t>(frame.screenSpaceAO);
		constants[MiscEnableSkybox] = frame.skybox ? 1u : 0u;
		constants[MiscEnableRayTracedSunShadow] = frame.rayTracedSunShadow ? 1u : 0u;
		br::render::DispatchCompute(context, frame.pipeline, constants, frame.groupsX, frame.groupsY);
	}

private:
	// The variant compiled for the frame's shadowing mode (PSOManager::GetDeferredPSO).
	const br::PipelineState& DeferredPipeline(UINT globalFlags, uint32_t shadowingMode) const {
		auto& manager = PSOManager::GetInstance();
		const auto generation = manager.PipelineCacheGeneration();
		if (m_cachedPipeline && m_cachedPipelineFlags == globalFlags && m_cachedPipelineShadowingMode == shadowingMode &&
			m_cachedPipelineGeneration == generation)
			return *m_cachedPipeline;
		m_cachedPipeline = &manager.GetDeferredPSO(globalFlags, shadowingMode);
		m_cachedPipelineFlags = globalFlags;
		m_cachedPipelineShadowingMode = shadowingMode;
		m_cachedPipelineGeneration = generation;
		return *m_cachedPipeline;
	}
	mutable const br::PipelineState* m_cachedPipeline = nullptr;
	mutable UINT m_cachedPipelineFlags = 0;
	mutable uint32_t m_cachedPipelineShadowingMode = 0;
	mutable uint64_t m_cachedPipelineGeneration = 0;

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
