#include "BasicRenderer/Extensions/VirtualGeometry/CLodRasterPipelines.h"

#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <tuple>
#include <utility>

#include "BasicRenderer/Pipeline/CLodRasterBucketTraits.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"

namespace br::render {

	namespace {

		using org::modules::PipelineShaderDefine;
		using org::modules::PipelineShaderSource;

		bool ReadTruthyEnvironmentFlag(const char* name) {
			char* value = nullptr;
			size_t valueSize = 0;
			if (_dupenv_s(&value, &valueSize, name) != 0 || value == nullptr) return false;
			const bool result = std::strcmp(value, "1") == 0 || _stricmp(value, "true") == 0 || _stricmp(value, "yes") == 0 ||
				_stricmp(value, "on") == 0;
			std::free(value);
			return result;
		}

		const PipelineShaderSource kRasterMesh{ L"shaders/ClusterLOD/clusterRasterMesh.hlsl", L"ClusterLODBucketMSMain", L"ms_6_6" };

		void Prepend(std::vector<PipelineShaderDefine>& defines, const wchar_t* name) {
			defines.insert(defines.begin(), PipelineShaderDefine{ name, L"1" });
		}

		// AVBOIT's mesh passes: forward transparent geometry, Reyes patches in their own batch.
		void PrependAVBOITDefines(std::vector<PipelineShaderDefine>& defines) {
			Prepend(defines, L"CLOD_AVBOIT_FORWARD_TRANSPARENT");
			Prepend(defines, L"CLOD_AVBOIT_REYES_SEPARATE_BATCH");
		}

		org::modules::ModulePipeline RequestOrDeclare(const org::modules::GraphicsPipelineDesc& desc) {
			auto& service = CLodPipelineService();
			if (auto pipeline = service.RequestPipeline(desc)) return pipeline;
			return service.DeclarePipeline(desc);
		}

		org::modules::ModulePipeline RequestOrDeclare(const org::modules::ComputePipelineDesc& desc) {
			auto& service = CLodPipelineService();
			if (auto pipeline = service.RequestPipeline(desc)) return pipeline;
			return service.DeclarePipeline(desc);
		}

		// Variants by (service, kind, flags, wireframe, single view, host flags). The service is part of the key: a host set later
		// builds its own.
		using VariantKey = std::tuple<const void*, uint32_t, uint32_t, bool, bool, uint32_t>;
		std::mutex g_variantsMutex;
		std::map<VariantKey, org::modules::ModulePipeline> g_variants;

		template<class Make>
		org::modules::ModulePipeline FindOrRequest(const VariantKey& key, Make&& make) {
			{
				std::lock_guard lock(g_variantsMutex);
				if (const auto found = g_variants.find(key); found != g_variants.end()) return found->second;
			}
			// Outside the lock: a request compiles nothing here, but a declaring fallback may.
			auto pipeline = RequestOrDeclare(make());
			if (!pipeline) return {};
			std::lock_guard lock(g_variantsMutex);
			return g_variants.try_emplace(key, std::move(pipeline)).first->second;
		}

	} // namespace

	std::vector<PipelineShaderDefine> CLodRasterShaderDefines(MaterialRasterFlags rasterFlags) {
		std::vector<PipelineShaderDefine> defines;
		// Diagnostic for page addressing bugs: identifies the exact page, segment and group whose addressing diverged. It costs
		// about 20% of hardware raster, so it is opt-in.
		static const bool sourceGroupValidation = ReadTruthyEnvironmentFlag("BASICRENDERER_CLOD_SOURCE_GROUP_VALIDATION");
		if (sourceGroupValidation) defines.push_back({ L"CLOD_ENABLE_SOURCE_GROUP_VALIDATION", L"1" });
		static constexpr const wchar_t* uvCountValues[] = { L"0", L"1", L"2", L"3", L"4", L"5", L"6", L"7", L"8" };
		defines.push_back({ L"CLOD_FORWARD_UV_SET_COUNT", uvCountValues[GetForwardUvSetCount(rasterFlags)] });
		defines.push_back({ L"CLOD_FORWARD_VERTEX_COLOR", HasForwardVertexColor(rasterFlags) ? L"1" : L"0" });
		defines.push_back({ L"CLOD_FORWARD_GLINT", HasForwardGlint(rasterFlags) ? L"1" : L"0" });
		defines.push_back({ L"CLOD_FORWARD_COAT", HasForwardCoat(rasterFlags) ? L"1" : L"0" });
		defines.push_back({ L"CLOD_FORWARD_FUZZ", HasForwardFuzz(rasterFlags) ? L"1" : L"0" });
		defines.push_back({ L"CLOD_FORWARD_METAL", HasForwardMetal(rasterFlags) ? L"1" : L"0" });
		defines.push_back({ L"CLOD_FORWARD_DIFFUSE_ROUGHNESS", HasForwardDiffuseRoughness(rasterFlags) ? L"1" : L"0" });
		defines.push_back({ L"CLOD_FORWARD_EMISSION", HasForwardEmission(rasterFlags) ? L"1" : L"0" });
		// Each in front of the last, so the order is the reverse of this list's.
		if (rasterFlags & MaterialRasterFlags::MaterialRasterFlagsAlphaTest) Prepend(defines, L"PSO_ALPHA_TEST");
		if (rasterFlags & MaterialRasterFlags::MaterialRasterFlagsDoubleSided) Prepend(defines, L"PSO_DOUBLE_SIDED");
		if (rasterFlags & MaterialRasterFlags::MaterialRasterFlagsGeometricDisplacement) Prepend(defines, L"PSO_GEOMETRIC_DISPLACEMENT");
		if (rasterFlags & MaterialRasterFlags::MaterialRasterFlagsSkinned) Prepend(defines, L"PSO_SKINNED");
		return defines;
	}

