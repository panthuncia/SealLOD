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

}

bool ShaderVariantRequestService::RequestShaderVariant(const ShaderVariantRequest& request) const
{
	const ShaderVariantRequest normalized = NormalizeShaderVariantRequest(request);
	switch (normalized.kind) {
	case ShaderVariantKind::MaterialEvaluation:
		// Only a program bin's key names a pipeline (terrain's fixed keys went in OP7.2).
		return !br::render::IsMaterialProgramBinKey(normalized.materialBinKey) ||
			br::render::RequestBrMaterialEvaluationProgram(normalized.materialBinKey).Ready();
	case ShaderVariantKind::ClusterLODSoftwareRaster:
		return org::clod::CLodRequestSoftwareRasterPipeline(normalized.materialRasterFlags, normalized.rasterOutputKind).Ready();
	default:
		break;
	}
	// CLod's hardware raster families: the pipelines its raster passes request (AVBOIT shading for host flags 0).
	if (const auto outputKind = ShaderVariantRasterOutputKind(normalized.kind))
		return org::clod::CLodRequestHardwareRasterPipeline(*outputKind, normalized.materialRasterFlags, normalized.wireframe,
			normalized.singleView).Ready();

	return false;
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
		if (RequestShaderVariant(request)) {
			++result.ready;
		}
		else {
			++result.pending;
		}
	}

	return result;
}
