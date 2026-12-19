#pragma once

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <utility>

#include "BuiltinResources.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Integrations/Materials/BrSurfaceNames.h"
#include "Render/PassBuilders.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"
#include "Runtime/GraphIntegration/Resolvers/ResourceGroupResolver.h"
#include "Runtime/Settings/SettingsManager.h"
#include "Pipeline/PipelineState/PipelineDescs.h"
#include <BasicRenderer/Pipeline/PipelineDesc.h>
#include "Pipeline/PassSupport/RecordHelpers.h"
#include "Lighting/Shading/RenderPasses/SlabTileClassificationPasses.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include <CLod/Runtime/CLodRayTracing.h>
#include <CLod/RootConstants/clodRayTracingSetupRootConstants.h>
#include <Materials/ClosureLighting.h>
#include "../shaders/PerPassRootConstants/rayTracedSubsurfaceRootConstants.h"

// The ray traced subsurface pass (OP10.7; Materials_Overhaul_Plan.md §11.7, "As built, OP10.7"), after deferred or stochastic
// lighting, in two dispatches (Shaders/Lighting/rayTracedSubsurface.hlsl, rayTracedSubsurfaceResolve.hlsl):
//   - Trace: per pixel whose header has a SUBSURFACE extension, the hybrid estimator (slabSubsurfaceHybrid.hlsli) from the
//     visibility buffer's surface, ReSTIR on the refraction direction, written demodulated with its modulation;
//   - Resolve: a 3x3 joint-bilateral mean and temporal accumulation of the demodulated estimate, multiplied back and added to the
//     HDR target.
// While the graph has these passes, lighting leaves the extension's local fallback out of the diffuse (PerFrameCB::
// subsurfaceRayTraced, formSurface.hlsli FormSurfaceFoldSubsurface). The reservoirs and the history are two frames each, written
// by the frame index's parity. BR_RT_SUBSURFACE_REUSE=0 turns the reuse off, BR_RT_SUBSURFACE_DENOISE=0 the accumulation.
struct RayTracedSubsurfaceResources {
	std::shared_ptr<org::PixelBuffer> signal, modulation;
	std::array<std::shared_ptr<org::Buffer>, 2> reservoirs;
	std::array<std::shared_ptr<org::PixelBuffer>, 2> history;
};

struct RayTracedSubsurfaceFrame {
	std::shared_ptr<clod::ICLodRayTracingScene> system;
	uint32_t width = 0u;
	uint32_t height = 0u;
};

struct RayTracedSubsurfaceBindings {
	bool resolve = false;
	uint32_t flags = 0u;
	// The deferred classification's pixel lists (pixels modes): the passes dispatch over the complex lists only, so content
	// without subsurface (or without complex pixels) costs nearly nothing; otherwise the grid.
	bool lists = false;
	org::ResourceBindingToken tileArgs;
	br::CommandSignatureState signature;
	org::DeclaredViewToken pixelList;
	br::PipelineState pipeline;
	org::DeclaredViewToken signal, modulation;
	std::array<org::DeclaredViewToken, 2> reservoirs{}, history{};
};

