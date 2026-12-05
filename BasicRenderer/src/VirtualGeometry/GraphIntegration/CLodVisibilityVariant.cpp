#include "VirtualGeometry/GraphIntegration/CLodVisibilityVariant.h"

#include <memory>
#include <stdexcept>

#include "VirtualGeometry/Integration/CLodHost.h"
#include "VirtualGeometry/GraphIntegration/CLodRasterPipeline.h"
#include "VirtualGeometry/GraphIntegration/CLodExtensionShared.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "VirtualGeometry/Reyes/RenderPasses/ReyesBuildRasterWorkPass.h"
#include "VirtualGeometry/Reyes/RenderPasses/ReyesCreateDispatchArgsPass.h"
#include "VirtualGeometry/Reyes/RenderPasses/ReyesPatchRasterizationPass.h"
#include "Terrain/RenderPasses/TerrainRvtPasses.h"

void CLodVisibilityVariant::AppendPhase1ReyesRasterPasses(
    const CLodRasterPipeline& pipeline,
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    std::vector<org::ExternalPassDesc>& outPasses)
{
    AppendReyesRasterPassesForPhase(pipeline, traits, slabGroup, outPasses, 1u);
}

void CLodVisibilityVariant::AppendPhase2ReyesRasterPasses(
    const CLodRasterPipeline& pipeline,
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    std::vector<org::ExternalPassDesc>& outPasses)
{
    AppendReyesRasterPassesForPhase(pipeline, traits, slabGroup, outPasses, 2u);
}

std::string CLodVisibilityVariant::AppendPhase1FineRasterPass(
    const CLodRasterPipeline& pipeline,
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    std::vector<org::ExternalPassDesc>& outPasses)
{
    return AppendFineRasterPassForPhase(pipeline, traits, slabGroup, outPasses, 1u);
}

std::string CLodVisibilityVariant::AppendPhase2FineRasterPass(
    const CLodRasterPipeline& pipeline,
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    std::vector<org::ExternalPassDesc>& outPasses)
{
    return AppendFineRasterPassForPhase(pipeline, traits, slabGroup, outPasses, 2u);
}

void CLodVisibilityVariant::AppendReyesRasterPassesForPhase(
    const CLodRasterPipeline& pipeline,
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    std::vector<org::ExternalPassDesc>& outPasses,
    uint32_t phaseIndex)
{
    if (traits.type != CLodExtensionType::VisiblityBuffer) {
        return;
    }
    const CLodPipelineResources& resources = pipeline.Resources();

    const auto phaseSuffix = std::to_string(phaseIndex);
    auto diceQueuePhase1CountBuffer = std::shared_ptr<org::Buffer>{};
    auto diceIndirectArgsBuffer = resources.m_reyesDiceIndirectArgsBuffer;
    auto rasterWorkBuffer = resources.m_reyesRasterWorkBuffer;
    auto rasterWorkCounterBuffer = resources.m_reyesRasterWorkCounterBuffer;
    auto rasterWorkIndirectArgsBuffer = resources.m_reyesRasterWorkIndirectArgsBuffer;
    auto telemetryBuffer = resources.m_reyesTelemetryBufferPhase1;

    if (phaseIndex == 2u) {
        diceQueuePhase1CountBuffer = resources.m_reyesDiceQueuePhase1CountBuffer;
        diceIndirectArgsBuffer = resources.m_reyesDiceIndirectArgsBufferPhase2;
        rasterWorkBuffer = resources.m_reyesRasterWorkBufferPhase2;
        rasterWorkCounterBuffer = resources.m_reyesRasterWorkCounterBufferPhase2;
        rasterWorkIndirectArgsBuffer = resources.m_reyesRasterWorkIndirectArgsBufferPhase2;
        telemetryBuffer = resources.m_reyesTelemetryBufferPhase2;
    }
    else if (phaseIndex != 1u) {
        throw std::runtime_error("Unsupported CLod visibility Reyes raster phase.");
    }

    const bool enablePatchOcclusion =
        traits.usesPhase2OcclusionReplay &&
        br::render::CLodTryGetBoolSetting("enableOcclusionCulling").value() &&
        (phaseIndex == 1u || phaseIndex == 2u);
    outPasses.push_back(
        org::ExternalPassDesc::Compute(
            MakeVariantPassName(traits, std::string("ReyesBuildRasterWorkPass") + phaseSuffix),
            std::make_shared<ReyesBuildRasterWorkPass>(
                resources.m_reyesDiceQueueBuffer,
                resources.m_reyesDiceQueueCounterBuffer,
                diceQueuePhase1CountBuffer,
                resources.m_reyesTessTableConfigsBuffer,
                rasterWorkBuffer,
                rasterWorkCounterBuffer,
                diceIndirectArgsBuffer,
                telemetryBuffer,
                resources.m_reyesRasterWorkCapacity,
                phaseIndex,
                enablePatchOcclusion ? resources.m_visibleClustersBuffer : nullptr,
                enablePatchOcclusion ? resources.m_visibleClusterTransformIndicesBuffer : nullptr,
                enablePatchOcclusion,
                enablePatchOcclusion ? resources.m_reyesReplayDiceQueueBuffer : nullptr,
                enablePatchOcclusion ? resources.m_reyesReplayDiceQueueCounterBuffer : nullptr,
                enablePatchOcclusion ? resources.m_reyesReplayDiceQueueOverflowBuffer : nullptr,
                resources.m_reyesDiceQueueCapacity,
                slabGroup)));

    outPasses.push_back(
        org::ExternalPassDesc::Compute(
            MakeVariantPassName(traits, std::string("ReyesCreateRasterWorkDispatchArgsPass") + phaseSuffix),
            std::make_shared<ReyesCreateDispatchArgsPass>(
                rasterWorkCounterBuffer,
                rasterWorkIndirectArgsBuffer)));

    AppendFineRasterPassForPhase(pipeline, traits, slabGroup, outPasses, phaseIndex);
}

