#include "Integrations/VirtualShadows/BrVsmBindings.h"

#include <VSM/VsmWriter.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodAnchors.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BasicRenderer/Modules/BrModuleHost.h"
#include "Integrations/CLod/BrCLodBindings.h"

namespace br::render {

org::ModuleBindings MakeBrVsmBindings()
{
    org::ModuleBindings bindings = MakeBrCLodBindings();
    bindings.anchors[std::string(vsm::kHostAnchorFrameBegin)] = std::string(clod::CLodAnchorPassName(clod::kAnchorStreamingBegin));
    return bindings;
}

std::vector<std::string> BrVsmReceiverPasses()
{
    // Deferred shading samples the sun's shadow; reflections and the exposure histogram read lit color, so the dynamic atlas's
    // current-pose skinned depth must be in place before any of them.
    return { "DeferredShadingPass", "Screen-Space Reflections Pass", "luminanceHistogramPass" };
}

org::modules::IModuleHost& BrVsmModuleHost()
{
    if (auto* host = CLodModuleHost()) return *host;
    static br::BrModuleHost fallback;
    return fallback;
}

} // namespace br::render
