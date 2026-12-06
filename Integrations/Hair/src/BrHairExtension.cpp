#include "HairIntegration/BrHairExtension.h"

#include "HairIntegration/BrHairSceneSource.h"

#include "Render/PassExecutionContext.h"

#include <BasicRenderer/Extensions/RenderContext.h>
#include <BasicRenderer/Pipeline/PSOFlags.h>

#include <DirectXMath.h>

#include <atomic>
#include <cstddef>
#include <utility>

namespace br::hair {

namespace {

HairExtensionDesc WithBrFrames(HairExtensionDesc desc)
{
    if (!desc.frames) desc.frames = std::make_shared<BrHairFrameSource>();
    return desc;
}

} // namespace

bool BrHairFrameSource::ReadFrame(const org::IHostExecutionData* hostData, HairHostFrame& out) const
{
    const auto* context = hostData ? hostData->Get<UpdateContext>() : nullptr;
    if (!context) return false;
    out.frameNumber = context->frameNumber;
    out.outputWidth = context->outputResolution.x;
    out.outputHeight = context->outputResolution.y;
    out.imageBasedLighting = (context->globalPSOFlags & PSOFlags::PSO_IMAGE_BASED_LIGHTING) != 0u;
    return true;
}

bool BrHairFrameSource::ReadFrameInputs(const org::IHostExecutionData* hostData, HairFrameInputs& out) const
{
    const auto* context = hostData ? hostData->Get<UpdateContext>() : nullptr;
    if (!context) return false;
    HairFrameInputs inputs;
    inputs.frameNumber = context->frameNumber;
    inputs.renderWidth = context->renderResolution.x;
    inputs.renderHeight = context->renderResolution.y;
    const auto& camera = context->primaryCamera.info.positionWorldSpace;
    inputs.cameraPosition = { camera.x, camera.y, camera.z };
    inputs.deltaSeconds = context->deltaTime;
    // The main view, as the select pass's frustum test reads it from the camera buffer.
    const CameraInfo& main = context->primaryCamera.info;
    DirectX::XMStoreFloat4x4(reinterpret_cast<DirectX::XMFLOAT4X4*>(inputs.mainView.view.data()), main.view);
    for (std::size_t plane = 0u; plane < inputs.mainView.planes.size(); ++plane) {
        const DirectX::XMFLOAT4& source = main.clippingPlanes[plane].plane;
        inputs.mainView.planes[plane] = { source.x, source.y, source.z, source.w };
    }
    inputs.mainView.projectionScaleX = DirectX::XMVectorGetX(main.unjitteredProjection.r[0]);
    inputs.mainView.projectionScaleY = DirectX::XMVectorGetY(main.unjitteredProjection.r[1]);
    // The transform rows this frame binds, as the renderer published them.
    inputs.objects = BrFrameObjects(*context);
    out = std::move(inputs);
    return true;
}

BrHairExtension::BrHairExtension(std::shared_ptr<HairRuntime> runtime, org::modules::IModuleHost* host, HairExtensionDesc desc)
    : HairExtension(runtime, host, WithBrFrames(std::move(desc)))
    , m_runtime(std::move(runtime))
{}

void BrHairExtension::OnRegistered(const vsm::Registration& registration)
{
    // hair.shadows reports the shadow map's clipmap counts, from the VSM's state.
    if (m_runtime && registration.state) {
        m_runtime->SetShadowMapInfoSource([state = registration.state] {
            const vsm::FrameSnapshot frame = state->Frame();
            HairShadowMapInfo info;
            info.sunClipmaps = frame.activeClipmapCount;
            info.dynamicClipmaps = frame.effectiveDynamicClipmapCount;
            return info;
        });
    }
    const std::shared_ptr<vsm::InvalidationQueue>& queue = registration.invalidationQueue;
    if (!queue) {
        SetShadowInvalidationSink(nullptr);
        return;
    }
    SetShadowInvalidationSink([queue](const HairShadowInvalidation& invalidation) {
        vsm::InvalidationBounds bounds;
        bounds.center = invalidation.center;
        bounds.radius = invalidation.radius;
        bounds.mobility = vsm::CasterMobility::SkinnedOrDeformable;
        return queue->Enqueue(bounds);
    });
}

void BrHairExtension::GatherRaster(const vsm::WriterContext& context, vsm::PassBuilder& builder)
{
    HairShadowTargets targets;
    targets.pageTable = context.pageTable;
    targets.staticPhysicalPages = context.staticPhysicalPages;
    targets.dynamicPhysicalPages = context.dynamicPhysicalPages;
    targets.clipmapInfo = context.clipmapInfo;
    targets.compactShadowCameras = context.compactShadowCameras;
    targets.staticActiveBlockMetadata = context.staticActiveBlockMetadata;
    targets.dynamicActiveBlockMetadata = context.dynamicActiveBlockMetadata;
    targets.statistics = context.statistics;
    GatherShadowRasterPasses(targets, [&builder](org::ExternalPassDesc pass) { builder.Add(std::move(pass)); });
}

} // namespace br::hair
