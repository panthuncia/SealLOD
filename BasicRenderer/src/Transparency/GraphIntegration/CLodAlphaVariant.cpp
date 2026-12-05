#include "Transparency/GraphIntegration/CLodAlphaVariant.h"

#include <algorithm>
#include <string_view>
#include <unordered_set>

#include <DirectXMath.h>

#include "BasicRenderer/Extensions/Transparency/OitAnchors.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "VirtualGeometry/GraphIntegration/CLodExtensionShared.h"
#include "VirtualGeometry/Rasterization/RenderPasses/ClearDeepVisibilityPass.h"
#include "VirtualGeometry/Rasterization/RenderPasses/ClusterRasterizationPass.h"
#include "VirtualGeometry/Rasterization/RenderPasses/DeepVisibilityResolvePass.h"
#include "VirtualGeometry/Reyes/RenderPasses/ReyesDeepVisibilityRasterizationPass.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "BasicRenderer/Pipeline/RenderPhase.h"
#include "Resources/PixelBuffer.h"

namespace {

// The transparent raster passes CLod places in the transparency module's phases (OitAnchors.h).
constexpr std::string_view kTransparentExtinctionOccupancyPassName = "TransparentExtinctionOccupancyPass";
constexpr std::string_view kTransparentExtinctionCapturePassName = "TransparentExtinctionCapturePass";
constexpr std::string_view kTransparentVBOITShadePassName = "TransparentVBOITShadePass";

} // namespace

org::ExternalInsertPoint CLodAlphaVariant::TransparentTailInsertPoint()
{
    auto insertPoint = org::ExternalInsertPoint::After("LightCullingPass");
    insertPoint.after.push_back("CLodShadow::VirtualShadowClearDirtyBitsPass");
    insertPoint.before.push_back("Screen-Space Reflections Pass");
    insertPoint.before.push_back("UpscalingPass");
    insertPoint.before.push_back("luminanceHistogramPass");
    return insertPoint;
}

org::ExternalInsertPoint CLodAlphaVariant::TransparentCompositeInsertPoint()
{
    auto insertPoint = org::ExternalInsertPoint::After("Specular IBL & SSR Composite Pass");
    insertPoint.after.push_back("SkyboxPass");
    insertPoint.after.push_back("Screen-Space Reflections Pass");
    insertPoint.before.push_back("DebugGridPass");
    insertPoint.before.push_back("UpscalingPass");
    insertPoint.before.push_back("luminanceHistogramPass");
    insertPoint.before.push_back("TonemappingPass");
    return insertPoint;
}

CLodAlphaVariant::CLodAlphaVariant(uint32_t maxVisibleClusters, CLodExtensionOptions options)
    : m_pipeline(CLodExtensionType::AlphaBlend, maxVisibleClusters, std::move(options))
{
    // The pipeline's buffers, then the deep visibility buffers, then the usage hints. AVBOIT's resources are the transparency
    // module's (OitAvboitExtension).
    InitializeDeepVisibilityResources();
    m_pipeline.TagResourceUsages();
    TagResourceUsages();
}

CLodAlphaVariant::~CLodAlphaVariant() = default;

void CLodAlphaVariant::GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses)
{
    m_pipeline.GatherStructuralPasses(rg, *this, outPasses);
}

void CLodAlphaVariant::InitializeDeepVisibilityResources()
{
    const auto& traits = GetVariantTraits(m_pipeline.Type());
    if (traits.rasterOutputKind != CLodRasterOutputKind::DeepVisibility) {
        return;
    }


    m_deepVisibilityNodesBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        1,
        sizeof(CLodDeepVisibilityNode),
        true,
        false,
        false,
        true);
    m_deepVisibilityNodesBuffer->SetName(MakeVariantResourceName(traits, "Deep Visibility Nodes Buffer"));

    m_deepVisibilityCounterBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false, true);
    m_deepVisibilityCounterBuffer->SetName(MakeVariantResourceName(traits, "Deep Visibility Counter Buffer"));
    PublishCLodResource<CLodDeepVisibilityCounterTag>(m_pipeline.Options().buildContext.get(), traits, m_deepVisibilityCounterBuffer);

    m_deepVisibilityOverflowCounterBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false, true);
    m_deepVisibilityOverflowCounterBuffer->SetName(MakeVariantResourceName(traits, "Deep Visibility Overflow Counter Buffer"));
    PublishCLodResource<CLodDeepVisibilityOverflowCounterTag>(m_pipeline.Options().buildContext.get(), traits, m_deepVisibilityOverflowCounterBuffer);

    m_deepVisibilityStatsBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        1,
        sizeof(CLodDeepVisibilityStats),
        true,
        false,
        true,
        true);
    m_deepVisibilityStatsBuffer->SetName(MakeVariantResourceName(traits, "Deep Visibility Stats Buffer"));
    PublishCLodResource<CLodDeepVisibilityStatsTag>(m_pipeline.Options().buildContext.get(), traits, m_deepVisibilityStatsBuffer);
}

