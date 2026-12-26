#pragma once

#include <functional>
#include <optional>

#include "Runtime/GraphIntegration/NamedTexture.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "BasicRenderer/Scene/Scene.h"
#include "PostProcessing/Upscaling/UpscalingGenerationService.h"
#include "Render/PreparedPass.h"
#include "Interfaces/IDynamicDeclaredResources.h"
#include "PostProcessing/Upscaling/UpscalerReactiveMask.h"

// What the upscaler's SDK takes per run: the camera (matrices, jitter), the frame's number and elapsed time. Update writes them
// each run, and Record reads them when the pass is recorded at execution, after Update in the same run: a kept recording of
// Post records this pass again at each submission with the frame data it was prepared with (M6 step 4).
struct UpscalingRunValues {
    Components::Camera camera;
    uint64_t frameNumber = 0;
    double deltaTime = 0;
};

struct UpscalingFrameData {
    std::shared_ptr<const br::render::UpscalingGenerationService> service;
    std::shared_ptr<const UpscalingRunValues> run;
    std::shared_ptr<org::PixelBuffer> hdr;
    std::shared_ptr<org::PixelBuffer> output;
    std::shared_ptr<org::PixelBuffer> depth;
    std::shared_ptr<org::PixelBuffer> motion;
    std::shared_ptr<org::PixelBuffer> diffuseAlbedo;
    std::shared_ptr<org::PixelBuffer> specularAlbedo;
    std::shared_ptr<org::PixelBuffer> normalRoughness;
    std::shared_ptr<org::PixelBuffer> specularHitDistance;
    std::shared_ptr<org::PixelBuffer> reactiveMask; // an extension's (UpscalerReactiveMask.h), or null
    bool operator==(const UpscalingFrameData&) const = default;
};

// One texture as Declare named it: Record resolves its backing and views through these, never through the object.
struct UpscalingDeclaredTexture {
    std::optional<org::ResourceBindingToken> resource;
    std::optional<org::DeclaredViewToken> view;      // UpscalingTexture::view
    std::optional<org::DeclaredViewToken> clearView; // UpscalingTexture::clearView
};

struct UpscalingBindings {
    UpscalingDeclaredTexture hdr, output, depth, motion, diffuseAlbedo, specularAlbedo, normalRoughness, specularHitDistance, reactiveMask;
};

