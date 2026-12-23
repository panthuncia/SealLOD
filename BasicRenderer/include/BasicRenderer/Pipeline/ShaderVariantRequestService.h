#pragma once

#include <cstdint>
#include <cstddef>
#include <optional>
#include <vector>

#include "BasicRenderer/Assets/TechniqueDescriptor.h"
#include <BasicRenderer/Pipeline/MaterialBinKeys.h>
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"

enum class ShaderVariantKind : std::uint8_t {
	MaterialEvaluation,
	ClusterLODRaster,
	ClusterLODVirtualShadowRaster,
	ClusterLODDeepVisibilityRaster,
	ClusterLODAVBOITOccupancy,
	ClusterLODAVBOITRaster,
	ClusterLODAVBOITShade,
	ClusterLODSoftwareRaster,
};

struct ShaderVariantRequest {
	ShaderVariantKind kind{ ShaderVariantKind::MaterialEvaluation };
	// MaterialEvaluation: a program bin's key (MaterialBinKeys.h). Nothing requests one now: programs, terrain's too (OP7.2), warm
	// through the preprocess and the program table.
	br::render::MaterialBinKey materialBinKey{ 0 };
	MaterialRasterFlags materialRasterFlags{ MaterialRasterFlagsNone };
	org::clod::CLodRasterOutputKind rasterOutputKind{ org::clod::CLodRasterOutputKind::VisibilityBuffer };
	bool wireframe{ false };
	bool singleView{ false };

	bool operator==(const ShaderVariantRequest&) const = default;
};

inline ShaderVariantRequest NormalizeShaderVariantRequest(ShaderVariantRequest request)
{
	if (request.kind == ShaderVariantKind::MaterialEvaluation) {
		request.materialRasterFlags = MaterialRasterFlagsNone;
		request.rasterOutputKind = org::clod::CLodRasterOutputKind::VisibilityBuffer;
		request.wireframe = false;
		request.singleView = false;
	} else {
		request.materialBinKey = 0;
		if (request.kind != ShaderVariantKind::ClusterLODSoftwareRaster) request.rasterOutputKind = org::clod::CLodRasterOutputKind::VisibilityBuffer;
	}
	if (request.kind != ShaderVariantKind::ClusterLODRaster) {
		request.singleView = false;
	}
	return request;
}

// The output kind of a CLod hardware raster variant; none for material evaluation and software raster.
inline std::optional<org::clod::CLodRasterOutputKind> ShaderVariantRasterOutputKind(ShaderVariantKind kind)
{
	switch (kind) {
	case ShaderVariantKind::ClusterLODRaster: return org::clod::CLodRasterOutputKind::VisibilityBuffer;
	case ShaderVariantKind::ClusterLODVirtualShadowRaster: return org::clod::CLodRasterOutputKind::VirtualShadow;
	case ShaderVariantKind::ClusterLODDeepVisibilityRaster: return org::clod::CLodRasterOutputKind::DeepVisibility;
	case ShaderVariantKind::ClusterLODAVBOITOccupancy: return org::clod::CLodRasterOutputKind::AVBOITOccupancy;
	case ShaderVariantKind::ClusterLODAVBOITRaster: return org::clod::CLodRasterOutputKind::AVBOIT;
	case ShaderVariantKind::ClusterLODAVBOITShade: return org::clod::CLodRasterOutputKind::AVBOITShading;
	default: return std::nullopt;
	}
}

// Where a requested variant's pipeline build stands. Failed is final until a shader reload: waiting for it would not end.
enum class ShaderVariantStatus : std::uint8_t {
	Pending,
	Ready,
	Failed
};

class ShaderVariantRequestService {
public:
	struct BatchRequestResult {
		std::size_t requested{ 0 };
		std::size_t unique{ 0 };
		std::size_t ready{ 0 };
		std::size_t pending{ 0 };
		std::size_t failed{ 0 };
	};

	ShaderVariantStatus RequestShaderVariant(const ShaderVariantRequest& request) const;
	BatchRequestResult RequestShaderVariants(const std::vector<ShaderVariantRequest>& requests) const;
};
