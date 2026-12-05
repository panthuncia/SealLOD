#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "Render/RenderGraph/RenderGraphExtension.h"
#include "VirtualGeometry/GraphIntegration/CLodManifest.h"
#include "VirtualGeometry/GraphIntegration/CLodRasterPipeline.h"
namespace org { class RenderGraph; }

namespace org { class Buffer; }
namespace org { class ResourceGroup; }
namespace br::render { class CLodRayTracingSystem; }
namespace clod { class CLodBuildContext; }
struct CLodVariantTraits;

// The cluster list the ray tracing scene build reads, and what the ray tracing passes need besides.
struct CLodRayTracingPassInputs {
    std::shared_ptr<br::render::CLodRayTracingSystem> rayTracingSystem;
    std::shared_ptr<org::ResourceGroup> slabResourceGroup;
    std::shared_ptr<org::Buffer> visibleClusters;
    std::shared_ptr<org::Buffer> visibleClusterTransformIndices;
    std::shared_ptr<org::Buffer> visibleClustersCounter;
    uint32_t visibleClusterCapacity = 0u;
    // Path tracing replaces raster: the scene build runs before the path tracer's arguments.
    bool pathTraced = false;
    // RayTracedVisibilityPass, in rayTracedVisibilityMode, into the opaque variant's cluster list.
    bool scheduleRayTracedVisibility = false;
    uint32_t rayTracedVisibilityMode = 0u;
    // The build's CLod context: ray traced primary visibility reads the opaque variant's buffers from it (CLodBuildContext::primary).
    // Null over the core's culling, whose inputs the core's exports hold (a context there would hold itself).
    std::shared_ptr<clod::CLodBuildContext> buildContext;
};

// The CLod ray tracing extension (the future clod-rt module, "CLodRayTracing"): the ray tracing scene build (CLAS, BLAS and
// TLAS, with opacity micromaps) and ray traced primary visibility. It runs in one of two ways:
// - with its own view: a cull-only CLod pipeline selects the clusters for the BVH, and the scene build follows it;
// - over the core extension's culling (unified culling): core's phase 1 writes the ray tracing cluster list, and this extension
//   contributes the scene build to core's pass list right after phase 1 (CLodCoreExports::SetAfterPhase1Compaction), so the
//   passes keep the place they had when core emitted them.
// The renderer makes a new instance for every graph build.
class CLodRayTracingVariant final : public org::IRenderGraphExtension, private ICLodPipelineVariant {
public:
    // With its own view: the cull-only pipeline over `maxVisibleClusters` (the BVH's cluster capacity).
    CLodRayTracingVariant(uint32_t maxVisibleClusters, CLodExtensionOptions options);
    // Over the core extension's culling. `options` carries the ray tracing system, the slabs and the pass switches.
    static std::unique_ptr<CLodRayTracingVariant> OverCoreCulling(CLodExtensionOptions options);
    ~CLodRayTracingVariant() override;

    // CLod as a module (CLodManifestRole::RayTracing): its CLodIn imports.
    const org::ModuleManifest* GetManifest() const override
    {
        static const org::ModuleManifest manifest = clod::MakeCLodManifest(clod::CLodManifestRole::RayTracing);
        return &manifest;
    }
    void PrepareForBuild(org::RenderGraph& rg) override;
    void GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses) override;

private:
    explicit CLodRayTracingVariant(CLodExtensionOptions options);

    // ICLodPipelineVariant: the scene build after the view's culling.
    void AppendCullOnlyTail(const CLodVariantTraits& traits, std::vector<org::ExternalPassDesc>& outPasses) override;

    CLodRayTracingPassInputs MakePassInputs() const;

    CLodExtensionOptions m_options;
    // Null over the core extension's culling.
    std::unique_ptr<CLodRasterPipeline> m_pipeline;
};

// The ray tracing passes after the culling that selected their clusters: the scene build's stages, chained after that culling's
// phase-1 pass, then ray traced primary visibility when it is on.
void AppendCLodRayTracingPasses(
    const CLodVariantTraits& traits, const CLodRayTracingPassInputs& inputs, std::vector<org::ExternalPassDesc>& outPasses);
