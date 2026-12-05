#include "VirtualGeometry/GraphIntegration/CLodRayTracingVariant.h"
#include "VirtualGeometry/RayTracing/CLodRayTracingPasses.h"
#include "Render/RenderGraph/RenderGraph.h"

#include <memory>
#include <string>
#include <utility>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodBuildContext.h"
#include "VirtualGeometry/GraphIntegration/CLodCoreExports.h"
#include "VirtualGeometry/GraphIntegration/CLodExtensionShared.h"
#include "Resources/Buffers/Buffer.h"

void AppendCLodRayTracingPasses(
    const CLodVariantTraits& traits, const CLodRayTracingPassInputs& inputs, std::vector<org::ExternalPassDesc>& outPasses)
{
    // The scene build's three stages, one after another: each one's scratch is live only in its pass, so they share it. Kept
    // (CLodRayTracingSceneRecordingMode), the micromap uploads come first and the readback last, in passes recorded at execution.
    std::string previous = MakeVariantPassName(traits, "HierarchicalCullingPass1");
    const auto mode = CLodRayTracingSceneRecordingMode();
    const auto append = [&](const char* name, std::shared_ptr<org::RenderPass> pass) {
        const std::string passName = MakeVariantPassName(traits, name);
        auto sceneDesc = org::ExternalPassDesc::Compute(passName, std::move(pass));
        auto sceneInsertPoint = org::ExternalInsertPoint::After(previous);
        if (inputs.pathTraced) {
            sceneInsertPoint.AlsoBefore("PathTraceArgsPass");
        }
        sceneDesc.At(std::move(sceneInsertPoint));
        outPasses.push_back(std::move(sceneDesc));
        previous = passName;
    };
    if (mode == CLodRayTracingSceneRecording::Kept) append("SceneOmmPass", std::make_shared<CLodRayTracingSceneOmmPass>(inputs.rayTracingSystem));
    for (const auto& [stage, name] : { std::pair{ CLodRayTracingSceneStage::Clas, "SceneClasPass" },
             std::pair{ CLodRayTracingSceneStage::Blas, "SceneBlasPass" }, std::pair{ CLodRayTracingSceneStage::Tlas, "SceneTlasPass" } }) {
        const auto makeScenePass = [&]<CLodRayTracingSceneRecording Mode>() -> std::shared_ptr<org::RenderPass> {
            return std::make_shared<CLodRayTracingScenePassT<Mode>>(
                inputs.rayTracingSystem, stage, inputs.visibleClusters, inputs.visibleClusterTransformIndices,
                inputs.visibleClustersCounter, inputs.slabResourceGroup, inputs.visibleClusterCapacity);
        };
        append(name, mode == CLodRayTracingSceneRecording::Kept ? makeScenePass.template operator()<CLodRayTracingSceneRecording::Kept>()
            : mode == CLodRayTracingSceneRecording::AtExecution ? makeScenePass.template operator()<CLodRayTracingSceneRecording::AtExecution>()
            : makeScenePass.template operator()<CLodRayTracingSceneRecording::Ahead>());
    }
    if (mode == CLodRayTracingSceneRecording::Kept) append("SceneEndPass", std::make_shared<CLodRayTracingSceneEndPass>(inputs.rayTracingSystem));

    // Ray traced primary visibility writes into the opaque variant's list, which that variant put in the build's context in its
    // PrepareForBuild (it runs before any gather). Both variants are Visibility's.
    const auto* context = inputs.buildContext.get();
    if (inputs.scheduleRayTracedVisibility && context && context->InBuild() && context->primary.visibleClusters) {
        const auto& primary = context->primary;
        auto visibilityDesc = org::ExternalPassDesc::Compute(MakeVariantPassName(traits, "VisibilityPass"), std::make_shared<RayTracedVisibilityPass>(
            inputs.rayTracingSystem, inputs.slabResourceGroup, inputs.rayTracedVisibilityMode, primary.visibleClusters,
            primary.visibleClusterTransformIndices, primary.visibleClusterCapacity));
        visibilityDesc.At(org::ExternalInsertPoint::Before("MaterialHistogramPass"));
        outPasses.push_back(std::move(visibilityDesc));
    }
}

