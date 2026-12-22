#pragma once

#include <memory>
#include <mutex>

#include "BuiltinResources.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Render/PassBuilders.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Resources/PixelBuffer.h"
#include "Runtime/GraphIntegration/Resolvers/ResourceGroupResolver.h"
#include "Pipeline/PipelineState/PipelineDescs.h"
#include <BasicRenderer/Pipeline/PipelineDesc.h>
#include "Pipeline/PassSupport/RecordHelpers.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include <ORGClusterLOD/Runtime/CLodRayTracing.h>
#include <ORGClusterLOD/RootConstants/clodRayTracingSetupRootConstants.h>

// Sun shadows by ray, against CLod's ray tracing scene. Trace writes a working texture, filter writes the mask the deferred
// pass reads (Builtin::RayTracing::SunShadow).
struct RayTracedShadowFrame {
	std::shared_ptr<org::clod::ICLodRayTracingScene> system;
	uint32_t width = 0u;
	uint32_t height = 0u;
	uint32_t frame = 0u;
};

struct RayTracedShadowBindings {
	br::PipelineState pipeline;
	org::DeclaredViewToken output, input;
	bool filter = false;
};

class RayTracedShadowPass
	: public org::TypedRenderGraphPass<RayTracedShadowPass, RayTracedShadowFrame, RayTracedShadowBindings> {
public:
	RayTracedShadowPass(std::shared_ptr<org::clod::ICLodRayTracingScene> system, std::shared_ptr<org::ResourceGroup> slabs,
		std::shared_ptr<org::PixelBuffer> working, bool filter)
		: m_system(std::move(system)), m_slabs(std::move(slabs)), m_working(std::move(working)), m_filter(filter) {
	}

	RayTracedShadowBindings Declare(org::PassBuilder& builder) {
		RayTracedShadowBindings bindings{};
		// Ray queries against clusters need shader model 6.10.
		br::ComputePipelineDesc desc = br::render::CLodRtComputePipeline(L"Shaders/Lighting/rayTracedShadows.hlsl",
			m_filter ? L"CLodRtShadowFilterCS" : L"CLodRtShadowTraceCS",
			m_filter ? "CLod.RayTracing.ShadowFilter.PSO" : "CLod.RayTracing.ShadowTrace.PSO");
		bindings.pipeline = br::render::DeclarePipeline(std::move(desc));
		bindings.filter = m_filter;
		builder.ShaderResource(Builtin::PrimaryCamera::VisibilityTexture, Builtin::CameraBuffer);
		builder.ConstantBuffer(Builtin::PerFrameBuffer);
		if (m_filter) {
			bindings.input = builder.ShaderResource(m_working).View();
			bindings.output = builder.UnorderedAccess(Builtin::RayTracing::SunShadow).View();
		}
		else {
			bindings.output = builder.UnorderedAccess(m_working).View();
			org::clod::DeclareCLodRayTracing(builder);
			if (m_slabs) builder.ShaderResource(ResourceGroupResolver(m_slabs));
			builder.ConstantBuffer(br::render::kBrCLodFrameResource); // CLod::Frame (clodFetch reads it)
			builder.ShaderResource(Builtin::Surface::NormalRoughness, Builtin::Surface::SlabHeader, Builtin::Light::InfoBuffer, Builtin::Light::ActiveLightIndices,
				Builtin::PerMeshBuffer, Builtin::CLod::AssemblyMaterialBases, Builtin::PerMaterialDataBuffer, kPerMaterialCoverageBuffer,
				Builtin::PerMeshInstanceBuffer, Builtin::InstanceDrawRecordBuffer, Builtin::PerInstanceTransformBuffer, Builtin::PerObjectBuffer,
				Builtin::CLod::MeshMetadata, Builtin::CLod::Groups,
				Builtin::CLod::AssemblyTransforms, Builtin::CLod::AssemblyBoneRemaps, Builtin::CLod::AssemblyBoneRemapIndices,
				Builtin::SkeletonResources::SkinningInstanceInfo, Builtin::Material::TextureStreamingMetadataBuffer);
		}
		return bindings;
	}

	RayTracedShadowFrame Prepare(const RayTracedShadowBindings&, const org::PassPrepareContext& preparation) const {
		RayTracedShadowFrame frame{ m_system };
		if (const auto* update = preparation.preparationData->Get<UpdateContext>()) {
			frame.width = update->renderResolution.x;
			frame.height = update->renderResolution.y;
			frame.frame = static_cast<uint32_t>(update->frameIndex);
		}
		return frame;
	}

	static void Record(const RayTracedShadowBindings& bindings, const RayTracedShadowFrame& frame, org::PassRecordContext& recording) {
		std::scoped_lock lock(frame.system->FrameOperationMutex());
		br::render::MiscConstants constants{};
		constants[CLOD_RT_SEC_TLAS_SRV] = frame.system->GetTlasSrv();
		constants[CLOD_RT_SEC_CLAS_INFO_SRV] = frame.system->GetClasInfoSrv();
		constants[CLOD_RT_SEC_INSTANCE_ROWS_SRV] = frame.system->GetInstanceRowsSrv();
		constants[CLOD_RT_SEC_OUTPUT_UAV] = recording.Index(bindings.output);
		constants[CLOD_RT_SEC_FRAME] = frame.frame;
		if (bindings.filter) constants[CLOD_RT_SEC_INPUT_SRV] = recording.Index(bindings.input);
		recording.BindComputePipeline(bindings.pipeline);
		br::render::PushMiscConstants(recording, constants);
		recording.Commands().Dispatch((frame.width + 7u) / 8u, (frame.height + 7u) / 8u, 1u);
	}

private:
	std::shared_ptr<org::clod::ICLodRayTracingScene> m_system;
	std::shared_ptr<org::ResourceGroup> m_slabs;
	std::shared_ptr<org::PixelBuffer> m_working;
	bool m_filter = false;
};
