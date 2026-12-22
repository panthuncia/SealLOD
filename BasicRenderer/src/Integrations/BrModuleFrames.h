#pragma once

#include <memory>

#include <ORGModuleServices/Modules/HostFrame.h>

struct UpdateContext;

// Every module's frame for one frame, made once, when the renderer makes the frame's host data (RendererFrameInputs, which
// forwards TryGet to them), and for a frame-graph build's expected first frame (FrameBuildInputs::lastFrames). The modules'
// passes read their own with org::modules::ReadHostFrame (ReadCLodFrame, org::vsm::ReadFrame, ...). Each frame lives as long as
// its host data, so nothing here caches, locks or tracks lifetimes.
namespace br::render {

	// The frames of `update`'s frame: CLod's (MakeBrCLodFrame), the VSM's and the transparency module's (from CLod's), the
	// stochastic lighting module's and the terrain module's, then the application's (br::RegisterModuleFrameMaker). Empty for
	// a null update. Render thread.
	org::modules::HostFrames MakeBrModuleFrames(const std::shared_ptr<const UpdateContext>& update);

} // namespace br::render
