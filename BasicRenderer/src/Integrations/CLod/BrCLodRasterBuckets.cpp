#include "Integrations/CLod/BrCLodRasterBuckets.h"

#include <CLod/Runtime/CLodRasterBucketTraits.h>

#include <BasicRenderer/Pipeline/RasterBucketFlags.h>

namespace br::render {

// BasicRenderer's raster buckets are keyed by MaterialRasterFlags. Its forward-shading bits (UV set count, vertex colour, the
// OpenPBR lobes) only choose defines for AVBOIT shading, so they have no trait.
uint32_t BrCLodRasterBucketTraits(uint32_t hostRasterFlags)
{
	uint32_t traits = CLodRasterBucketTraitNone;
	if ((hostRasterFlags & MaterialRasterFlagsAlphaTest) != 0u) {
		traits |= CLodRasterBucketTraitAlphaTest;
	}
	if ((hostRasterFlags & MaterialRasterFlagsDoubleSided) != 0u) {
		traits |= CLodRasterBucketTraitDoubleSided;
	}
	if ((hostRasterFlags & MaterialRasterFlagsGeometricDisplacement) != 0u) {
		traits |= CLodRasterBucketTraitDisplaced;
	}
	if ((hostRasterFlags & MaterialRasterFlagsSkinned) != 0u) {
		traits |= CLodRasterBucketTraitSkinned;
	}
	return traits;
}

std::vector<org::modules::PipelineShaderDefine> BrCLodRasterBucketDefines(uint32_t hostRasterFlags)
{
	const auto flags = static_cast<MaterialRasterFlags>(hostRasterFlags);
	static constexpr const wchar_t* uvCountValues[] = { L"0", L"1", L"2", L"3", L"4", L"5", L"6", L"7", L"8" };
	return {
		{ L"CLOD_FORWARD_UV_SET_COUNT", uvCountValues[GetForwardUvSetCount(flags)] },
		{ L"CLOD_FORWARD_VERTEX_COLOR", HasForwardVertexColor(flags) ? L"1" : L"0" },
		{ L"CLOD_FORWARD_GLINT", HasForwardGlint(flags) ? L"1" : L"0" },
		{ L"CLOD_FORWARD_COAT", HasForwardCoat(flags) ? L"1" : L"0" },
		{ L"CLOD_FORWARD_FUZZ", HasForwardFuzz(flags) ? L"1" : L"0" },
		{ L"CLOD_FORWARD_METAL", HasForwardMetal(flags) ? L"1" : L"0" },
		{ L"CLOD_FORWARD_DIFFUSE_ROUGHNESS", HasForwardDiffuseRoughness(flags) ? L"1" : L"0" },
		{ L"CLOD_FORWARD_EMISSION", HasForwardEmission(flags) ? L"1" : L"0" },
	};
}

} // namespace br::render
