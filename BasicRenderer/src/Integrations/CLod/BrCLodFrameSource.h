#pragma once

#include <memory>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodFrame.h"

struct UpdateContext;

// BasicRenderer's side of CLod's frame contract (CLodFrame.h). Each frame's org::clod::CLodFrame is made once, by MakeBrCLodFrame,
// when the renderer makes the frame's host data (RendererFrameInputs, through MakeBrModuleFrames), and travels in it. The
// frame source answers only what a frame-graph build declares from.
namespace br::render {

	class BrCLodFrameSource final : public org::clod::ICLodFrameSource {
	public:
		// FrameBuildInputs::lastFrames' CLod frame, of the current frame build (made from BuildUpdateContext's context).
		std::shared_ptr<const org::clod::CLodFrame> ReadBuildSeed() const override;
		org::clod::CLodRenderSize BuildRenderSize() const override;
	};

	// BasicRenderer's frame source, the one CLodFrameSource() returns while no host set another. Process-wide, never destroyed
	// before exit.
	BrCLodFrameSource& DefaultBrCLodFrameSource();

	// Converts one UpdateContext to CLod's frame, which keeps the update (the raster bucket flags point into it). Null for a
	// null update.
	std::shared_ptr<const org::clod::CLodFrame> MakeBrCLodFrame(const std::shared_ptr<const UpdateContext>& update);

} // namespace br::render
