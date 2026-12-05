#pragma once

#include <cstdint>
#include <vector>

#include <ORGModuleServices/Modules/ModulePipelineService.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodOptions.h"
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"

// CLod's raster pipelines, described for its host's pipeline service (CLodPipelineService): the hardware raster families (one
// mesh shader, a pixel shader per output kind), the software raster and the deep visibility resolve. The descriptions are the
// whole recipe (shaders, defines in order, states), so the runtime, static import's pre-warm and offline precompilation build
// the same compile units from them.
namespace br::render {

	// The raster bucket's defines: forward attributes and material features, then the PSO_* traits in front.
	std::vector<org::modules::PipelineShaderDefine> CLodRasterShaderDefines(MaterialRasterFlags flags);

	// The hardware raster pipeline for one output kind and bucket. singleView only applies to the visibility buffer, and
	// hostPipelineFlags only to AVBOIT shading (CLodHostShadingDefines).
	org::modules::GraphicsPipelineDesc CLodHardwareRasterPipelineDesc(CLodRasterOutputKind outputKind, MaterialRasterFlags flags,
		bool wireframe, bool singleView = false, uint32_t hostPipelineFlags = 0);
	// The software raster pipeline: the visibility buffer's or the virtual shadow map's.
	org::modules::ComputePipelineDesc CLodSoftwareRasterPipelineDesc(MaterialRasterFlags flags, CLodRasterOutputKind outputKind);
	// The deep visibility resolve, with the host's shading defines for hostPipelineFlags.
	org::modules::ComputePipelineDesc CLodDeepVisibilityResolvePipelineDesc(uint32_t hostPipelineFlags);

	// The service's RequestPipeline (built on demand, bound once Ready), cached process-wide per variant so a frame's lookups do
	// not hash descriptions. A service without on-demand builds gets the declared pipeline instead. Any thread.
	org::modules::ModulePipeline CLodRequestHardwareRasterPipeline(CLodRasterOutputKind outputKind, MaterialRasterFlags flags,
		bool wireframe, bool singleView = false, uint32_t hostPipelineFlags = 0);
	org::modules::ModulePipeline CLodRequestSoftwareRasterPipeline(MaterialRasterFlags flags, CLodRasterOutputKind outputKind);

} // namespace br::render