CLodRayTracingVariant::CLodRayTracingVariant(uint32_t maxVisibleClusters, CLodExtensionOptions options)
    : m_options(options)
    , m_pipeline(std::make_unique<CLodRasterPipeline>(CLodExtensionType::RayTracing, maxVisibleClusters, std::move(options)))
{
    m_pipeline->TagResourceUsages();
}

CLodRayTracingVariant::CLodRayTracingVariant(CLodExtensionOptions options)
    : m_options(std::move(options))
{
}

std::unique_ptr<CLodRayTracingVariant> CLodRayTracingVariant::OverCoreCulling(CLodExtensionOptions options)
{
    return std::unique_ptr<CLodRayTracingVariant>(new CLodRayTracingVariant(std::move(options)));
}

CLodRayTracingVariant::~CLodRayTracingVariant() = default;

CLodRayTracingPassInputs CLodRayTracingVariant::MakePassInputs() const
{
    CLodRayTracingPassInputs inputs;
    inputs.rayTracingSystem = AsCLodRayTracingSystem(m_options.rayTracingSystem);
    inputs.slabResourceGroup = m_options.slabResourceGroup;
    inputs.pathTraced = m_options.pathTraced;
    inputs.scheduleRayTracedVisibility = m_options.scheduleRayTracedVisibility;
    inputs.rayTracedVisibilityMode = m_options.rayTracedVisibilityMode;
    return inputs;
}

void CLodRayTracingVariant::PrepareForBuild(org::RenderGraph& rg)
{
    (void)rg;
    if (m_pipeline) {
        return;
    }
    // Over the core extension's culling: core's PrepareForBuild ran first and exported its ray tracing cluster list. The
    // scene build goes into core's pass list right after phase 1, where core emitted it before the split.
    const auto& context = m_options.buildContext;
    if (!context || !context->InBuild()) {
        return;
    }
    const auto& exports = context->core;
    if (!exports) {
        return;
    }
    CLodRayTracingPassInputs inputs = MakePassInputs();
    inputs.visibleClusters = exports->FindBuffer(CLodCoreExportNames::RayTracingVisibleClusters);
    inputs.visibleClusterTransformIndices = exports->FindBuffer(CLodCoreExportNames::RayTracingVisibleClusterTransformIndices);
    inputs.visibleClustersCounter = exports->FindBuffer(CLodCoreExportNames::RayTracingVisibleClustersCounter);
    inputs.visibleClusterCapacity = exports->rayTracingVisibleClusterCapacity;
    // The contributor holds values only, never the build's context (which holds the exports, and so the contributor): the exports
    // outlive this instance in the published build's context. Unified culling has no ray traced visibility pass to give it to.
    exports->SetAfterPhase1Compaction([inputs = std::move(inputs)](const CLodVariantTraits& traits, std::vector<org::ExternalPassDesc>& outPasses) {
        AppendCLodRayTracingPasses(traits, inputs, outPasses);
    });
}

void CLodRayTracingVariant::GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses)
{
    // Over the core extension's culling, every pass is in core's list.
    if (m_pipeline) {
        m_pipeline->GatherStructuralPasses(rg, *this, outPasses);
    }
}

void CLodRayTracingVariant::AppendCullOnlyTail(const CLodVariantTraits& traits, std::vector<org::ExternalPassDesc>& outPasses)
{
    // The view's own cluster list.
    const auto& resources = m_pipeline->Resources();
    CLodRayTracingPassInputs inputs = MakePassInputs();
    inputs.visibleClusters = resources.m_visibleClustersBuffer;
    inputs.visibleClusterTransformIndices = resources.m_visibleClusterTransformIndicesBuffer;
    inputs.visibleClustersCounter = resources.m_visibleClustersCounterBuffer;
    inputs.visibleClusterCapacity = resources.m_visibleClusterCapacity;
    inputs.buildContext = m_options.buildContext;
    AppendCLodRayTracingPasses(traits, inputs, outPasses);
}
