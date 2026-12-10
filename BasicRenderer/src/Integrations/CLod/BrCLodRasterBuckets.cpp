#include "Integrations/CLod/BrCLodRasterBuckets.h"

#include <CLod/Runtime/CLodRasterBucketTraits.h>

#include <BasicRenderer/Pipeline/RasterBucketFlags.h>

#include "Integrations/Materials/Programs/BrMaterialPrograms.h"

namespace br::render {

// BasicRenderer's raster buckets are keyed by MaterialRasterFlags. Its forward-shading bits (UV set count, vertex colour, the
// OpenPBR lobes) only choose defines for AVBOIT shading, so they have no trait. A blended program's forward bucket (its program
// bits set; docs/material/Materials_Cutover.md stage 6) fetches its surface in AVBOIT and draws elsewhere with the flags
// without the program.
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
	if (GetForwardProgram(static_cast<MaterialRasterFlags>(hostRasterFlags)) != 0u) {
		traits |= CLodRasterBucketTraitSurfaceFetch;
	}
	return traits;
}

std::vector<org::modules::PipelineShaderDefine> BrCLodRasterBucketDefines(uint32_t hostRasterFlags)
{
	const auto flags = static_cast<MaterialRasterFlags>(hostRasterFlags);
	if (const uint32_t slot = GetForwardProgram(flags); slot != 0u) {
		return BrMaterialProgramForwardDefines(slot);
	}
	static constexpr const wchar_t* uvCountValues[] = { L"0", L"1", L"2", L"3", L"4", L"5", L"6", L"7", L"8" };
	return {
		{ L"CLOD_FORWARD_UV_SET_COUNT", uvCountValues[GetForwardUvSetCount(flags)] },
		{ L"CLOD_FORWARD_VERTEX_COLOR", HasForwardVertexColor(flags) ? L"1" : L"0" },
		{ L"CLOD_FORWARD_GLINT", HasForwardGlint(flags) ? L"1" : L"0" },
		{ L"CLOD_FORWARD_COAT", HasForwardCoat(flags) ? L"1" : L"0" },
		{ L"CLOD_FORWARD_FUZZ", HasForwardFuzz(flags) ? L"1" : L"0" },
		{ L"CLOD_FORWARD_DIFFUSE_ROUGHNESS", HasForwardDiffuseRoughness(flags) ? L"1" : L"0" },
		{ L"CLOD_FORWARD_EMISSION", HasForwardEmission(flags) ? L"1" : L"0" },
	};
}

uint32_t BrCLodRasterBucketGeometryFlags(uint32_t hostRasterFlags)
{
	return WithForwardProgram(static_cast<MaterialRasterFlags>(hostRasterFlags), 0u);
}

} // namespace br::render
