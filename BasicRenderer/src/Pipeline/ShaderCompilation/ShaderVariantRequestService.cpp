#include "BasicRenderer/Pipeline/ShaderVariantRequestService.h"

#include <unordered_set>

#include "Pipeline/PipelineState/PSOManager.h"
#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodRasterPipelines.h"

namespace {

struct ShaderVariantRequestHash {
	std::size_t operator()(const ShaderVariantRequest& request) const noexcept
	{
		std::size_t seed = 0;
		auto combine = [&](std::uint64_t value) {
			seed ^= static_cast<std::size_t>(value) + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2);
		};

		combine(static_cast<std::uint8_t>(request.kind));
		combine(request.materialBinKey);
		combine(static_cast<std::uint64_t>(request.materialRasterFlags));
		combine(static_cast<std::uint32_t>(request.rasterOutputKind));
		combine(request.wireframe ? 1u : 0u);
		combine(request.singleView ? 1u : 0u);
		return seed;
	}
};

ShaderVariantStatus StatusOf(const org::modules::ModulePipeline& pipeline)
{
	return pipeline.Ready() ? ShaderVariantStatus::Ready : pipeline.Failed() ? ShaderVariantStatus::Failed : ShaderVariantStatus::Pending;
}

}

ShaderVariantStatus ShaderVariantRequestService::RequestShaderVariant(const ShaderVariantRequest& request) const
{
	const ShaderVariantRequest normalized = NormalizeShaderVariantRequest(request);
	switch (normalized.kind) {
	case ShaderVariantKind::MaterialEvaluation:
		// Only a program bin's key names a pipeline (terrain's fixed keys went in OP7.2).
		return br::render::IsMaterialProgramBinKey(normalized.materialBinKey)
			? StatusOf(br::render::RequestBrMaterialEvaluationProgram(normalized.materialBinKey))
			: ShaderVariantStatus::Ready;
	case ShaderVariantKind::ClusterLODSoftwareRaster:
		return StatusOf(org::clod::CLodRequestSoftwareRasterPipeline(normalized.materialRasterFlags, normalized.rasterOutputKind));
	default:
		break;
	}
	// CLod's hardware raster families: the pipelines its raster passes request (AVBOIT shading for host flags 0).
	if (const auto outputKind = ShaderVariantRasterOutputKind(normalized.kind))
		return StatusOf(org::clod::CLodRequestHardwareRasterPipeline(*outputKind, normalized.materialRasterFlags, normalized.wireframe,
			normalized.singleView));

	return ShaderVariantStatus::Pending;
}

ShaderVariantRequestService::BatchRequestResult ShaderVariantRequestService::RequestShaderVariants(
	const std::vector<ShaderVariantRequest>& requests) const
{
	BatchRequestResult result;
	result.requested = requests.size();

	std::unordered_set<ShaderVariantRequest, ShaderVariantRequestHash> uniqueRequests;
	uniqueRequests.reserve(requests.size());
	for (ShaderVariantRequest request : requests) {
		uniqueRequests.insert(NormalizeShaderVariantRequest(request));
	}

	result.unique = uniqueRequests.size();
	for (const ShaderVariantRequest& request : uniqueRequests) {
		switch (RequestShaderVariant(request)) {
		case ShaderVariantStatus::Ready: ++result.ready; break;
		case ShaderVariantStatus::Failed: ++result.failed; break;
		case ShaderVariantStatus::Pending: ++result.pending; break;
		}
	}

	return result;
}
