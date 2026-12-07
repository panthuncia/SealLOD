#pragma once

// BasicRenderer's side of the hair extension: its frame (MakeBrHairFrame, from UpdateContext) and the adapter
// that makes hair a writer of the virtual shadow map (BrHairExtension, a vsm::IWriter, which the renderer finds on the
// extensions it makes). It moves into BasicRenderer when the plugin is extracted; until then it is
// compiled into HairPlugin (Plugins/Hair/CMakeLists.txt).

#include "Hair/HairExtension.h"

#include <ORGModuleServices/Modules/ModuleHost.h>
#include <VSM/VsmWriter.h>

#include <memory>
#include <string_view>

namespace org::modules { class IModuleHost; }
struct UpdateContext;

namespace br::hair {

// Hair's frame from BasicRenderer's UpdateContext: the frame, the render and output sizes, the primary camera, the lighting
// switches and the published transform rows (BrFrameObjects).
std::shared_ptr<const HairFrame> MakeBrHairFrame(const UpdateContext& context);

// The hair extension as BasicRenderer registers it: HairExtension plus the virtual shadow map's writer interface, which
// forwards to HairExtension's shadow API. While it lives, every frame's host data carries hair's frame (MakeBrHairFrame,
// through br::RegisterModuleFrameMaker).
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
    org::modules::Registration m_frames;
};

} // namespace br::hair