class RayTracedSubsurfacePass
	: public org::TypedRenderGraphPass<RayTracedSubsurfacePass, RayTracedSubsurfaceFrame, RayTracedSubsurfaceBindings> {
public:
	RayTracedSubsurfacePass(std::shared_ptr<clod::ICLodRayTracingScene> system, std::shared_ptr<org::ResourceGroup> slabs,
		std::shared_ptr<RayTracedSubsurfaceResources> resources, bool resolve)
		: m_system(std::move(system)), m_slabs(std::move(slabs)), m_resources(std::move(resources)), m_resolve(resolve) {
	}

	static uint32_t Flags() {
		const auto off = [](const char* name) {
			const char* value = std::getenv(name);
			return value && std::strcmp(value, "0") == 0;
		};
		const auto on = [](const char* name) {
			const char* value = std::getenv(name);
			return value && std::strcmp(value, "1") == 0;
		};
		return (off("BR_RT_SUBSURFACE_REUSE") ? 0u : RT_SUBSURFACE_FLAG_REUSE) | (off("BR_RT_SUBSURFACE_DENOISE") ? 0u : RT_SUBSURFACE_FLAG_ACCUMULATE)
			| (on("BR_RT_SUBSURFACE_DEBUG") ? RT_SUBSURFACE_FLAG_DEBUG : 0u);
	}

	RayTracedSubsurfaceBindings Declare(org::PassBuilder& builder) {
		RayTracedSubsurfaceBindings bindings{};
		bindings.resolve = m_resolve;
		bindings.flags = Flags();
		builder.ConstantBuffer(Builtin::PerFrameBuffer);
		bindings.signal = builder.UnorderedAccess(m_resources->signal).View();
		bindings.modulation = builder.UnorderedAccess(m_resources->modulation).View();
		for (size_t i = 0; i < 2; ++i) {
			bindings.reservoirs[i] = builder.UnorderedAccess(m_resources->reservoirs[i]).View();
		}
		builder.ShaderResource(Builtin::Surface::Motion);
		{
			using br::render::slab_tiles::DeferredDispatch;
			const auto dispatch = br::render::slab_tiles::ReadDeferredDispatch();
			bindings.lists = dispatch == DeferredDispatch::Pixels || dispatch == DeferredDispatch::PixelsGrid;
			if (bindings.lists) {
				bindings.tileArgs = builder.IndirectArguments(Builtin::SlabTiles::TileArgs);
				bindings.signature = br::render::DeclareCommandSignature(br::render::RawDispatchCommandSignature());
				bindings.pixelList = builder.ShaderResource(Builtin::SlabTiles::PixelList).View();
			}
		}
		if (m_resolve) {
			for (size_t i = 0; i < 2; ++i) {
				bindings.history[i] = builder.UnorderedAccess(m_resources->history[i]).View();
			}
			builder.UnorderedAccess(Builtin::Color::HDRColorTarget);
			builder.ShaderResource(Builtin::Surface::SlabHeader);
			bindings.pipeline = br::render::DeclarePipeline(br::render::ComputePipeline(L"Shaders/Lighting/rayTracedSubsurfaceResolve.hlsl",
				L"RtSubsurfaceResolveCS", "RayTracing.SubsurfaceResolve.PSO"));
			return bindings;
		}
		// The surface (FormSurfaceLoad) and the closure tables; the lights and the environment the exits sample; CLod's scene for the
		// ray queries and the exits' triangles.
		::materials::DeclareClosureLighting(builder, { .naming = br::render::BrSurfaceHostNaming() });
		builder.ShaderResource(Builtin::PrimaryCamera::VisibilityTexture, Builtin::CameraBuffer, Builtin::Light::InfoBuffer,
			Builtin::Light::ActiveLightIndices, Builtin::Environment::InfoBuffer, Builtin::Environment::IrradianceSHBuffer,
			Builtin::PerMeshBuffer, Builtin::CLod::AssemblyMaterialBases, Builtin::PerMaterialDataBuffer, kPerMaterialCoverageBuffer,
			Builtin::PerMeshInstanceBuffer, Builtin::InstanceDrawRecordBuffer, Builtin::PerInstanceTransformBuffer, Builtin::PerObjectBuffer,
			Builtin::CLod::MeshMetadata, Builtin::CLod::Groups, Builtin::CLod::GroupChunks, Builtin::CLod::GroupPageMap,
			Builtin::CLod::AssemblyTransforms, Builtin::CLod::AssemblyBoneRemaps, Builtin::CLod::AssemblyBoneRemapIndices,
			Builtin::SkeletonResources::SkinningInstanceInfo, Builtin::Material::TextureStreamingMetadataBuffer);
		builder.ConstantBuffer(br::render::kBrCLodFrameResource); // CLod::Frame (clodFetch reads it)
		clod::DeclareCLodRayTracing(builder);
		if (m_slabs) builder.ShaderResource(ResourceGroupResolver(m_slabs));
		bindings.pipeline = br::render::DeclarePipeline(br::render::CLodRtComputePipeline(L"Shaders/Lighting/rayTracedSubsurface.hlsl",
			L"RtSubsurfaceTraceCS", "CLod.RayTracing.SubsurfaceTrace.PSO"));
		return bindings;
	}

	RayTracedSubsurfaceFrame Prepare(const RayTracedSubsurfaceBindings&, const org::PassPrepareContext& preparation) const {
		RayTracedSubsurfaceFrame frame{ m_system };
		if (const auto* update = preparation.preparationData->Get<UpdateContext>()) {
			frame.width = update->renderResolution.x;
			frame.height = update->renderResolution.y;
		}
		return frame;
	}

	static void Record(const RayTracedSubsurfaceBindings& bindings, const RayTracedSubsurfaceFrame& frame, org::PassRecordContext& recording) {
		br::render::MiscConstants constants{};
		constants[RT_SUBSURFACE_SIGNAL_UAV] = recording.Index(bindings.signal);
		constants[RT_SUBSURFACE_MODULATION_UAV] = recording.Index(bindings.modulation);
		constants[RT_SUBSURFACE_RESERVOIR0_UAV] = recording.Index(bindings.reservoirs[0]);
		constants[RT_SUBSURFACE_RESERVOIR1_UAV] = recording.Index(bindings.reservoirs[1]);
		constants[RT_SUBSURFACE_FLAGS] = bindings.flags;
		if (bindings.resolve) {
			constants[RT_SUBSURFACE_HISTORY0_UAV] = recording.Index(bindings.history[0]);
			constants[RT_SUBSURFACE_HISTORY1_UAV] = recording.Index(bindings.history[1]);
		}
		else if (frame.system) {
			std::scoped_lock lock(frame.system->FrameOperationMutex());
			if (frame.system->HasTlas()) {
				constants[CLOD_RT_SEC_TLAS_SRV] = frame.system->GetTlasSrv();
				constants[CLOD_RT_SEC_CLAS_INFO_SRV] = frame.system->GetClasInfoSrv();
				constants[CLOD_RT_SEC_INSTANCE_ROWS_SRV] = frame.system->GetInstanceRowsSrv();
				constants[RT_SUBSURFACE_TRACED] = 1u;
			}
		}
		if (!bindings.lists) {
			constants[RT_SUBSURFACE_LIST_BASE] = ~0u;
			br::render::DispatchCompute(recording, bindings.pipeline, constants, (frame.width + 7u) / 8u, (frame.height + 7u) / 8u);
			return;
		}
		// The small, general, general4 and single pixel lists (SlabTileClassificationPasses.h, GeneralPixelListBase).
		using namespace br::render::slab_tiles;
		const auto grid = TileGrid({ frame.width, frame.height });
		const uint32_t base = GeneralPixelListBase(std::max(grid.x * grid.y, 1u));
		constants[RT_SUBSURFACE_LIST_SRV] = recording.Index(bindings.pixelList);
		const std::array<std::pair<uint64_t, uint32_t>, 4> listed{ { { kSmallPixelsArgsOffset, 0u }, { kGeneralPixelsArgsOffset, base },
			{ kGeneral4PixelsArgsOffset, 2u * base }, { kSinglePixelsArgsOffset, 3u * base } } };
		for (const auto& [offset, first] : listed) {
			constants[RT_SUBSURFACE_LIST_BASE] = first;
			br::render::DispatchComputeIndirect(recording, bindings.pipeline, constants, bindings.signature, bindings.tileArgs, offset);
		}
	}

private:
	std::shared_ptr<clod::ICLodRayTracingScene> m_system;
	std::shared_ptr<org::ResourceGroup> m_slabs;
	std::shared_ptr<RayTracedSubsurfaceResources> m_resources;
	bool m_resolve = false;
};

