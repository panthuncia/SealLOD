#pragma once

#include <string>
#include <vector>

#include "Render/RenderGraph/ModuleBindings.h"

namespace br::render {

// The bindings the renderer attaches to the VSM extension ("VirtualShadows"): CLod's (its passes still read CLod's view inputs
// by CLod's logical names) and the VSM's host anchor, vsm.frame-begin, bound to the pass CLod streaming begins its frame with.
org::ModuleBindings MakeBrVsmBindings();

// The renderer's passes that read the shadow map: the VSM finishes before them (VirtualShadowMapBuildOptions::receiverPasses).
std::vector<std::string> BrVsmReceiverPasses();

} // namespace br::render