void CLodAlphaVariant::TagResourceUsages()
{
    auto tagBufferUsage = [](const std::shared_ptr<org::Buffer>& buffer, std::string_view usage) {
        if (buffer) {
            org::memory::SetResourceUsageHint(*buffer, std::string(usage));
        }
    };

    tagBufferUsage(m_deepVisibilityNodesBuffer, "Cluster LOD deep visibility");
    tagBufferUsage(m_deepVisibilityCounterBuffer, "Cluster LOD deep visibility");
    tagBufferUsage(m_deepVisibilityOverflowCounterBuffer, "Cluster LOD deep visibility");
    tagBufferUsage(m_deepVisibilityStatsBuffer, "Cluster LOD deep visibility");
}

void CLodAlphaVariant::AppendSinglePassPasses(
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    const RenderPhase& renderPhase,
    bool useAVBOIT,
    bool useReyesForThisVariant,
    bool disableReyesTessellation,
    std::vector<org::ExternalPassDesc>& outPasses)
{
    if (traits.type != CLodExtensionType::AlphaBlend) {
        return;
    }

    // AVBOIT: the transparency module (OitAvboitExtension) runs the screen-space passes and owns the resources; CLod's three
    // raster passes go into its phases (OitAnchors.h) and declare its resources by name (ClusterRasterizationPass).
    const auto rasterPass = [&](std::string_view name, CLodRasterOutputKind outputKind) {
        ClusterRasterizationPassInputs inputs;
        inputs.clearGbuffer = false;
        inputs.wireframe = false;
        inputs.renderPhase = renderPhase;
        inputs.outputKind = outputKind;
        auto desc = org::ExternalPassDesc::Render(
            MakeVariantPassName(traits, name),
            std::make_shared<ClusterRasterizationPass>(
                inputs,
                m_pipeline.Resources().m_compactedVisibleClustersBuffer,
                m_pipeline.Resources().m_compactedVisibleClusterTransformIndicesBuffer,
                m_pipeline.Resources().m_rasterBucketsHistogramBuffer,
                m_pipeline.Resources().m_rasterBucketsIndirectArgsBuffer,
                m_pipeline.Resources().m_sortedToUnsortedMappingBuffer,
                nullptr,
                nullptr,
                nullptr,
                m_pipeline.Resources().m_visibleClustersBuffer,
                slabGroup));
        desc.GeometryPass();
        return desc;
    };

    if (useAVBOIT) {
        auto occupancyPassDesc = rasterPass(kTransparentExtinctionOccupancyPassName, CLodRasterOutputKind::AVBOITOccupancy);
        occupancyPassDesc.At(org::ExternalInsertPoint::Between(std::string(oit::kOccupancyBegin), std::string(oit::kOccupancyEnd)));
        outPasses.push_back(std::move(occupancyPassDesc));

        auto capturePassDesc = rasterPass(kTransparentExtinctionCapturePassName, CLodRasterOutputKind::AVBOIT);
        capturePassDesc.At(org::ExternalInsertPoint::Between(std::string(oit::kCaptureBegin), std::string(oit::kCaptureEnd)));
        outPasses.push_back(std::move(capturePassDesc));

        // The host's tail as well: the resolve runs after the screen-space reflections, the shading before them.
        auto shadePassDesc = rasterPass(kTransparentVBOITShadePassName, CLodRasterOutputKind::AVBOITShading);
        auto shadeInsertPoint = TransparentTailInsertPoint();
        shadeInsertPoint.after.push_back(std::string(oit::kShadeBegin));
        shadeInsertPoint.before.push_back(std::string(oit::kShadeEnd));
        shadePassDesc.At(std::move(shadeInsertPoint));
        outPasses.push_back(std::move(shadePassDesc));
        return;
    }

    outPasses.push_back(
        org::ExternalPassDesc::Render(
            MakeVariantPassName(traits, "ClearDeepVisibilityPass"),
            std::make_shared<ClearDeepVisibilityPass>(
                m_deepVisibilityCounterBuffer,
                m_deepVisibilityOverflowCounterBuffer,
                m_deepVisibilityStatsBuffer)));

    if (useReyesForThisVariant) {
        outPasses.push_back(
            org::ExternalPassDesc::Compute(
                MakeVariantPassName(traits, "ReyesPatchRasterPass1"),
                std::make_shared<ReyesDeepVisibilityRasterizationPass>(
                    m_pipeline.Resources().m_visibleClustersBuffer,
                    m_pipeline.Resources().m_visibleClusterTransformIndicesBuffer,
                    m_pipeline.Resources().m_reyesDiceQueueBuffer,
                    m_pipeline.Resources().m_reyesDiceQueueCounterBuffer,
                    m_pipeline.Resources().m_reyesRasterWorkBuffer,
                    m_pipeline.Resources().m_reyesRasterWorkCounterBuffer,
                    m_pipeline.Resources().m_reyesTessTableConfigsBuffer,
                    m_pipeline.Resources().m_reyesTessTableVerticesBuffer,
                    m_pipeline.Resources().m_reyesTessTableTrianglesBuffer,
                    m_pipeline.Resources().m_reyesRasterWorkIndirectArgsBuffer,
                    m_pipeline.Resources().m_reyesTelemetryBufferPhase1,
                    m_deepVisibilityNodesBuffer,
                    m_deepVisibilityCounterBuffer,
                    m_deepVisibilityOverflowCounterBuffer,
                    slabGroup,
                    MakeVariantResourceName(traits, "Reyes Deep Visibility View Raster Info Buffer"),
                    CLodReyesPatchVisibilityIndexBase(m_pipeline.Resources().m_visibleClusterCapacity))));
    }

    ClusterRasterizationPassInputs rasterizePassInputs;
    rasterizePassInputs.clearGbuffer = false;
    rasterizePassInputs.wireframe = false;
    rasterizePassInputs.renderPhase = renderPhase;
    rasterizePassInputs.outputKind = traits.rasterOutputKind;
    auto rasterizeDeepVisibilityPassDesc = org::ExternalPassDesc::Render(
        MakeVariantPassName(traits, "RasterizeClustersPass1"),
        std::make_shared<ClusterRasterizationPass>(
            rasterizePassInputs,
            m_pipeline.Resources().m_compactedVisibleClustersBuffer,
            m_pipeline.Resources().m_compactedVisibleClusterTransformIndicesBuffer,
            m_pipeline.Resources().m_rasterBucketsHistogramBuffer,
            m_pipeline.Resources().m_rasterBucketsIndirectArgsBuffer,
            m_pipeline.Resources().m_sortedToUnsortedMappingBuffer,
            m_deepVisibilityNodesBuffer,
            m_deepVisibilityCounterBuffer,
            m_deepVisibilityOverflowCounterBuffer,
            nullptr,
            slabGroup));
    rasterizeDeepVisibilityPassDesc.GeometryPass();
    outPasses.push_back(std::move(rasterizeDeepVisibilityPassDesc));

    auto resolveDeepVisibilityPassDesc = org::ExternalPassDesc::Compute(
        MakeVariantPassName(traits, "DeepVisibilityResolvePass"),
        std::make_shared<DeepVisibilityResolvePass>(
            m_pipeline.Resources().m_visibleClustersBuffer,
            disableReyesTessellation ? nullptr : m_pipeline.Resources().m_reyesDiceQueueBuffer,
            disableReyesTessellation ? nullptr : m_pipeline.Resources().m_reyesTessTableConfigsBuffer,
            disableReyesTessellation ? nullptr : m_pipeline.Resources().m_reyesTessTableVerticesBuffer,
            disableReyesTessellation ? nullptr : m_pipeline.Resources().m_reyesTessTableTrianglesBuffer,
            m_deepVisibilityNodesBuffer,
            m_deepVisibilityCounterBuffer,
            m_deepVisibilityOverflowCounterBuffer,
            m_deepVisibilityStatsBuffer,
            CLodReyesPatchVisibilityIndexBase(m_pipeline.Resources().m_visibleClusterCapacity)));
    resolveDeepVisibilityPassDesc.At(TransparentCompositeInsertPoint());
    outPasses.push_back(std::move(resolveDeepVisibilityPassDesc));
}
