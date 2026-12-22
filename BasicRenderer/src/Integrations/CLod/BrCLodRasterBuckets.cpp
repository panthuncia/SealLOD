#include "Integrations/CLod/BrCLodRasterBuckets.h"

#include <ORGClusterLOD/Runtime/CLodRasterBucketTraits.h>

#include <BasicRenderer/Pipeline/RasterBucketFlags.h>

#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "../shaders/Common/defines.h"

namespace br::render {

static_assert(BR_MATERIAL_RASTER_FLAGS_SKINNED == MaterialRasterFlagsSkinned, "the shaders' skinned raster bit (defines.h)");

// BasicRenderer's raster buckets are keyed by MaterialRasterFlags. A blended program's forward bucket (its program bits set;
// docs/material/Materials_Cutover.md stages 6 and 6c) shades with the program's kernel in AVBOIT and draws elsewhere with the
// flags without the program. A programmable coverage's bucket (MaterialRasterFlagsCoverageProgram with its program bits;
// Materials_Overhaul_Plan.md OP6.3b) tests coverage with its program in every raster, hardware and software, and has no
// transparent surface.
uint32_t BrCLodRasterBucketTraits(uint32_t hostRasterFlags)
{
	uint32_t traits = org::clod::CLodRasterBucketTraitNone;
	if ((hostRasterFlags & MaterialRasterFlagsAlphaTest) != 0u) {
		traits |= org::clod::CLodRasterBucketTraitAlphaTest;
	}
	if ((hostRasterFlags & MaterialRasterFlagsDoubleSided) != 0u) {
		traits |= org::clod::CLodRasterBucketTraitDoubleSided;
	}
	if ((hostRasterFlags & MaterialRasterFlagsGeometricDisplacement) != 0u) {
		traits |= org::clod::CLodRasterBucketTraitDisplaced;
	}
	if ((hostRasterFlags & MaterialRasterFlagsSkinned) != 0u) {
		traits |= org::clod::CLodRasterBucketTraitSkinned;
	}
	if ((hostRasterFlags & MaterialRasterFlagsDepthOffset) != 0u) {
		traits |= org::clod::CLodRasterBucketTraitDepthOffset;
	}
	// A material's own bucket has no surface in AVBOIT and deep visibility, which skip it: a blended row shades in its program's
	// forward bucket, and draws nothing there until it has one (clodHostMaterial.hlsli; Materials_Cutover.md stage 14f).
	if (GetForwardProgram(static_cast<MaterialRasterFlags>(hostRasterFlags)) != 0u && (hostRasterFlags & MaterialRasterFlagsCoverageProgram) == 0u) {
		traits |= org::clod::CLodRasterBucketTraitShadingVariant;
	} else {
		traits |= org::clod::CLodRasterBucketTraitNoTransparentSurface;
	}
	return traits;
}

std::vector<org::modules::PipelineShaderDefine> BrCLodRasterBucketDefines(uint32_t hostRasterFlags)
{
	const auto flags = static_cast<MaterialRasterFlags>(hostRasterFlags);
	if (const uint32_t slot = GetForwardProgram(flags); slot != 0u) {
		return (flags & MaterialRasterFlagsCoverageProgram) != 0u ? BrMaterialProgramCoverageDefines(slot) : BrMaterialProgramForwardDefines(slot);
	}
	return {};
}

uint32_t BrCLodRasterBucketGeometryFlags(uint32_t hostRasterFlags)
{
	// A coverage program's bucket draws its own pipelines everywhere: its geometry flags are itself.
	if ((hostRasterFlags & MaterialRasterFlagsCoverageProgram) != 0u) return hostRasterFlags;
	return WithForwardProgram(static_cast<MaterialRasterFlags>(hostRasterFlags), 0u);
}

} // namespace br::render
