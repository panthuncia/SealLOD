#pragma once

#include <unordered_map>
#include <functional>
#include <mutex>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Runtime/Device/DeviceManager.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "BasicRenderer/Scene/Scene.h"
#include "Diagnostics/Scene/DebugSceneSnapshotService.h"
#include "Pipeline/PassSupport/RecordHelpers.h"
#include "Pipeline/PipelineState/PipelineDescs.h"

struct DebugSphereFrameData {
    DirectX::XMUINT2 outputResolution{};
    struct Sphere {
        DirectX::XMFLOAT4 bounds{};
        uint32_t perObjectIndex = 0;
    };
    std::vector<Sphere> spheres;
};

struct DebugSphereBindings {
	br::PipelineState pipeline;
	org::DeclaredViewToken cameraBuffer, objectBuffer, target;
};

class DebugSpherePass
	: public org::TypedRenderGraphPass<DebugSpherePass, DebugSphereFrameData, DebugSphereBindings> {
public:
	explicit DebugSpherePass(std::shared_ptr<br::render::DebugSceneSnapshotService> snapshots)
		: m_snapshots(std::move(snapshots)) {
	}
	~DebugSpherePass() {
	}

	DebugSphereBindings Declare(org::PassBuilder& declaration) {
		auto* builder = &declaration;
		builder->IsGeometryPass();
		builder->ConstantBuffer(Builtin::PerFrameBuffer);
		return {br::render::DeclarePipeline(PipelineDesc()), builder->ShaderResource(Builtin::CameraBuffer),
			builder->ShaderResource(Builtin::PerObjectBuffer),
			builder->RenderTarget(org::ResourceIdentifier{Builtin::PresentationColor})};
	}

	void Update(const org::UpdateExecutionContext&) override {
		std::scoped_lock lock(m_spheresMutex);
		m_spheres.clear();
		for (const auto& sphere : m_snapshots->CaptureSpheres())
			m_spheres.push_back({sphere.bounds, sphere.perObjectIndex});
	}

	DebugSphereFrameData Prepare(const DebugSphereBindings&, const org::PassPrepareContext& preparation) const {
		DebugSphereFrameData data{};
		data.outputResolution = preparation.preparationData->Get<UpdateContext>()->outputResolution;
		{
			std::scoped_lock lock(m_spheresMutex);
			data.spheres = m_spheres;
		}
		return data;
	}
	static void Record(const DebugSphereBindings& bindings, const DebugSphereFrameData& data, org::PassRecordContext& recording) {
		if (data.spheres.empty()) return;
		auto& commandList = recording.Commands();

		rhi::PassBeginInfo passInfo{};
		rhi::ColorAttachment colorAttachment{};
		colorAttachment.rtv = recording.View(bindings.target);
		colorAttachment.loadOp = rhi::LoadOp::Load;
		colorAttachment.storeOp = rhi::StoreOp::Store;
		passInfo.colors = { &colorAttachment };
		passInfo.width = data.outputResolution.x;
		passInfo.height = data.outputResolution.y;
		passInfo.debugName = "Debug Bounding Spheres";
		commandList.BeginPass(passInfo);

		commandList.SetPrimitiveTopology(rhi::PrimitiveTopology::TriangleList);
		recording.BindGraphicsPipeline(bindings.pipeline);
		// The UintRootConstants sphere.hlsl reads.
		struct Constants {
			float center[3]; float radius;
			uint32_t perObjectIndex, cameraBufferIndex, objectBufferIndex;
		};
		const uint32_t cameraBufferIndex = recording.Index(bindings.cameraBuffer);
		const uint32_t objectBufferIndex = recording.Index(bindings.objectBuffer);
		for (const auto& sphere : data.spheres) {
			Constants constants{{sphere.bounds.x, sphere.bounds.y, sphere.bounds.z},
				sphere.bounds.w, sphere.perObjectIndex, cameraBufferIndex, objectBufferIndex};
			recording.PushConstants(MiscUintRootSignatureIndex, {reinterpret_cast<const uint32_t*>(&constants), sizeof(constants) / sizeof(uint32_t)});
			commandList.DispatchMesh(1, 1, 1);
		}
		commandList.EndPass();
	}

private:
	std::shared_ptr<br::render::DebugSceneSnapshotService> m_snapshots;

	static br::GraphicsPipelineDesc PipelineDesc() {
		// The standard layout: the shader finds the per-frame buffer through the descriptor indices it carries.
		br::GraphicsPipelineDesc desc;
		desc.name = "Debug.Mesh.Wireframe";
		desc.mesh = {L"shaders/sphere.hlsl", L"MSMain",        L"ms_6_6"};
		desc.pixel = {L"shaders/sphere.hlsl", L"SpherePSMain",  L"ps_6_6"};

		rhi::RasterState rs{};
		rs.fill = rhi::FillMode::Wireframe;
		rs.cull = rhi::CullMode::None;
		rs.frontCCW = true;
		desc.raster = rs;

		rhi::BlendState bs{};
		bs.alphaToCoverage = false;
		bs.independentBlend = false;
		bs.numAttachments = 1;
		bs.attachments[0].enable = false;                     // no blending
		bs.attachments[0].writeMask = rhi::ColorWriteEnable::All;
		desc.blend = bs;

		// No depth test: the scene's depth has the render resolution, and the target the output resolution.
		rhi::DepthStencilState ds{};
		ds.depthEnable = false;
		ds.depthWrite = false;
		ds.depthFunc = rhi::CompareOp::Always;
		desc.depth = ds;

		rhi::RenderTargets rts{};
		rts.count = 1;
		rts.formats[0] = rhi::Format::R8G8B8A8_UNorm;
		desc.renderTargets = rts;
		desc.sample = rhi::SampleDesc{1, 0};
		return desc;
	}

	std::vector<DebugSphereFrameData::Sphere> m_spheres;
	mutable std::mutex m_spheresMutex;
	bool m_wireframe;

};