	org::modules::GraphicsPipelineDesc CLodHardwareRasterPipelineDesc(CLodRasterOutputKind outputKind, MaterialRasterFlags flags,
		bool wireframe, bool singleView, uint32_t hostPipelineFlags) {
		org::modules::GraphicsPipelineDesc desc;
		desc.mesh = kRasterMesh;
		desc.defines = CLodRasterShaderDefines(flags);
		auto& defines = desc.defines;

		rhi::RasterState raster{};
		raster.fill = wireframe ? rhi::FillMode::Wireframe : rhi::FillMode::Solid;
		raster.cull = CLodRasterBucketHasTrait(flags, CLodRasterBucketTraitDoubleSided) ? rhi::CullMode::None : rhi::CullMode::Back;
		raster.frontCCW = true;
		desc.raster = raster;

		switch (outputKind) {
		case CLodRasterOutputKind::VisibilityBuffer:
			if (singleView) defines.push_back({ L"CLOD_RASTER_SINGLE_VIEW", L"1" });
			desc.pixel = PipelineShaderSource{ L"shaders/ClusterLOD/visibilityOutput.hlsl", L"VisibilityBufferPSMain", L"ps_6_6" };
			desc.name = "CLod.Raster";
			break;
		case CLodRasterOutputKind::VirtualShadow:
			defines.push_back({ L"CLOD_RASTER_OUTPUT_VIRTUAL_SHADOW", L"1" });
			defines.push_back({ L"CLOD_VSM_TWO_LAYER_RASTER_VERSION", L"2" });
			desc.pixel = PipelineShaderSource{ L"shaders/ClusterLOD/VirtualShadowOutput.hlsl", L"VirtualShadowBufferPSMain", L"ps_6_6" };
			desc.name = "CLod.VirtualShadowRaster";
			break;
		case CLodRasterOutputKind::DeepVisibility:
			desc.pixel = PipelineShaderSource{ L"shaders/ClusterLOD/DeepVisibilityOutput.hlsl", L"DeepVisibilityBufferPSMain", L"ps_6_6" };
			desc.name = "CLod.DeepVisibilityRaster";
			break;
		case CLodRasterOutputKind::AVBOITOccupancy:
		case CLodRasterOutputKind::AVBOIT:
			PrependAVBOITDefines(defines);
			if (outputKind == CLodRasterOutputKind::AVBOITOccupancy) defines.push_back({ L"CLOD_AVBOIT_VBOIT_OCCUPANCY_ONLY", L"1" });
			defines.push_back({ L"CLOD_AVBOIT_LOW_RES_RASTER", L"1" });
			desc.pixel = PipelineShaderSource{ L"shaders/ClusterLOD/AVBOITCapture.hlsl", L"AVBOITCapturePSMain", L"ps_6_6" };
			desc.name = outputKind == CLodRasterOutputKind::AVBOITOccupancy ? "CLod.AVBOITOccupancy" : "CLod.AVBOITRaster";
			break;
		case CLodRasterOutputKind::AVBOITShading: {
			for (auto& define : CLodHostShadingDefines(hostPipelineFlags)) defines.push_back(std::move(define));
			PrependAVBOITDefines(defines);
			desc.pixel = PipelineShaderSource{ L"shaders/ClusterLOD/AVBOITShade.hlsl", L"AVBOITShadePSMain", L"ps_6_6" };
			desc.name = "CLod.AVBOITShade";
			// Additive into the accumulation, normalization and extinction targets, tested against the opaque depth.
			rhi::BlendState blend{};
			blend.alphaToCoverage = false;
			blend.independentBlend = false;
			for (auto& attachment : blend.attachments) {
				attachment.enable = true;
				attachment.srcColor = rhi::BlendFactor::One;
				attachment.dstColor = rhi::BlendFactor::One;
				attachment.colorOp = rhi::BlendOp::Add;
				attachment.srcAlpha = rhi::BlendFactor::One;
				attachment.dstAlpha = rhi::BlendFactor::One;
				attachment.alphaOp = rhi::BlendOp::Add;
				attachment.writeMask = rhi::ColorWriteEnable::All;
			}
			desc.blend = blend;
			rhi::DepthStencilState depth{};
			depth.depthEnable = true;
			depth.depthWrite = false;
			depth.depthFunc = rhi::CompareOp::LessEqual;
			desc.depth = depth;
			rhi::RenderTargets targets{};
			targets.count = 3;
			for (uint32_t i = 0; i < 3; ++i) targets.formats[i] = rhi::Format::R16G16B16A16_Float;
			desc.renderTargets = targets;
			desc.depthFormat = rhi::Format::D32_Float;
			desc.sample = rhi::SampleDesc{ 1, 0 };
			break;
		}
		}
		return desc;
	}

