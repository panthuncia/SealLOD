#pragma once

// BasicRenderer's side of the hair extension: its per-frame data (BrHairFrameSource, over UpdateContext) and the adapter
// that makes hair a writer of the virtual shadow map (BrHairExtension, a vsm::IWriter, which the renderer finds on the
// extensions it makes). It moves into BasicRenderer when the plugin is extracted; until then it is
// compiled into HairPlugin (Plugins/Hair/CMakeLists.txt).

#include "Hair/HairExtension.h"

#include <VSM/VsmWriter.h>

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

// The hair extension as BasicRenderer registers it: HairExtension plus the virtual shadow map's writer interface, which
// forwards to HairExtension's shadow API. Its frame source is a BrHairFrameSource unless desc names one.
class BrHairExtension final : public HairExtension, public vsm::IWriter {
public:
    BrHairExtension(std::shared_ptr<HairRuntime> runtime, org::modules::IModuleHost* host, HairExtensionDesc desc);

    std::string_view Id() const noexcept override { return "Hair"; }
    float RequestedDynamicRadius() const override { return RequestedDynamicShadowRadius(); }
    // Takes the VSM's invalidation queue, and its state for hair.shadows' clipmap counts.
    void OnRegistered(const vsm::Registration& registration) override;
    // Nothing before the shadow map invalidates pages: the runtime enqueues a moved groom's bounds from its update.
    void GatherPreparation(const vsm::WriterContext&, vsm::PassBuilder&) override {}
    void GatherRaster(const vsm::WriterContext& context, vsm::PassBuilder& builder) override;

private:
    std::shared_ptr<HairRuntime> m_runtime;
};

} // namespace br::hair
