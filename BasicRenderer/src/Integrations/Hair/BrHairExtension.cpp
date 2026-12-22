#include "Integrations/Hair/BrHairExtension.h"

#include "Integrations/Hair/BrHairSceneSource.h"

#include "Render/PassExecutionContext.h"

#include <BasicRenderer/Extensions/RenderContext.h>
#include <BasicRenderer/Modules/BrModuleHost.h>
#include <BasicRenderer/Pipeline/PSOFlags.h>

#include <DirectXMath.h>

#include <atomic>
#include <cstddef>
#include <utility>

namespace br::render {

std::shared_ptr<const org::hair::HairFrame> MakeBrHairFrame(const UpdateContext& context)
{
    auto frame = std::make_shared<org::hair::HairFrame>();
    org::hair::HairHostFrame& host = frame->host;
    host.frameNumber = context.frameNumber;
    host.outputWidth = context.outputResolution.x;
    host.outputHeight = context.outputResolution.y;
    host.imageBasedLighting = (context.globalPSOFlags & PSOFlags::PSO_IMAGE_BASED_LIGHTING) != 0u;
    host.punctualLights = context.lighting.punctualLightingEnabled;

    org::hair::HairFrameInputs& inputs = frame->inputs;
    inputs.frameNumber = context.frameNumber;
    inputs.renderWidth = context.renderResolution.x;
    inputs.renderHeight = context.renderResolution.y;
    const auto& camera = context.primaryCamera.info.positionWorldSpace;
    inputs.cameraPosition = { camera.x, camera.y, camera.z };
    inputs.deltaSeconds = context.deltaTime;
    // The main view, as the select pass's frustum test reads it from the camera buffer.
    const CameraInfo& main = context.primaryCamera.info;
    DirectX::XMStoreFloat4x4(reinterpret_cast<DirectX::XMFLOAT4X4*>(inputs.mainView.view.data()), main.view);
    for (std::size_t plane = 0u; plane < inputs.mainView.planes.size(); ++plane) {
        const DirectX::XMFLOAT4& source = main.clippingPlanes[plane].plane;
        inputs.mainView.planes[plane] = { source.x, source.y, source.z, source.w };
    }
    inputs.mainView.projectionScaleX = DirectX::XMVectorGetX(main.unjitteredProjection.r[0]);
    inputs.mainView.projectionScaleY = DirectX::XMVectorGetY(main.unjitteredProjection.r[1]);
    // The transform rows this frame binds, as the renderer published them.
    inputs.objects = BrFrameObjects(context);
    return frame;
}

BrHairExtension::BrHairExtension(std::shared_ptr<org::hair::HairRuntime> runtime, org::modules::IModuleHost* host, org::hair::HairExtensionDesc desc)
    : org::hair::HairExtension(runtime, host, std::move(desc))
    , m_runtime(std::move(runtime))
    , m_frames(br::RegisterModuleFrameMaker([](const UpdateContext& context, org::modules::HostFrames& frames) {
        frames.Put<org::hair::HairFrame>(MakeBrHairFrame(context));
    }))
{}

void BrHairExtension::OnRegistered(const org::vsm::Registration& registration)
{
    // hair.shadows reports the shadow map's clipmap counts, from the VSM's state.
    if (m_runtime && registration.state) {
        m_runtime->SetShadowMapInfoSource([state = registration.state] {
            const org::vsm::FrameSnapshot frame = state->Frame();
            org::hair::HairShadowMapInfo info;
            info.sunClipmaps = frame.activeClipmapCount;
            info.dynamicClipmaps = frame.effectiveDynamicClipmapCount;
            return info;
        });
    }
    const std::shared_ptr<org::vsm::InvalidationQueue>& queue = registration.invalidationQueue;
    if (!queue) {
        SetShadowInvalidationSink(nullptr);
        return;
    }
    SetShadowInvalidationSink([queue](const org::hair::HairShadowInvalidation& invalidation) {
        org::vsm::InvalidationBounds bounds;
        bounds.center = invalidation.center;
        bounds.radius = invalidation.radius;
        bounds.mobility = org::vsm::CasterMobility::SkinnedOrDeformable;
        return queue->Enqueue(bounds);
    });
}

void BrHairExtension::GatherRaster(const org::vsm::WriterContext& context, org::vsm::PassBuilder& builder)
{
    org::hair::HairShadowTargets targets;
    targets.pageTable = context.pageTable;
    targets.staticPhysicalPages = context.staticPhysicalPages;
    targets.dynamicPhysicalPages = context.dynamicPhysicalPages;
    targets.clipmapInfo = context.clipmapInfo;
    targets.sliceCameras = context.sliceCameras;
    targets.staticActiveBlockMetadata = context.staticActiveBlockMetadata;
    targets.dynamicActiveBlockMetadata = context.dynamicActiveBlockMetadata;
    targets.statistics = context.statistics;
    GatherShadowRasterPasses(targets, [&builder](org::ExternalPassDesc pass) { builder.Add(std::move(pass)); });
}

} // namespace br::render
