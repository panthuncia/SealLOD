#include "Integrations/VirtualShadows/BrVsmFrameSource.h"

#include "BasicRenderer/Extensions/VirtualGeometry/CLodFrame.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"

namespace br::render {

namespace {

class BrVsmFrameSource final : public vsm::IFrameSource {
public:
    std::shared_ptr<const vsm::Frame> ReadFrame(const org::IHostExecutionData* hostData) const override
    {
        const auto clodFrame = ReadCLodFrame(hostData);
        if (!clodFrame) {
            return nullptr;
        }
        auto frame = std::make_shared<vsm::Frame>();
        // The frame index CLod's writers stamp pages with (CLod::Frame frameIndex): the VSM's must be the same.
        frame->frameIndex = static_cast<uint32_t>(clodFrame->scalars.frameNumber);
        frame->renderWidth = clodFrame->scalars.renderSize.width;
        frame->renderHeight = clodFrame->scalars.renderSize.height;
        frame->deformationShadowRadius = clodFrame->deformationShadowRadius;
        frame->views.reserve(clodFrame->views.size());
        for (const auto& view : clodFrame->views) {
            frame->views.push_back(vsm::FrameView{
                .id = view.id,
                .cameraBufferIndex = view.cameraBufferIndex,
                .primary = view.IsPrimary(),
                .camera = view.camera,
                .pageOffsetX = view.vsmPageOffsetX,
                .pageOffsetY = view.vsmPageOffsetY,
            });
        }
        if (const auto& published = clodFrame->shadowLights) {
            auto lights = std::make_shared<vsm::ShadowLights>();
            lights->directional.reserve(published->directional.size());
            for (const auto& light : published->directional) {
                vsm::DirectionalLight& out = lights->directional.emplace_back();
                out.direction[0] = light.direction[0];
                out.direction[1] = light.direction[1];
                out.direction[2] = light.direction[2];
                out.viewIds = light.viewIds;
            }
            lights->local.reserve(published->local.size());
            for (const auto& light : published->local) {
                lights->local.push_back(vsm::LocalLight{ .lightIndex = light.lightIndex, .firstFace = light.firstFace, .viewIds = light.viewIds });
            }
            frame->lights = std::move(lights);
        }
        return frame;
    }

    vsm::RenderSize ReadRenderSize(const org::IHostExecutionData* hostData) const override
    {
        const auto clodFrame = ReadCLodFrame(hostData);
        if (!clodFrame) {
            return {};
        }
        return { clodFrame->scalars.renderSize.width, clodFrame->scalars.renderSize.height };
    }
};

} // namespace

std::shared_ptr<const vsm::IFrameSource> MakeBrVsmFrameSource()
{
    static const auto source = std::make_shared<const BrVsmFrameSource>();
    return source;
}

} // namespace br::render
