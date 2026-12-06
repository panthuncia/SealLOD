#pragma once

#include <cstdint>
#include <vector>

#include <ORGModuleServices/Modules/ModulePipelineService.h>

namespace br::render {

	// BasicRenderer's raster buckets for CLod (CLodHostServices::rasterBucketTraits and rasterBucketDefines, installed by
	// MakeBrCLodHostServices). A bucket is keyed by MaterialRasterFlags.

	// The bucket's CLodRasterBucketTrait bits.
	uint32_t BrCLodRasterBucketTraits(uint32_t hostRasterFlags);
	// The defines BasicRenderer's clod.material.v1 compiles with for the bucket: its forward-shading bits.
	std::vector<org::modules::PipelineShaderDefine> BrCLodRasterBucketDefines(uint32_t hostRasterFlags);

} // namespace br::render
