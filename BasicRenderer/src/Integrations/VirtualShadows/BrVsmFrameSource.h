#pragma once

#include <memory>

#include <VSM/VsmFrame.h>

namespace br::render {

// The VSM's view of the renderer's frame: the frame CLod reads (CLodFrameSource), as the VSM's types.
std::shared_ptr<const vsm::IFrameSource> MakeBrVsmFrameSource();

} // namespace br::render
