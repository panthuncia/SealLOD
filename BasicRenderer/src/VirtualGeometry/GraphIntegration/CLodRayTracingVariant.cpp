#include "VirtualGeometry/GraphIntegration/CLodRayTracingVariant.h"
#include "VirtualGeometry/RayTracing/CLodRayTracingPasses.h"
#include "Render/RenderGraph/RenderGraph.h"

#include <memory>
#include <string>
#include <utility>

#include "Runtime/Settings/SettingsManager.h"
#include "VirtualGeometry/GraphIntegration/CLodCoreExports.h"
#include "VirtualGeometry/GraphIntegration/CLodExtensionShared.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"

namespace {

// The render size the graph is built for. Passes are gathered inside a frame build, whose input holds the size its settings
// snapshot also holds as renderResolution (the renderer overrides the snapshot's copy with it), so this is the value the setting
// read returned. Outside a build, or before the build set its size, the setting as before.
DirectX::XMUINT2 BuildRenderResolution()
{
    if (const auto* build = br::render::CurrentFrameBuild()) {
        const auto& resolution = build->inputs.renderResolution;
        if (resolution.x != 0u || resolution.y != 0u) {
            return resolution;
        }
    }
    return SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();
}

} // namespace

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

    // Ray traced primary visibility writes into the opaque variant's list, which that variant put in the build's Visibility
    // outputs in its PrepareForBuild (it runs before any gather). Both variants are Visibility's.
    const auto* build = br::render::CurrentFrameBuild();
    if (inputs.scheduleRayTracedVisibility && build && build->Outputs(br::render::kVisibilityEpoch).clodPrimary.visibleClusters) {
        const auto& primary = build->Outputs(br::render::kVisibilityEpoch).clodPrimary;
        auto visibilityDesc = org::ExternalPassDesc::Compute(MakeVariantPassName(traits, "VisibilityPass"), std::make_shared<RayTracedVisibilityPass>(
            inputs.rayTracingSystem, inputs.slabResourceGroup, inputs.rayTracedVisibilityMode, primary.visibleClusters,
            primary.visibleClusterTransformIndices, primary.visibleClusterCapacity));
        visibilityDesc.At(org::ExternalInsertPoint::Before("MaterialHistogramPass"));
        outPasses.push_back(std::move(visibilityDesc));
    }

    if (inputs.rayTracedShadows) {
        const auto resolution = BuildRenderResolution();
        org::TextureDescription workingDesc;
        workingDesc.channels = 1;
        workingDesc.format = rhi::Format::R8_UNorm;
        workingDesc.hasSRV = workingDesc.hasUAV = true;
        workingDesc.imageDimensions.emplace_back(resolution.x, resolution.y, 0, 0);
        auto working = org::PixelBuffer::CreateSharedUnmaterialized(workingDesc);
        working->SetName("CLod RT sun shadow working");

        auto traceDesc = org::ExternalPassDesc::Compute(MakeVariantPassName(traits, "ShadowTracePass"), std::make_shared<RayTracedShadowPass>(
            inputs.rayTracingSystem, inputs.slabResourceGroup, working, false));
        traceDesc.At(org::ExternalInsertPoint::Before("DeferredShadingPass"));
        outPasses.push_back(std::move(traceDesc));
        auto filterDesc = org::ExternalPassDesc::Compute(MakeVariantPassName(traits, "ShadowFilterPass"), std::make_shared<RayTracedShadowPass>(
            inputs.rayTracingSystem, inputs.slabResourceGroup, working, true));
        filterDesc.At(org::ExternalInsertPoint::Before("DeferredShadingPass"));
        outPasses.push_back(std::move(filterDesc));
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
    inputs.rayTracingSystem = m_options.rayTracingSystem;
    inputs.slabResourceGroup = m_options.slabResourceGroup;
    inputs.pathTraced = m_options.pathTraced;
    inputs.scheduleRayTracedVisibility = m_options.scheduleRayTracedVisibility;
    inputs.rayTracedVisibilityMode = m_options.rayTracedVisibilityMode;
    inputs.rayTracedShadows = m_options.rayTracedShadows;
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
    auto* build = br::render::CurrentFrameBuild();
    if (!build) {
        return;
    }
    const auto& exports = build->Outputs(br::render::kVisibilityEpoch).clodCore;
    if (!exports) {
        return;
    }
    CLodRayTracingPassInputs inputs = MakePassInputs();
    inputs.visibleClusters = exports->FindBuffer(CLodCoreExportNames::RayTracingVisibleClusters);
    inputs.visibleClusterTransformIndices = exports->FindBuffer(CLodCoreExportNames::RayTracingVisibleClusterTransformIndices);
    inputs.visibleClustersCounter = exports->FindBuffer(CLodCoreExportNames::RayTracingVisibleClustersCounter);
    inputs.visibleClusterCapacity = exports->rayTracingVisibleClusterCapacity;
    // The contributor holds values only: the exports outlive this instance in the published build outputs.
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
    AppendCLodRayTracingPasses(traits, inputs, outPasses);
}
