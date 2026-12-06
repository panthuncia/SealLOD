#include "BasicRenderer/Extensions/VirtualGeometry/CLodModule.h"

#include "Render/RenderGraph/RenderGraphExtension.h"
#include "Transparency/GraphIntegration/CLodAlphaVariant.h"
#include "VirtualGeometry/Culling/RenderPasses/WorkGraphCullingPass.h"
#include "VirtualGeometry/GraphIntegration/CLodExtension.h"
#include "VirtualGeometry/GraphIntegration/CLodExtensionShared.h"
#include "VirtualGeometry/GraphIntegration/CLodRayTracingVariant.h"
#include "VirtualGeometry/Streaming/CLodStreamingSystem.h"
#include "VirtualShadows/GraphIntegration/CLodShadowVariant.h"
#include "VirtualShadows/GraphIntegration/VsmExtension.h"

namespace br::render {

    std::unique_ptr<org::IRenderGraphExtension> MakeCLodExtension(CLodExtensionType type, uint32_t maxVisibleClusters, const CLodExtensionOptions& options) {
        switch (type) {
        case CLodExtensionType::AlphaBlend:
            return std::make_unique<CLodAlphaVariant>(maxVisibleClusters, options);
        case CLodExtensionType::Shadow:
            return std::make_unique<CLodShadowVariant>(maxVisibleClusters, options);
        case CLodExtensionType::RayTracing:
            return std::make_unique<CLodRayTracingVariant>(maxVisibleClusters, options);
        default:
            return std::make_unique<CLodExtension>(maxVisibleClusters, options);
        }
    }

    std::unique_ptr<org::IRenderGraphExtension> MakeCLodRayTracingOverCoreCulling(const CLodExtensionOptions& options) {
        return CLodRayTracingVariant::OverCoreCulling(options);
    }

    std::unique_ptr<org::IRenderGraphExtension> MakeCLodStreamingTailExtension(std::shared_ptr<CLodStreamingSystem> streaming,
        std::shared_ptr<clod::CLodBuildContext> buildContext) {
        return std::make_unique<CLodStreamingTailExtension>(std::move(streaming), std::move(buildContext));
    }

    org::ExternalInsertPoint CLodTransparentTailInsertPoint() { return CLodAlphaVariant::TransparentTailInsertPoint(); }
    org::ExternalInsertPoint CLodTransparentCompositeInsertPoint() { return CLodAlphaVariant::TransparentCompositeInsertPoint(); }

    vsm::Anchors CLodVirtualShadowAnchors() { return VirtualShadowMapBuild::Anchors(); }
    std::shared_ptr<VirtualShadowMapBuild> MakeVirtualShadowMapBuild(VirtualShadowMapBuildOptions options)
    {
        return std::make_shared<VirtualShadowMapBuild>(std::move(options));
    }
    vsm::PublishResource CLodVsmDiagnosticsPublisher(std::shared_ptr<clod::CLodBuildContext> buildContext)
    {
        return [buildContext = std::move(buildContext)](const std::shared_ptr<org::Resource>& resource, vsm::DiagnosticBuffer buffer) {
            const auto& traits = GetVariantTraits(CLodExtensionType::Shadow);
            switch (buffer) {
            case vsm::DiagnosticBuffer::Stats: PublishCLodResource<CLodVirtualShadowStatsTag>(buildContext.get(), traits, resource); break;
            case vsm::DiagnosticBuffer::RuntimeState: PublishCLodResource<CLodVirtualShadowRuntimeStateTag>(buildContext.get(), traits, resource); break;
            default: PublishCLodResource(buildContext.get(), traits, resource); break;
            }
        };
    }
    std::unique_ptr<org::IRenderGraphExtension> MakeVirtualShadowMapExtension(std::shared_ptr<VirtualShadowMapBuild> build)
    {
        return std::make_unique<VsmExtension>(std::move(build));
    }
    vsm::UpgradeQueue CLodVirtualShadowUpgrades(const std::shared_ptr<CLodStreamingSystem>& streamingSystem)
    {
        return streamingSystem ? streamingSystem->GetVirtualShadowUpgradeQueue() : vsm::UpgradeQueue{};
    }

    void PublishCLodVariantResource(clod::CLodBuildContext* context, CLodExtensionType type, const std::shared_ptr<org::Resource>& resource) {
        PublishCLodResource(context, GetVariantTraits(type), resource);
    }

    std::size_t ReloadCLodWorkGraphs() { return WorkGraphCullingPass::ReloadAllWorkGraphs(); }

    std::shared_ptr<CLodStreamingSystem> CreateCLodStreamingSystem(ICLodGeometryStorage* storage) {
        auto streaming = std::make_shared<CLodStreamingSystem>();
        streaming->SetGeometryStorage(storage);
        return streaming;
    }

    void AttachCLodStreamingGraph(CLodStreamingSystem& streaming, std::shared_ptr<CLodStreamingGraphBinding> binding) {
        streaming.AttachGraph(std::move(binding));
    }

    void DetachCLodStreamingGraph(CLodStreamingSystem& streaming) { streaming.DetachGraph(); }

    bool CLodStreamingBindingHasVirtualShadowResources(const CLodStreamingGraphBinding& binding) { return binding.HasVirtualShadowResources(); }

    bool CLodStreamingBindingsShareBuffers(const CLodStreamingGraphBinding& a, const CLodStreamingGraphBinding& b) { return a.SharesBuffersWith(b); }

} // namespace br::render
