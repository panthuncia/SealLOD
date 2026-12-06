#pragma once

#include <string>
#include <vector>

#include "Render/RenderGraph/ModuleBindings.h"

namespace org::modules { class IModuleHost; }

namespace br::render {

// The bindings the renderer attaches to the VSM extension ("VirtualShadows"): CLod's (the CLod writer passes gathered under it
// read CLod's view inputs by CLod's logical names), the VSM's own view inputs (VsmIn::View::*), and the VSM's host anchor, vsm.frame-begin, bound to the pass CLod streaming begins its frame with.
org::ModuleBindings MakeBrVsmBindings();

// The renderer's passes that read the shadow map: the VSM finishes before them (VirtualShadowMapBuildOptions::receiverPasses).
std::vector<std::string> BrVsmReceiverPasses();

// The host whose services the VSM uses (VirtualShadowMapBuildOptions::host): CLod's installed module host (SetCLodModuleHost's,
// or BrDefaultModuleHost), or BrDefaultModuleHost before CLod's services are installed.
org::modules::IModuleHost& BrVsmModuleHost();

} // namespace br::render
