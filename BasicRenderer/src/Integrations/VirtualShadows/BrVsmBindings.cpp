#include "Integrations/VirtualShadows/BrVsmBindings.h"

#include <VSM/VsmNames.h>
#include <VSM/VsmWriter.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodAnchors.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BasicRenderer/Modules/BrModuleHost.h"
#include "BuiltinResources.h"
#include "Integrations/CLod/BrCLodBindings.h"

namespace br::render {

org::ModuleBindings MakeBrVsmBindings()
{
    org::ModuleBindings bindings = MakeBrCLodBindings();
    // The VSM host view interface (shaders/host/vsm_view.hlsli; BR's implementation is include/vsmHostView.hlsli).
    bindings.resources[std::string(VsmIn::View::Cameras)] = std::string(Builtin::CameraBuffer);
    bindings.resources[std::string(VsmIn::View::FrameConstants)] = std::string(Builtin::PerFrameBuffer);
    bindings.resources[std::string(VsmIn::View::PrimaryLinearDepth)] = std::string(Builtin::PrimaryCamera::LinearDepthMap);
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
