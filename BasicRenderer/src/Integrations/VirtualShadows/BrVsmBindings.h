#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <ORGVirtualShadowMaps/VsmDebugViews.h>

#include "Render/RenderGraph/ModuleBindings.h"

namespace org::modules { class IModuleHost; }

namespace br::render {

// The bindings the renderer attaches to the VSM extension ("VirtualShadows"): CLod's (the CLod writer passes gathered under it
// read CLod's view inputs by CLod's logical names), the VSM's own view inputs (org::vsm::in::view::*), and the VSM's host anchor, vsm.frame-begin, bound to the pass CLod streaming begins its frame with.
org::ModuleBindings MakeBrVsmBindings();
// MakeBrVsmBindings, made once: for the renderer's receiver passes (org::vsm::ReceiverReads::bindings).
const org::ModuleBindings& BrVsmBindings();

// The renderer's output types that show the VSM's debug views (ORGVirtualShadowMaps/VsmDebugViews.h), as lighting.hlsli's BrVsmDebugView maps
// them, and their menu labels: OutputTypeNames takes the VSM's names for them.
struct BrVsmDebugViewOutput {
    uint32_t outputType;
    org::vsm::DebugView view;
};
std::span<const BrVsmDebugViewOutput> BrVsmDebugViewOutputs();
void NameBrVsmDebugViewOutputs(std::vector<std::string>& outputTypeNames);

// The renderer's passes that read the shadow map: the VSM finishes before them (VirtualShadowMapBuildOptions::receiverPasses).
std::vector<std::string> BrVsmReceiverPasses();

// The host whose services the VSM uses (VirtualShadowMapBuildOptions::host): CLod's installed module host (SetCLodModuleHost's,
// or BrDefaultModuleHost), or BrDefaultModuleHost before CLod's services are installed.
org::modules::IModuleHost& BrVsmModuleHost();

} // namespace br::render