class UpscalingPass
    : public org::TypedRenderGraphPass<UpscalingPass, UpscalingFrameData, UpscalingBindings>, public org::IDynamicDeclaredResources {
public:
    explicit UpscalingPass(
        std::shared_ptr<const br::render::UpscalingGenerationService> service)
        : m_service(std::move(service)) {}

    // An extension gave the upscaler a reactive mask, replaced it or took it away: declare again.
    bool DeclaredResourcesChanged() const override { return m_reactiveMask != br::render::GetUpscalerReactiveMask(); }

    UpscalingBindings Declare(org::PassBuilder& builder) {
        UpscalingBindings bindings{};
        m_reactiveMask = br::render::GetUpscalerReactiveMask();
        // The SDK evaluation takes this run's values (UpscalingRunValues): recorded at execution, in a batch of its own.
        builder.RecordAtExecution();
        // Upscalers produce only the full-resolution image in mip 0. Keep the
        // interop contract explicit so it remains correct if this output is
        // replaced by an external resource with additional subresources.
        const auto upscaledHDR = Subresources(
            Builtin::PostProcessing::UpscaledHDR,
            org::Mip{ 0, 1 });
        const UpscalingMode upscalingMode = m_service->Mode();
        const rhi::Backend backend = m_service->Backend();
        const bool useDilatedMotionVectors = m_service->UsesDilatedMotionVectors();
        const auto motionVectors = useDilatedMotionVectors
            ? Builtin::Surface::DilatedMotion
            : Builtin::Surface::Motion;
        const auto read = [&builder](UpscalingDeclaredTexture& texture, const auto& resource) {
            const org::DeclaredViewToken view = builder.ShaderResource(resource).View();
            texture.resource = view.Resource();
            texture.view = view;
        };
        const auto interop = [&builder](UpscalingDeclaredTexture& texture, const auto& resource) {
            texture.resource = builder.LegacyInteropUse(resource).Resource();
        };

        if (upscalingMode == UpscalingMode::FSR3) {
            read(bindings.hdr, Builtin::Color::HDRColorTarget);
            read(bindings.motion, motionVectors);
            read(bindings.depth, Builtin::PrimaryCamera::ProjectedDepthTexture);
            if (m_reactiveMask) read(bindings.reactiveMask, m_reactiveMask);
            const org::DeclaredViewToken output = builder.UnorderedAccess(upscaledHDR).View();
            bindings.output.resource = output.Resource();
            bindings.output.view = output;
            return bindings;
        }

        if (upscalingMode == UpscalingMode::None && backend == rhi::Backend::Vulkan) {
            bindings.hdr.resource = builder.CopySource(Builtin::Color::HDRColorTarget);
            bindings.output.resource = builder.CopyDestination(upscaledHDR);
            builder.ShaderResource(
                    Builtin::Surface::Motion,
                    Builtin::PrimaryCamera::ProjectedDepthTexture);
            return bindings;
        }

        org::ResourceState vulkanStreamlineExitState{
            .access = rhi::ResourceAccessType::UnorderedAccess | rhi::ResourceAccessType::UnorderedAccessClear,
            .layout = rhi::ResourceLayout::UnorderedAccess,
            .sync = rhi::ResourceSyncState::AllShading | rhi::ResourceSyncState::ClearUnorderedAccessView };
        org::ResourceState dx12StreamlineExitState{
            .access = rhi::ResourceAccessType::Common,
            .layout = rhi::ResourceLayout::Common,
            .sync = rhi::ResourceSyncState::All };

        // TODO: Remove these backend-specific workarounds when ORG can model combined non-conflicting usages on one resource.
        if (backend == rhi::Backend::Vulkan) {
            read(bindings.hdr, Builtin::Color::HDRColorTarget);
            read(bindings.motion, motionVectors);
            read(bindings.depth, Builtin::PrimaryCamera::ProjectedDepthTexture);
            const org::DeclaredResourceUse output = builder.UnorderedAccessClear(upscaledHDR);
            bindings.output.resource = output.Resource();
            bindings.output.view = output.View(0);
            bindings.output.clearView = output.View(1);
            builder.InternalTransition(upscaledHDR, vulkanStreamlineExitState);
        }
        else {
            interop(bindings.hdr, Builtin::Color::HDRColorTarget);
            interop(bindings.motion, motionVectors);
            interop(bindings.depth, Builtin::PrimaryCamera::ProjectedDepthTexture);
            interop(bindings.output, upscaledHDR);
            builder.InternalTransition(upscaledHDR, dx12StreamlineExitState);
            // Super Resolution's bias-current-colour hint. Ray Reconstruction and no upscaling do not take it.
            if (m_reactiveMask && upscalingMode == UpscalingMode::DLSS) interop(bindings.reactiveMask, m_reactiveMask);
            if (upscalingMode == UpscalingMode::DLSSRayReconstruction) {
                interop(bindings.diffuseAlbedo, Builtin::Surface::BaseColorOpacity);
                interop(bindings.normalRoughness, Builtin::Surface::NormalRoughness);
                interop(bindings.specularAlbedo, Builtin::RayTracing::SpecularAlbedo);
                interop(bindings.specularHitDistance, Builtin::RayTracing::SpecularHitDistance);
            }
        }
        return bindings;
    }

    void Initialize() {
        m_pHDRTarget = br::render::NamedTexture::Request(*m_resourceRegistryView, Builtin::Color::HDRColorTarget);
        const bool useDilatedMotionVectors = m_service->UsesDilatedMotionVectors();
        const auto motionVectors = useDilatedMotionVectors
            ? Builtin::Surface::DilatedMotion
            : Builtin::Surface::Motion;
        m_pMotionVectors = br::render::NamedTexture::Request(*m_resourceRegistryView, motionVectors);
		m_pDepthTexture = br::render::NamedTexture::Request(*m_resourceRegistryView, Builtin::PrimaryCamera::ProjectedDepthTexture);
		m_pUpscaledHDRTarget = br::render::NamedTexture::Request(*m_resourceRegistryView, Builtin::PostProcessing::UpscaledHDR);
        if (m_service->Mode() == UpscalingMode::DLSSRayReconstruction) {
            m_pDiffuseAlbedo = br::render::NamedTexture::Request(*m_resourceRegistryView, Builtin::Surface::BaseColorOpacity);
            m_pSpecularAlbedo = br::render::NamedTexture::Request(*m_resourceRegistryView, Builtin::RayTracing::SpecularAlbedo);
            m_pNormalRoughness = br::render::NamedTexture::Request(*m_resourceRegistryView, Builtin::Surface::NormalRoughness);
            m_pSpecularHitDistance = br::render::NamedTexture::Request(*m_resourceRegistryView, Builtin::RayTracing::SpecularHitDistance);
        }
    }

    // This run's values (UpscalingRunValues). The frame number counts the graph's runs, as the preparation's does.
    void Update(const org::UpdateExecutionContext& execution) override {
        const auto* context = execution.hostData ? execution.hostData->Get<UpdateContext>() : nullptr;
        if (context) m_runValues->camera = context->primaryCamera;
        m_runValues->frameNumber = ++m_runs;
        m_runValues->deltaTime = execution.deltaTime;
    }
    // Recorded at each run, so only the service it evaluates through names its recording.
    void Revision(std::vector<uint64_t>& out) const { out.push_back(reinterpret_cast<uintptr_t>(m_service.get())); }

    UpscalingFrameData Prepare(const UpscalingBindings&, const org::PassPrepareContext&) {
        return UpscalingFrameData{
            .service = m_service,
            .run = m_runValues,
            .hdr = m_pHDRTarget.Get(),
            .output = m_pUpscaledHDRTarget.Get(),
            .depth = m_pDepthTexture.Get(),
            .motion = m_pMotionVectors.Get(),
            .diffuseAlbedo = m_pDiffuseAlbedo.Get(),
            .specularAlbedo = m_pSpecularAlbedo.Get(),
            .normalRoughness = m_pNormalRoughness.Get(),
            .specularHitDistance = m_pSpecularHitDistance.Get(),
            .reactiveMask = m_service->Mode() == UpscalingMode::DLSS || m_service->Mode() == UpscalingMode::FSR3 ? m_reactiveMask : nullptr,
        };
    }
    static void Record(const UpscalingBindings& bindings, const UpscalingFrameData& data, org::PassRecordContext& recording) {
        const auto resolve = [&recording](const UpscalingDeclaredTexture& declared, const std::shared_ptr<org::PixelBuffer>& object) {
            UpscalingTexture texture{};
            if (!object || !declared.resource) return texture;
            texture.description = object.get();
            texture.resource = recording.Resolve(*declared.resource);
            if (declared.view) texture.view = recording.View(*declared.view);
            if (declared.clearView) texture.clearView = recording.View(*declared.clearView);
            return texture;
        };
        const UpscalingInputs inputs{
            .color = resolve(bindings.hdr, data.hdr),
            .output = resolve(bindings.output, data.output),
            .depth = resolve(bindings.depth, data.depth),
            .motionVectors = resolve(bindings.motion, data.motion),
            .diffuseAlbedo = resolve(bindings.diffuseAlbedo, data.diffuseAlbedo),
            .specularAlbedo = resolve(bindings.specularAlbedo, data.specularAlbedo),
            .normalRoughness = resolve(bindings.normalRoughness, data.normalRoughness),
            .specularHitDistance = resolve(bindings.specularHitDistance, data.specularHitDistance),
            .reactiveMask = resolve(bindings.reactiveMask, data.reactiveMask),
        };
        const auto& run = *data.run;
        const bool written = data.service->Evaluate(recording.Commands(), run.camera,
            run.frameNumber, run.deltaTime, inputs);
        recording.RestoreDescriptorHeaps();
        if (!written && data.service->Backend() == rhi::Backend::D3D12 && inputs.output) {
            // FSR's output is declared as an unordered access view, the others' as legacy interop, which has no view.
            ClearOutput(recording, *bindings.output.resource, inputs.output.resource, bindings.output.view.has_value());
        }
    }

private:
    // The upscaler didn't run (UpscalingManager::HandleFailedEvaluation, EvaluateFSR3) and nothing could stand in for it: the
    // output is aliased, so black rather than whatever the memory held. After RestoreDescriptorHeaps, since the SDK may have
    // bound its own. The output is in the state its declaration gave it, common for legacy interop or unordered access, and is
    // left in it; its clear views are the declared resource's.
    static void ClearOutput(org::PassRecordContext& recording, org::ResourceBindingToken token, rhi::Resource output, bool unorderedAccess) {
        rhi::CommandList& commands = recording.Commands();
        rhi::TextureBarrier barrier{};
        barrier.texture = output.GetHandle();
        barrier.range = { 0, 1, 0, 1 };
        barrier.beforeSync = rhi::ResourceSyncState::All;
        barrier.afterSync = rhi::ResourceSyncState::ClearUnorderedAccessView;
        barrier.beforeAccess = unorderedAccess ? rhi::ResourceAccessType::UnorderedAccess : rhi::ResourceAccessType::Common;
        barrier.afterAccess = rhi::ResourceAccessType::UnorderedAccessClear;
        barrier.beforeLayout = unorderedAccess ? rhi::ResourceLayout::UnorderedAccess : rhi::ResourceLayout::Common;
        barrier.afterLayout = rhi::ResourceLayout::UnorderedAccess;
        rhi::BarrierBatch batch{};
        batch.textures = { &barrier };
        commands.Barriers(batch);
        rhi::UavClearInfo info{};
        info.resource = output;
        info.shaderVisible = recording.View(token, org::UavView{});
        info.cpuVisible = recording.View(token, org::BindlessViewRequest{ org::BindlessViewKind::NonShaderVisibleUnorderedAccess, UINT32_MAX, 0, 0 });
        commands.ClearUavFloat(info, {});
        std::swap(barrier.beforeSync, barrier.afterSync);
        barrier.afterSync = rhi::ResourceSyncState::All;
        std::swap(barrier.beforeAccess, barrier.afterAccess);
        std::swap(barrier.beforeLayout, barrier.afterLayout);
        commands.Barriers(batch);
    }

    br::render::NamedTexture m_pHDRTarget;
    br::render::NamedTexture m_pMotionVectors;
	br::render::NamedTexture m_pDepthTexture;
	br::render::NamedTexture m_pUpscaledHDRTarget;
    br::render::NamedTexture m_pDiffuseAlbedo;
    br::render::NamedTexture m_pSpecularAlbedo;
    br::render::NamedTexture m_pNormalRoughness;
    br::render::NamedTexture m_pSpecularHitDistance;
    std::shared_ptr<org::PixelBuffer> m_reactiveMask; // the one this declaration names

    std::shared_ptr<const br::render::UpscalingGenerationService> m_service;
    std::shared_ptr<UpscalingRunValues> m_runValues = std::make_shared<UpscalingRunValues>();
    uint64_t m_runs = 0;

};
