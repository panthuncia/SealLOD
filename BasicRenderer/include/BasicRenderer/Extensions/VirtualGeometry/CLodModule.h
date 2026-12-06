#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <VSM/VsmFrame.h>
#include <VSM/VsmUpgrades.h>

#include <BasicRenderer/Extensions/ProducerPersistentState.h>

// What a host needs to stand CLod up in its frame graphs: the extensions it makes per build, the streaming system it keeps, the
// renderer state producers CLod publishes through and the build context's diagnostics. CLod's implementation is under
// src/VirtualGeometry, src/VirtualShadows and the transparency module's alpha variant; a host reaches it only through this header
// and the other public CLod headers beside it.
namespace org { class IRenderGraphExtension; class PixelBuffer; class Resource; class ResourceGroup; struct ExternalInsertPoint; }
namespace br::render { class AsyncStateGraph; class ICLodRayTracingSystem; }
namespace clod { class CLodBuildContext; }
class CLodStreamingSystem;
class CLodStreamingGraphBinding;
class ICLodGeometryStorage;
namespace vsm { class WriterRegistry; class State; struct Anchors; }
class VirtualShadowMapBuild;

// What one frame build's virtual shadow map is made from.
namespace org::modules { class IModuleHost; }

struct VirtualShadowMapBuildOptions {
    // The build's writers (FrameBuildOutputs::virtualShadowCasters), besides CLod's shadow variant.
    std::shared_ptr<vsm::WriterRegistry> writers;
    // The host's persistent atlas for this build (CLodEnsureDirectionalVsmAtlas). Without one that matches the build's settings,
    // the build makes its own.
    std::shared_ptr<const ProducerPersistentState::DirectionalVsmResources> directionalVsm;
    // The host's frame: the primary camera, the shadow lights and their views (BasicRenderer: MakeBrVsmFrameSource).
    std::shared_ptr<const vsm::IFrameSource> frameSource;
    // The page upgrade requests the VSM admits (CLod streaming's: CLodVirtualShadowUpgrades). Empty: none.
    vsm::UpgradeQueue upgrades;
    // The host passes that read the shadow map this frame: the VSM's last pass runs before them.
    std::vector<std::string> receiverPasses;
    // The host whose services the VSM uses (VSM/VsmServices.h): its pipelines (required) and settings. BasicRenderer's
    // CLod module host, or its own BrModuleHost when none is set (BrVsmModuleHost).
    org::modules::IModuleHost* host = nullptr;
    // The VSM's state (VSM/VsmTypes.h), shared with its writers: the writer registry's. BasicRenderer:
    // CLodVirtualShadowDefaultState(). Without one the build makes its own.
    std::shared_ptr<vsm::State> state;
    // The build's CLod context: the diagnostics directory the VSM lists its resources in.
    std::shared_ptr<clod::CLodBuildContext> buildContext;
};

// The CLod variants, each its own extension over the shared CLod pipeline.
enum class CLodExtensionType {
    VisiblityBuffer, // The core (the host's "CLodOpaque").
    AlphaBlend,      // clod-transparency.
    Shadow,          // clod-vsm.
    RayTracing,      // clod-rt: the ray tracing view and scene build.
};

struct CLodExtensionOptions {
    bool enableReyes = true;
    bool enableVoxelRasterization = false;
    uint32_t voxelRasterWorkCapacity = 0u;
    std::shared_ptr<CLodStreamingSystem> streamingSystem;
    // On the variant that owns streaming: the CLOD_BRANCH_* its graph's views take, applied when the graph is attached.
    uint32_t streamingActiveBranches = 0u;
    // The build's caster set (FrameBuildOutputs::virtualShadowCasters): the shadow variant gathers their passes.
    std::shared_ptr<vsm::WriterRegistry> virtualShadowCasters;
    std::shared_ptr<ProducerPersistentState> persistentState;
    // The shadow variant's persistent atlas, as the host made it for this build (CLodEnsureDirectionalVsmAtlas).
    std::shared_ptr<const ProducerPersistentState::DirectionalVsmResources> directionalVsm;
    // On the shadow variant: the build's virtual shadow map (MakeVirtualShadowMapBuild), whose resources it draws into. The VSM
    // extension over the same build (MakeVirtualShadowMapExtension) runs the page management.
    std::shared_ptr<VirtualShadowMapBuild> virtualShadowMap;
    std::shared_ptr<org::ResourceGroup> slabResourceGroup;
    std::shared_ptr<br::render::ICLodRayTracingSystem> rayTracingSystem;
    // Raster leaves the draws the BVH represents to RayTracedVisibilityPass.
    bool rayTracedPrimaryVisibility = false;
    // Path tracing replaces raster: the primary variant schedules streaming only, and the RT view drives it instead.
    bool pathTraced = false;
    // On the RT view, the mode RayTracedVisibilityPass runs in, or none.
    bool scheduleRayTracedVisibility = false;
    uint32_t rayTracedVisibilityMode = 0u;
    // On the primary raster variant, with rayTracingSystem: its culling is also the ray tracing view's (CLOD_UNIFIED_RT).
    // Phase 1 writes the ray tracing view's cluster list, and the scene build follows it. No RT view variant is registered.
    bool unifiedRayTracingCulling = false;
    // The build's CLod context (CLodBuildContext.h), shared by every CLod extension of the build: the streaming binding, the core's
    // exports, the primary buffers the host reads and the diagnostics records. Null: no build (nothing is recorded, publications
    // are made at once and there is no streaming binding).
    std::shared_ptr<clod::CLodBuildContext> buildContext;
};

