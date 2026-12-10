#pragma once

#include <cstdint>
#include <vector>

#include <ORGModuleServices/Modules/ModulePipelineService.h>

namespace br::render {

	// BasicRenderer's raster buckets for CLod (CLodHostServices::rasterBucketTraits and rasterBucketDefines, installed by
	// MakeBrCLodHostServices). A bucket is keyed by MaterialRasterFlags.

	// The bucket's CLodRasterBucketTrait bits.
	uint32_t BrCLodRasterBucketTraits(uint32_t hostRasterFlags);
	// The defines BasicRenderer's clod.material compiles with for the bucket: its forward-shading bits, or a blended program's
	// forward bucket's program (BrMaterialProgramForwardDefines).
	std::vector<org::modules::PipelineShaderDefine> BrCLodRasterBucketDefines(uint32_t hostRasterFlags);
	// A forward program bucket's geometry flags (CLodHostServices::rasterBucketGeometryFlags): the flags without the program.
	uint32_t BrCLodRasterBucketGeometryFlags(uint32_t hostRasterFlags);

} // namespace br::render