	org::modules::ComputePipelineDesc CLodSoftwareRasterPipelineDesc(MaterialRasterFlags flags, CLodRasterOutputKind outputKind) {
		auto defines = CLodRasterShaderDefines(flags);
		// The raster-bucket arguments pass is given the same count (RasterBucketCompactAndArgsPass).
		const uint32_t clustersPerGroup = CLodSoftwareRasterClustersPerGroup(outputKind);
		static_assert(CLodSoftwareRasterClustersPerGroup(CLodRasterOutputKind::VirtualShadow) == 4u &&
			CLodSoftwareRasterClustersPerGroup(CLodRasterOutputKind::VisibilityBuffer) == 8u, "update the define strings below");
		defines.push_back({ L"SW_RASTER_CLUSTERS_PER_GROUP", clustersPerGroup == 4u ? L"4" : L"8" });
		if (outputKind == CLodRasterOutputKind::VirtualShadow) {
			defines.push_back({ L"CLOD_SW_RASTER_OUTPUT_VIRTUAL_SHADOW", L"1" });
			defines.push_back({ L"CLOD_VSM_TWO_LAYER_RASTER_VERSION", L"2" });
		}
		org::modules::ComputePipelineDesc desc;
		desc.shader = PipelineShaderSource{ L"Shaders/ClusterLOD/softwareRaster.hlsl", L"SWRasterIndirectCSMain", L"cs_6_6" };
		desc.name = "CLod_SoftwareRasterIndirectPSO";
		desc.defines = std::move(defines);
		return desc;
	}

	org::modules::ComputePipelineDesc CLodDeepVisibilityResolvePipelineDesc(uint32_t hostPipelineFlags) {
		return org::modules::ComputePipeline(L"shaders/ClusterLOD/DeepVisibilityResolve.hlsl", L"CLodDeepVisibilityResolveCS",
			"CLod.DeepVisibilityResolve.PSO", CLodHostShadingDefines(hostPipelineFlags));
	}

	org::modules::ModulePipeline CLodRequestHardwareRasterPipeline(CLodRasterOutputKind outputKind, MaterialRasterFlags flags,
		bool wireframe, bool singleView, uint32_t hostPipelineFlags) {
		// Normalized as the description reads them, so equal descriptions share an entry.
		if (outputKind != CLodRasterOutputKind::VisibilityBuffer) singleView = false;
		if (outputKind != CLodRasterOutputKind::AVBOITShading) hostPipelineFlags = 0;
		const VariantKey key{ &CLodPipelineService(), static_cast<uint32_t>(outputKind), static_cast<uint32_t>(flags), wireframe,
			singleView, hostPipelineFlags };
		return FindOrRequest(key, [&] {
			return CLodHardwareRasterPipelineDesc(outputKind, flags, wireframe, singleView, hostPipelineFlags);
		});
	}

	org::modules::ModulePipeline CLodRequestSoftwareRasterPipeline(MaterialRasterFlags flags, CLodRasterOutputKind outputKind) {
		// Software raster has two variants per bucket: the virtual shadow map's and everything else's.
		if (outputKind != CLodRasterOutputKind::VirtualShadow) outputKind = CLodRasterOutputKind::VisibilityBuffer;
		const VariantKey key{ &CLodPipelineService(), 0x100u | static_cast<uint32_t>(outputKind), static_cast<uint32_t>(flags), false,
			false, 0u };
		return FindOrRequest(key, [&] { return CLodSoftwareRasterPipelineDesc(flags, outputKind); });
	}

} // namespace br::render