// The visibility buffer CLod rasterizes into, at a resolution.
std::shared_ptr<org::PixelBuffer> CreateCLodVisibilityBuffer(uint32_t width, uint32_t height);

namespace br::render {

    // ---- Extensions, one set per graph build.

    // The variant `type` over a pipeline with room for maxVisibleClusters (the ray tracing view's: CLodRayTracingLimits::maxClustersInBvh).
    std::unique_ptr<org::IRenderGraphExtension> MakeCLodExtension(CLodExtensionType type, uint32_t maxVisibleClusters, const CLodExtensionOptions& options);
    // Unified culling: clod-rt building the BVH over the core extension's phase-1 culling, with no view of its own.
    std::unique_ptr<org::IRenderGraphExtension> MakeCLodRayTracingOverCoreCulling(const CLodExtensionOptions& options);
    // Streaming's frame tail, in the last graph that writes the feedback, after every CLod variant's passes of its graph.
    std::unique_ptr<org::IRenderGraphExtension> MakeCLodStreamingTailExtension(std::shared_ptr<CLodStreamingSystem> streaming,
        std::shared_ptr<clod::CLodBuildContext> buildContext);
    // Where the alpha variant's transparent raster sits, for a transparency module that places its passes around it.
    org::ExternalInsertPoint CLodTransparentTailInsertPoint();
    org::ExternalInsertPoint CLodTransparentCompositeInsertPoint();
    // Makes the shadow variant's directional VSM atlas in `persistent` if it isn't there: the host's, shared by every graph.
    void CLodEnsureDirectionalVsmAtlas(ProducerPersistentState& persistent);
    // The passes of the VSM that the VSM's anchors stand for (vsm::Anchors), for its writers.
    vsm::Anchors CLodVirtualShadowAnchors();
    // One frame build's virtual shadow map, shared by the shadow variant (CLodExtensionOptions::virtualShadowMap) and the VSM
    // extension over it. Register the VSM extension after the shadow variant, in the same epoch.
    std::shared_ptr<VirtualShadowMapBuild> MakeVirtualShadowMapBuild(VirtualShadowMapBuildOptions options);
    std::unique_ptr<org::IRenderGraphExtension> MakeVirtualShadowMapExtension(std::shared_ptr<VirtualShadowMapBuild> build);
    // CLod streaming's page upgrade requests, for the VSM (VirtualShadowMapBuildOptions::upgrades). Empty without a system.
    vsm::UpgradeQueue CLodVirtualShadowUpgrades(const std::shared_ptr<CLodStreamingSystem>& streamingSystem);
    // Lists a resource another module made for a CLod variant in CLod's diagnostics directory, under that variant.
    void PublishCLodVariantResource(clod::CLodBuildContext* context, CLodExtensionType type, const std::shared_ptr<org::Resource>& resource);
    // Recompiles every live work graph culling pass's work graph (shader hot reload). Returns how many.
    std::size_t ReloadCLodWorkGraphs();

    // ---- Streaming: one system per renderer, attached to each build's binding (CLodBuildContext::Streaming).

    std::shared_ptr<CLodStreamingSystem> CreateCLodStreamingSystem(ICLodGeometryStorage* storage);
    // Streaming runs with the binding's graph from now; a null binding stops it.
    void AttachCLodStreamingGraph(CLodStreamingSystem& streaming, std::shared_ptr<CLodStreamingGraphBinding> binding);
    void DetachCLodStreamingGraph(CLodStreamingSystem& streaming);
    // Whether a binding has the shadow variant's buffers, and whether two bindings use the same buffers (a Visibility rebuild that
    // shares them leaves Shading's graph working).
    bool CLodStreamingBindingHasVirtualShadowResources(const CLodStreamingGraphBinding& binding);
    bool CLodStreamingBindingsShareBuffers(const CLodStreamingGraphBinding& a, const CLodStreamingGraphBinding& b);

    // ---- Renderer state CLod publishes, registered once with the host's state graph: the residency storage, then (after the host's
    // geometry buffer and static state producers) the geometry residency.
    void RegisterCLodResidencyStorageProducers(AsyncStateGraph& graph);
    void RegisterGeometryResidencyStateProducer(AsyncStateGraph& graph);

} // namespace br::render
