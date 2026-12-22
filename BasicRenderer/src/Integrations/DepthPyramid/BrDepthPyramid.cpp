#include "Integrations/DepthPyramid/BrDepthPyramid.h"

#include <string>
#include <utility>
#include <vector>

#include <ORGClusterLOD/Runtime/CLodAnchors.h>
#include <ORGDepthPyramid/DepthPyramid.h>

#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "Integrations/BrModuleShaderRoots.h"
#include "Render/PassExecutionContext.h"
#include "Resources/PixelBuffer.h"

namespace br::render {

	namespace {
		// The frame's views' linear depth maps: the update context's, or, while a graph builds, its build's.
		bool CollectLinearDepthMaps(const org::IHostExecutionData* hostData, std::vector<std::shared_ptr<org::PixelBuffer>>& out) {
			const UpdateContext* context = hostData ? hostData->Get<UpdateContext>() : BuildUpdateContext();
			if (!context) return false;
			for (const auto& view : context->Views())
				if (view.linearDepthMap) out.push_back(view.linearDepthMap);
			return true;
		}
	}

	std::unique_ptr<org::IRenderGraphExtension> MakeBrDepthPyramidExtension() {
		org::depthpyramid::Options options;
		if (auto* host = org::clod::CLodModuleHost()) options.host = host;
		else options.host = &BrDefaultModuleHost();
		options.shaderDirectory = BrModuleShaderDirectory(org::depthpyramid::kShaderPrefix);
		options.textures = CollectLinearDepthMaps;

		std::vector<org::depthpyramid::Placement> placements;
		// Shading's passes read the pyramid's views' linear depth: they run in a later epoch's graph, or after it in a shared one.
		placements.push_back({ std::string(kDepthPyramidPhase1PassName),
			org::clod::CLodDepthPyramidInsertPoint(1u).AlsoBeforeIfPresent("DeferredShadingPass"), "Depth::Pyramid" });
		placements.push_back({ std::string(kDepthPyramidPhase2PassName),
			org::clod::CLodDepthPyramidInsertPoint(2u).AlsoBeforeIfPresent("DeferredShadingPass"), "Depth::Pyramid" });
		return org::depthpyramid::MakeExtension(std::move(options), std::move(placements));
	}

} // namespace br::render
