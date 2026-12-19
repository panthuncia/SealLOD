#pragma once

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <utility>

#include "BuiltinResources.h"
#include "Render/PassBuilders.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Resources/PixelBuffer.h"
#include "Runtime/Settings/SettingsManager.h"
#include "Pipeline/PipelineState/PipelineDescs.h"
#include <BasicRenderer/Pipeline/PipelineDesc.h>
#include "Pipeline/PassSupport/RecordHelpers.h"
#include "Lighting/Shading/RenderPasses/SlabTileClassificationPasses.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "../shaders/PerPassRootConstants/screenSpaceSubsurfaceRootConstants.h"

// The screen-space subsurface pass (OP10.8; Materials_Overhaul_Plan.md §11.7, "As built, OP10.8"): subsurface without hardware
// ray tracing, after deferred or stochastic lighting, where the ray traced pass (RayTracedSubsurfacePass.h) is not in the graph.
// Deferred shading writes each SUBSURFACE pixel's diffuse light per unit albedo and its profile (the split: deferred.hlsl
// DeferredScreenSpaceSubsurface, into `irradiance` and `parameters`); this pass (Shaders/Lighting/screenSpaceSubsurface.hlsl) spreads
// it over the multiple-scattering Burley profile in screen space (Golubev 2018), with Xie et al. 2020's variance-guided tap count
// (8 to 64) and temporal accumulation, and adds the change to the HDR target. One dispatch over the deferred classification's
// subsurface pixel list, the grid without it. The history and moments are two frames each, written by the frame index's parity.
// BR_SS_SUBSURFACE_SAMPLES=N fixes the taps, BR_SS_SUBSURFACE_DENOISE=0 turns the accumulation off, BR_SS_SUBSURFACE_DEBUG=1 shows
// the taps and the history length.
struct ScreenSpaceSubsurfaceResources {
	std::shared_ptr<org::PixelBuffer> irradiance, parameters;
	std::array<std::shared_ptr<org::PixelBuffer>, 2> history, moments;
};

struct ScreenSpaceSubsurfaceFrame {
	uint32_t width = 0u;
	uint32_t height = 0u;
};

struct ScreenSpaceSubsurfaceBindings {
	uint32_t flags = 0u;
	uint32_t samples = 0u;
	bool lists = false;
	org::ResourceBindingToken tileArgs;
	br::CommandSignatureState signature;
	org::DeclaredViewToken pixelList;
	br::PipelineState pipeline;
	org::DeclaredViewToken irradiance, parameters;
	std::array<org::DeclaredViewToken, 2> history{}, moments{};
};

