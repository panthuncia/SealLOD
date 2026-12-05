#pragma once

// BasicRenderer's side of the hair extension: its per-frame data (BrHairFrameSource, over UpdateContext) and the adapter
// that makes hair a caster of BasicRenderer's virtual shadow map (BrHairExtension, an IVirtualShadowCasterProvider, which
// the renderer finds on the extensions it makes). It moves into BasicRenderer when the plugin is extracted; until then it is
// compiled into HairPlugin (Plugins/Hair/CMakeLists.txt).

#include "Hair/HairExtension.h"

#include <BasicRenderer/Extensions/VirtualShadowCasterProvider.h>

#include <memory>
#include <string_view>

namespace org::modules { class IModuleHost; }

namespace br::hair {

// Reads BasicRenderer's UpdateContext: the frame, the render and output sizes, the primary camera, the image-based lighting
// flag and the published transform rows (BrFrameObjects).
class BrHairFrameSource final : public IHairFrameSource {
public:
    bool ReadFrame(const org::IHostExecutionData* hostData, HairHostFrame& out) const override;
    bool ReadFrameInputs(const org::IHostExecutionData* hostData, HairFrameInputs& out) const override;
};

// The hair extension as BasicRenderer registers it: HairExtension plus BasicRenderer's virtual shadow caster interface, which
// forwards to HairExtension's shadow API. Its frame source is a BrHairFrameSource unless desc names one.
class BrHairExtension final : public HairExtension, public IVirtualShadowCasterProvider {
public:
    BrHairExtension(std::shared_ptr<HairRuntime> runtime, org::modules::IModuleHost* host, HairExtensionDesc desc);

    std::string_view GetVirtualShadowCasterProviderId() const noexcept override { return "Hair"; }
    float GetRequestedDynamicShadowRadius() const override { return RequestedDynamicShadowRadius(); }
    void OnVirtualShadowCasterRegistered(const std::shared_ptr<VirtualShadowInvalidationQueue>& queue) override;
    // Nothing before the shadow map invalidates pages: the runtime enqueues a moved groom's bounds from its update.
    void GatherVirtualShadowPreparationPasses(const VirtualShadowCasterBuildContext&, VirtualShadowPassBuilder&) override {}
    void GatherVirtualShadowRasterPasses(const VirtualShadowCasterBuildContext& context, VirtualShadowPassBuilder& builder) override;
};

} // namespace br::hair
