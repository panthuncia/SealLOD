#pragma once

#include <memory>

#include <ORGVirtualShadowMaps/VsmFrame.h>

namespace org::clod { struct CLodFrame; }

namespace br::render {

// The VSM's frame (org::vsm::Frame), made from the frame's CLod frame: the views, the shadowed lights and the sizes CLod's shadow
// writers use, in the VSM's types. Made once per frame by MakeBrModuleFrames.
std::shared_ptr<const org::vsm::Frame> MakeBrVsmFrame(const org::clod::CLodFrame& clodFrame);

} // namespace br::render