class ScreenSpaceSubsurfacePass
	: public org::TypedRenderGraphPass<ScreenSpaceSubsurfacePass, ScreenSpaceSubsurfaceFrame, ScreenSpaceSubsurfaceBindings> {
public:
	explicit ScreenSpaceSubsurfacePass(std::shared_ptr<ScreenSpaceSubsurfaceResources> resources) : m_resources(std::move(resources)) {}

	static uint32_t Flags() {
		const auto off = [](const char* name) {
			const char* value = std::getenv(name);
			return value && std::strcmp(value, "0") == 0;
		};
		const auto on = [](const char* name) {
			const char* value = std::getenv(name);
			return value && std::strcmp(value, "1") == 0;
		};
		return (off("BR_SS_SUBSURFACE_DENOISE") ? 0u : SS_SUBSURFACE_FLAG_ACCUMULATE) | (on("BR_SS_SUBSURFACE_DEBUG") ? SS_SUBSURFACE_FLAG_DEBUG : 0u);
	}

	static uint32_t Samples() {
		const char* value = std::getenv("BR_SS_SUBSURFACE_SAMPLES");
		return value ? static_cast<uint32_t>(std::clamp(std::atoi(value), 0, 256)) : 0u;
	}

	ScreenSpaceSubsurfaceBindings Declare(org::PassBuilder& builder) {
		ScreenSpaceSubsurfaceBindings bindings{};
		bindings.flags = Flags();
		bindings.samples = Samples();
		builder.ConstantBuffer(Builtin::PerFrameBuffer);
		bindings.irradiance = builder.UnorderedAccess(m_resources->irradiance).View();
		bindings.parameters = builder.UnorderedAccess(m_resources->parameters).View();
		for (size_t i = 0; i < 2; ++i) {
			bindings.history[i] = builder.UnorderedAccess(m_resources->history[i]).View();
			bindings.moments[i] = builder.UnorderedAccess(m_resources->moments[i]).View();
		}
		builder.UnorderedAccess(Builtin::Color::HDRColorTarget);
		builder.ShaderResource(Builtin::Surface::SlabHeader, Builtin::Surface::Motion, Builtin::CameraBuffer);
		builder.ShaderResource(Subresources(Builtin::PrimaryCamera::LinearDepthMap, org::Mip{ 0, 1 }));
		{
			using br::render::slab_tiles::DeferredDispatch;
			bindings.lists = br::render::slab_tiles::ReadDeferredDispatch() != DeferredDispatch::Grid;
			if (bindings.lists) {
				bindings.tileArgs = builder.IndirectArguments(Builtin::SlabTiles::TileArgs);
				bindings.signature = br::render::DeclareCommandSignature(br::render::RawDispatchCommandSignature());
				bindings.pixelList = builder.ShaderResource(Builtin::SlabTiles::PixelList).View();
			}
		}
		bindings.pipeline = br::render::DeclarePipeline(br::render::ComputePipeline(L"Shaders/Lighting/screenSpaceSubsurface.hlsl",
			L"SsSubsurfaceCS", "Lighting.ScreenSpaceSubsurface.PSO"));
		return bindings;
	}

	ScreenSpaceSubsurfaceFrame Prepare(const ScreenSpaceSubsurfaceBindings&, const org::PassPrepareContext& preparation) const {
		ScreenSpaceSubsurfaceFrame frame{};
		if (const auto* update = preparation.preparationData->Get<UpdateContext>()) {
			frame.width = update->renderResolution.x;
			frame.height = update->renderResolution.y;
		}
		return frame;
	}

	static void Record(const ScreenSpaceSubsurfaceBindings& bindings, const ScreenSpaceSubsurfaceFrame& frame, org::PassRecordContext& recording) {
		br::render::MiscConstants constants{};
		constants[SS_SUBSURFACE_IRRADIANCE_UAV] = recording.Index(bindings.irradiance);
		constants[SS_SUBSURFACE_PARAMETERS_UAV] = recording.Index(bindings.parameters);
		constants[SS_SUBSURFACE_HISTORY0_UAV] = recording.Index(bindings.history[0]);
		constants[SS_SUBSURFACE_HISTORY1_UAV] = recording.Index(bindings.history[1]);
		constants[SS_SUBSURFACE_MOMENTS0_UAV] = recording.Index(bindings.moments[0]);
		constants[SS_SUBSURFACE_MOMENTS1_UAV] = recording.Index(bindings.moments[1]);
		constants[SS_SUBSURFACE_FLAGS] = bindings.flags;
		constants[SS_SUBSURFACE_SAMPLES] = bindings.samples;
		if (!bindings.lists) {
			constants[SS_SUBSURFACE_LIST_BASE] = ~0u;
			br::render::DispatchCompute(recording, bindings.pipeline, constants, (frame.width + 7u) / 8u, (frame.height + 7u) / 8u);
			return;
		}
		// The subsurface pixel list (every SUBSURFACE pixel, any class; SlabTileClassificationPasses.h).
		using namespace br::render::slab_tiles;
		const auto grid = TileGrid({ frame.width, frame.height });
		constants[SS_SUBSURFACE_LIST_SRV] = recording.Index(bindings.pixelList);
		constants[SS_SUBSURFACE_LIST_BASE] = 4u * GeneralPixelListBase(std::max(grid.x * grid.y, 1u));
		br::render::DispatchComputeIndirect(recording, bindings.pipeline, constants, bindings.signature, bindings.tileArgs, kSubsurfacePixelsArgsOffset);
	}

private:
	std::shared_ptr<ScreenSpaceSubsurfaceResources> m_resources;
};

// The split's targets (deferred shading writes them; DeferredShadingPass declares them when the graph has this pass) and the pass's
// history, at the render resolution.
inline std::shared_ptr<ScreenSpaceSubsurfaceResources> MakeScreenSpaceSubsurfaceResources() {
	const auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();
	const auto texture = [&](rhi::ContentLifetime lifetime, rhi::Format format, const char* name) {
		org::TextureDescription description;
		description.contentLifetime = lifetime;
		description.channels = 4;
		description.format = format;
		description.hasSRV = description.hasUAV = true;
		description.imageDimensions.emplace_back(resolution.x, resolution.y, 0, 0);
		auto made = org::PixelBuffer::CreateSharedUnmaterialized(description);
		made->SetName(name);
		return made;
	};
	auto resources = std::make_shared<ScreenSpaceSubsurfaceResources>();
	resources->irradiance = texture(rhi::ContentLifetime::Transient, rhi::Format::R16G16B16A16_Float, "SS subsurface irradiance");
	resources->parameters = texture(rhi::ContentLifetime::Transient, rhi::Format::R32G32B32A32_UInt, "SS subsurface profile");
	resources->history[0] = texture(rhi::ContentLifetime::History, rhi::Format::R16G16B16A16_Float, "SS subsurface history A");
	resources->history[1] = texture(rhi::ContentLifetime::History, rhi::Format::R16G16B16A16_Float, "SS subsurface history B");
	resources->moments[0] = texture(rhi::ContentLifetime::History, rhi::Format::R32G32B32A32_Float, "SS subsurface moments A");
	resources->moments[1] = texture(rhi::ContentLifetime::History, rhi::Format::R32G32B32A32_Float, "SS subsurface moments B");
	return resources;
}

inline void BuildScreenSpaceSubsurfacePass(org::RenderGraph* graph, std::shared_ptr<ScreenSpaceSubsurfaceResources> resources) {
	graph->BuildPass<ScreenSpaceSubsurfacePass>("ScreenSpaceSubsurfacePass", std::move(resources));
	graph->SetPassTechnique("ScreenSpaceSubsurfacePass", "Lighting::Screen Space Subsurface");
}
