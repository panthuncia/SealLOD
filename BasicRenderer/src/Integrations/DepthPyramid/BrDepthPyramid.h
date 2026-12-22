#pragma once

#include <memory>
#include <string_view>

namespace org { class IRenderGraphExtension; }

// BasicRenderer's use of the depth pyramid module (Plugins/DepthPyramid): the pyramid over every camera view's linear depth,
// built after each of CLod's raster phases, which CLod's occlusion culling, wind and the other pyramid readers follow.
namespace br::render {

	// The pyramid's passes, bound to CLod's anchors org::clod::kAnchorDepthPyramidPhase1/2 (MakeBrCLodBindings) and to the wind's
	// and hair's depth pyramid anchors.
	inline constexpr std::string_view kDepthPyramidPhase1PassName = "DepthPyramid::Phase1";
	inline constexpr std::string_view kDepthPyramidPhase2PassName = "DepthPyramid::Phase2";

	// The extension placing both passes, at CLod's insert points (org::clod::CLodDepthPyramidInsertPoint) and before deferred
	// shading. It reduces the linear depth of every view the frame's UpdateContext has.
	std::unique_ptr<org::IRenderGraphExtension> MakeBrDepthPyramidExtension();

} // namespace br::render
