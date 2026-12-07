#pragma once

#include <memory>

#include <VSM/VsmFrame.h>

namespace clod { struct CLodFrame; }

namespace br::render {

// The VSM's frame (vsm::Frame), made from the frame's CLod frame: the views, the shadowed lights and the sizes CLod's shadow
// writers use, in the VSM's types. Made once per frame by MakeBrModuleFrames.
std::shared_ptr<const vsm::Frame> MakeBrVsmFrame(const clod::CLodFrame& clodFrame);

} // namespace br::render
