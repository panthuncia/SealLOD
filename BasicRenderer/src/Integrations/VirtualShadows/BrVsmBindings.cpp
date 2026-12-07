#include "Integrations/VirtualShadows/BrVsmBindings.h"

#include <iterator>

#include <BasicRenderer/Diagnostics/OutputTypes.h>

#include <VSM/VsmNames.h>
#include <VSM/VsmWriter.h>

#include <CLod/Runtime/CLodAnchors.h>
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BuiltinResources.h"
#include "Integrations/CLod/BrCLodBindings.h"

namespace br::render {

org::ModuleBindings MakeBrVsmBindings()
{
    org::ModuleBindings bindings = MakeBrCLodBindings();
    // The VSM host view interface (shaders/host/vsm/vsm_view.hlsli; BR's implementation is include/vsmHostView.hlsli).
    bindings.resources[std::string(VsmIn::View::PrimaryLinearDepth)] = std::string(Builtin::PrimaryCamera::LinearDepthMap);
    bindings.anchors[std::string(vsm::kHostAnchorFrameBegin)] = std::string(clod::CLodAnchorPassName(clod::kAnchorStreamingBegin));
    return bindings;
}

std::span<const BrVsmDebugViewOutput> BrVsmDebugViewOutputs()
{
    static constexpr BrVsmDebugViewOutput outputs[] = {
        { OutputType::VSM_PREFERRED_CLIPMAP, vsm::DebugView::PreferredClipmap },
        { OutputType::VSM_SAMPLED_CLIPMAP, vsm::DebugView::SampledClipmap },
        { OutputType::VSM_PAGE_STATE, vsm::DebugView::PageState },
        { OutputType::VSM_PHYSICAL_PAGE, vsm::DebugView::PhysicalPage },
        { OutputType::VSM_RERENDERED_THIS_FRAME, vsm::DebugView::RerenderedThisFrame },
        { OutputType::VSM_CACHED_BASIS_CORRECTION, vsm::DebugView::CachedBasisCorrection },
        { OutputType::VSM_PAGE_LOCAL_TEXEL, vsm::DebugView::PageLocalTexel },
        { OutputType::VSM_DEPTH_MARGIN, vsm::DebugView::DepthMargin },
        { OutputType::VSM_CLIP_COMPARISON, vsm::DebugView::ClipComparison },
        { OutputType::VSM_CLIP_GRID_OFFSET, vsm::DebugView::ClipGridOffset },
        { OutputType::VSM_TRACE_FOOTPRINT, vsm::DebugView::TraceFootprint },
    };
    static_assert(std::size(outputs) == vsm::kDebugViewCount, "every VSM debug view has an output type");
    return outputs;
}

void NameBrVsmDebugViewOutputs(std::vector<std::string>& outputTypeNames)
{
    for (const auto& output : BrVsmDebugViewOutputs()) {
        if (output.outputType < outputTypeNames.size()) outputTypeNames[output.outputType] = std::string(vsm::DebugViewName(output.view));
    }
}

const org::ModuleBindings& BrVsmBindings()
{
    static const org::ModuleBindings bindings = MakeBrVsmBindings();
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
    return BrDefaultModuleHost();
}

} // namespace br::render