inline void BuildRayTracedSubsurfacePasses(org::RenderGraph* graph, std::shared_ptr<clod::ICLodRayTracingScene> system,
	std::shared_ptr<org::ResourceGroup> slabs) {
	const auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();
	const auto texture = [&](rhi::ContentLifetime lifetime, const char* name) {
		org::TextureDescription description;
		description.contentLifetime = lifetime;
		description.channels = 4;
		description.format = rhi::Format::R16G16B16A16_Float;
		description.hasSRV = description.hasUAV = true;
		description.imageDimensions.emplace_back(resolution.x, resolution.y, 0, 0);
		auto made = org::PixelBuffer::CreateSharedUnmaterialized(description);
		made->SetName(name);
		return made;
	};
	auto resources = std::make_shared<RayTracedSubsurfaceResources>();
	resources->signal = texture(rhi::ContentLifetime::Transient, "RT subsurface signal");
	resources->modulation = texture(rhi::ContentLifetime::Transient, "RT subsurface modulation");
	resources->history[0] = texture(rhi::ContentLifetime::History, "RT subsurface history A");
	resources->history[1] = texture(rhi::ContentLifetime::History, "RT subsurface history B");
	for (size_t i = 0; i < 2; ++i) {
		auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(rhi::ContentLifetime::History,
			static_cast<uint32_t>(uint64_t(resolution.x) * resolution.y), 16u, true, false, false, rhi::HeapType::DeviceLocal);
		buffer->Materialize();
		buffer->SetName(i == 0 ? "RT subsurface reservoirs A" : "RT subsurface reservoirs B");
		resources->reservoirs[i] = std::move(buffer);
	}
	graph->BuildPass<RayTracedSubsurfacePass>("RayTracedSubsurfaceTracePass", system, slabs, resources, false);
	graph->SetPassTechnique("RayTracedSubsurfaceTracePass", "Lighting::Ray Traced Subsurface");
	graph->BuildPass<RayTracedSubsurfacePass>("RayTracedSubsurfaceResolvePass", system, slabs, resources, true);
	graph->SetPassTechnique("RayTracedSubsurfaceResolvePass", "Lighting::Ray Traced Subsurface");
}
