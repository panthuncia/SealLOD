#pragma once

#include <memory>
#include <string>
#include <vector>

#include "Render/RenderGraph/ModuleBindings.h"
#include "Render/RenderGraph/RenderGraphExtension.h"
namespace org { class RenderGraph; }
#include "BasicRenderer/Extensions/VirtualGeometry/CLodVisKeySpace.h"
#include "VirtualGeometry/GraphIntegration/CLodExtensionComponents.h"
#include "VirtualGeometry/GraphIntegration/CLodManifest.h"
#include "VirtualGeometry/GraphIntegration/CLodRasterPipeline.h"
#include <BasicRenderer/Extensions/ProducerPersistentState.h>
#include "VirtualGeometry/Streaming/CLodStreamingGraphBinding.h"

class CLodStreamingSystem;
struct CLodStreamingGraphBinding;
namespace clod { class CLodBuildContext; }
class CLodCoreExports;
struct CLodVariantTraits;

// CLod streaming's frame tail in one frame graph: the feedback sort and the DirectStorage launch, at the end of the graph, and
// the async uploads (on a copy queue of this graph's) and the feedback readback, submitted after the graph's execution. It runs
// in the last graph that writes the feedback (Shading's: the opaque variant that owns streaming is Visibility's, the alpha
// variant Shading's), after every other extension's passes (it is the last CLod extension), over the build's streaming binding
// or, in a build without Visibility, the attached one (both from the build's CLodBuildContext). It keeps its after-execution
// work itself (CLodStreamingTailWork).
class CLodStreamingTailExtension final : public org::IRenderGraphExtension {
public:
    CLodStreamingTailExtension(std::shared_ptr<CLodStreamingSystem> streamingSystem, std::shared_ptr<clod::CLodBuildContext> buildContext);
    // CLod as a module (CLodManifestRole::StreamingTail): no imports, it uses only CLod's own resources.
    const org::ModuleManifest* GetManifest() const override
    {
        static const org::ModuleManifest manifest = clod::MakeCLodManifest(clod::CLodManifestRole::StreamingTail);
        return &manifest;
    }
    void PrepareForBuild(org::RenderGraph& rg) override;
    void Initialize(org::RenderGraph& rg) override;
    void GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses) override;
    void AfterExecute(org::RenderGraph& rg) override;

private:
    std::shared_ptr<CLodStreamingGraphBinding> BuildBinding();

    std::shared_ptr<CLodStreamingSystem> m_streamingSystem;
    std::shared_ptr<clod::CLodBuildContext> m_buildContext;
    std::shared_ptr<CLodStreamingGraphBinding> m_binding;
    CLodStreamingTailWork m_work;
    org::QueueSlotIndex m_uploadQueueSlot{};
};

// The CLod core extension of one frame graph: culling, streaming and the visibility buffer raster of the primary view (the
// opaque variant, "CLodOpaque"). It owns streaming's per-build binding and exports its buffers and anchors to the CLod extensions
// that consume them (CLodCoreExports): clod-vsm (CLodShadowVariant), clod-transparency (CLodAlphaVariant) and clod-rt
// (CLodRayTracingVariant). The renderer makes a new instance for every graph build (Renderer::MakeFrameExtensions decides the
// options, the host's factory constructs it on the build's thread); it lives and dies with that graph. It makes all its resources
// when it is constructed, sized from the build's settings, and changes no shared state during the build: what the renderer must
// see goes into the build's context (CLodExtensionOptions::buildContext).
class CLodExtension final : public org::IRenderGraphExtension, private ICLodPipelineVariant {
public:
    explicit CLodExtension(uint32_t maxVisibleClusters, CLodExtensionOptions options = {});
    ~CLodExtension() override;

    // CLod as a module (CLodManifestRole::Core): the anchors it exports (clod::kAnchors) and its CLodIn imports.
    const org::ModuleManifest* GetManifest() const override { return &m_manifest; }
    void PrepareForBuild(org::RenderGraph& rg) override;
    void Initialize(org::RenderGraph& rg) override;
    void Shutdown(org::RenderGraph& rg) override;
    void GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses) override;
    void AfterExecute(org::RenderGraph& rg) override;

    const CLodRasterPipeline& Pipeline() const { return m_pipeline; }
    // The visibility key space of this graph's CLod: its own cluster and Reyes patch ranges, laid out from the pipeline's
    // capacities. A host reserves the ids of its other producers here (ReserveExternal).
    clod::CLodVisKeySpace& VisKeySpace() { return m_visKeySpace; }
    const clod::CLodVisKeySpace& VisKeySpace() const { return m_visKeySpace; }

private:
    // ICLodPipelineVariant: the visibility buffer's Reyes patch raster, and the passes other extensions contribute.
    std::string AppendReyesRasterPasses(
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        uint32_t phaseIndex,
        std::vector<org::ExternalPassDesc>& outPasses) override;
    void AppendAfterPhase1Compaction(const CLodVariantTraits& traits, std::vector<org::ExternalPassDesc>& outPasses) override;

    // Material evaluation reads the opaque variant's buffers through the build's context (CLodBuildContext::primary).
    void PublishPrimaryBuffersToBuild() const;
    // The exports the other CLod extensions consume, in the build's context (CLodBuildContext::core).
    void PublishExports();

    CLodRasterPipeline m_pipeline;
    org::ModuleManifest m_manifest;
    clod::CLodVisKeySpace m_visKeySpace;
    std::shared_ptr<CLodCoreExports> m_exports;
    // This graph's streaming binding: its after-frame submission is ignored unless the binding is the attached one.
    std::shared_ptr<CLodStreamingGraphBinding> m_streamingBinding;
};
