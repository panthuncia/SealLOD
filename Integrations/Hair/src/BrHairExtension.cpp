#include "HairIntegration/BrHairExtension.h"

#include "HairIntegration/BrHairSceneSource.h"

#include "Render/PassExecutionContext.h"

#include <BasicRenderer/Extensions/RenderContext.h>
#include <BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h>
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
{
    // hair.shadows reports the shadow map's clipmap counts.
    runtime->SetShadowMapInfoSource([] {
        HairShadowMapInfo info;
        info.sunClipmaps = g_clodSkinnedShadowActiveClipmapCount.load(std::memory_order_relaxed);
        info.dynamicClipmaps = g_clodSkinnedShadowEffectiveDynamicClipmapCount.load(std::memory_order_relaxed);
        return info;
    });
}

void BrHairExtension::OnVirtualShadowCasterRegistered(const std::shared_ptr<VirtualShadowInvalidationQueue>& queue)
{
    if (!queue) {
        SetShadowInvalidationSink(nullptr);
        return;
    }
    SetShadowInvalidationSink([queue](const HairShadowInvalidation& invalidation) {
        VirtualShadowInvalidationBounds bounds;
        bounds.center = invalidation.center;
        bounds.radius = invalidation.radius;
        bounds.mobility = VirtualShadowCasterMobility::SkinnedOrDeformable;
        return queue->Enqueue(bounds);
    });
}

void BrHairExtension::GatherVirtualShadowRasterPasses(const VirtualShadowCasterBuildContext& context, VirtualShadowPassBuilder& builder)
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
