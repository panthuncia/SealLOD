#include "Integrations/VirtualShadows/BrVsmFrame.h"

#include <utility>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodFrame.h"
#include "Runtime/Settings/SettingsManager.h"

namespace br::render {

std::shared_ptr<const org::vsm::Frame> MakeBrVsmFrame(const org::clod::CLodFrame& clodFrame)
{
    auto frame = std::make_shared<org::vsm::Frame>();
    // The frame index CLod's writers stamp pages with (CLod::Frame frameIndex): the VSM's must be the same.
    frame->frameIndex = static_cast<uint32_t>(clodFrame.scalars.frameNumber);
    frame->renderWidth = clodFrame.scalars.renderSize.width;
    frame->renderHeight = clodFrame.scalars.renderSize.height;
    frame->deformationShadowRadius = clodFrame.deformationShadowRadius;
    frame->deformationAtRest = clodFrame.deformationAtRest;
    static const auto cascades = SettingsManager::GetInstance().getSettingGetter<uint8_t>("numDirectionalLightCascades");
    frame->directionalClipmapCount = cascades();
    frame->views.reserve(clodFrame.views.size());
    for (const auto& view : clodFrame.views) {
        frame->views.push_back(org::vsm::FrameView{
            .id = view.id,
            .cameraBufferIndex = view.cameraBufferIndex,
            .primary = view.IsPrimary(),
            .camera = view.camera,
            .pageOffsetX = view.vsmPageOffsetX,
            .pageOffsetY = view.vsmPageOffsetY,
        });
    }
    if (const auto& published = clodFrame.shadowLights) {
        auto lights = std::make_shared<org::vsm::ShadowLights>();
        lights->directional.reserve(published->directional.size());
        for (const auto& light : published->directional) {
            org::vsm::DirectionalLight& out = lights->directional.emplace_back();
            out.direction[0] = light.direction[0];
            out.direction[1] = light.direction[1];
            out.direction[2] = light.direction[2];
            out.viewIds = light.viewIds;
        }
        lights->local.reserve(published->local.size());
        for (const auto& light : published->local) {
            lights->local.push_back(org::vsm::LocalLight{ .lightIndex = light.lightIndex, .firstFace = light.firstFace, .viewIds = light.viewIds });
        }
        frame->lights = std::move(lights);
    }
    return frame;
}

} // namespace br::render