std::string CLodVisibilityVariant::AppendFineRasterPassForPhase(
    const CLodRasterPipeline& pipeline,
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    std::vector<org::ExternalPassDesc>& outPasses,
    uint32_t phaseIndex)
{
    if (traits.type != CLodExtensionType::VisiblityBuffer) {
        return {};
    }
    const CLodPipelineResources& resources = pipeline.Resources();

    const auto phaseSuffix = std::to_string(phaseIndex);
    const auto passName = MakeVariantPassName(traits, std::string("ReyesPatchRasterPass") + phaseSuffix);

    auto rasterWorkBuffer = resources.m_reyesRasterWorkBuffer;
    auto rasterWorkCounterBuffer = resources.m_reyesRasterWorkCounterBuffer;
    auto rasterWorkIndirectArgsBuffer = resources.m_reyesRasterWorkIndirectArgsBuffer;
    auto telemetryBuffer = resources.m_reyesTelemetryBufferPhase1;

    if (phaseIndex == 2u) {
        rasterWorkBuffer = resources.m_reyesRasterWorkBufferPhase2;
        rasterWorkCounterBuffer = resources.m_reyesRasterWorkCounterBufferPhase2;
        rasterWorkIndirectArgsBuffer = resources.m_reyesRasterWorkIndirectArgsBufferPhase2;
        telemetryBuffer = resources.m_reyesTelemetryBufferPhase2;
    }
    else if (phaseIndex != 1u) {
        throw std::runtime_error("Unsupported CLod visibility fine raster phase.");
    }

    auto rasterPassDesc = org::ExternalPassDesc::Compute(
        passName,
        std::make_shared<ReyesPatchRasterizationPass>(
                resources.m_visibleClustersBuffer,
                resources.m_visibleClusterTransformIndicesBuffer,
                resources.m_reyesDiceQueueBuffer,
                resources.m_reyesDiceQueueCounterBuffer,
                rasterWorkBuffer,
                rasterWorkCounterBuffer,
                resources.m_reyesTessTableConfigsBuffer,
                resources.m_reyesTessTableVerticesBuffer,
                resources.m_reyesTessTableTrianglesBuffer,
                rasterWorkIndirectArgsBuffer,
                telemetryBuffer,
                slabGroup,
                resources.m_visibleClusterCapacity,
                phaseIndex,
                CLodReyesPatchVisibilityIndexBase(resources.m_visibleClusterCapacity)));
    rasterPassDesc.At(org::ExternalInsertPoint::Before("MaterialHistogramPass"));
    outPasses.push_back(std::move(rasterPassDesc));

    return passName;
}
