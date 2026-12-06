#include "VirtualShadows/GraphIntegration/CLodShadowVariant.h"

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

#include "Render/RenderGraph/RenderGraph.h"
#include "VirtualGeometry/GraphIntegration/CLodExtensionShared.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "VirtualShadows/CLodWriter/CLodVirtualShadowInvalidateMovedInstancesPass.h"
#include "VirtualShadows/CLodWriter/CLodVirtualShadowReportCompletionPass.h"
#include "VirtualShadows/Rasterization/RenderPasses/ReyesVirtualShadowRasterizationPass.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"

namespace {

enum class ShadowRasterPhase : uint32_t {
    Phase1 = 1u,
    Phase2 = 2u,
};

std::shared_ptr<vsm::Build> RequireVirtualShadowMap(const CLodExtensionOptions& options)
{
    if (!options.virtualShadowMap) {
        throw std::invalid_argument("CLodShadowVariant needs the build's virtual shadow map (CLodExtensionOptions::virtualShadowMap)");
    }
    return options.virtualShadowMap;
}

} // namespace

class CLodShadowVariant::VsmWriter final : public vsm::IWriter {
public:
    explicit VsmWriter(CLodShadowVariant& variant) : m_variant(variant) {}
    std::string_view Id() const noexcept override { return "CLodShadow"; }
    void GatherPreparation(const vsm::WriterContext&, vsm::PassBuilder& builder) override { m_variant.AppendMovedInstanceInvalidation(builder); }
    // CLod's culling and raster chain (CLodRasterPipeline), ahead of the other writers' by registration.
    void GatherRaster(const vsm::WriterContext&, vsm::PassBuilder& builder) override { m_variant.GatherRaster(builder); }

private:
    CLodShadowVariant& m_variant;
};

CLodShadowVariant::CLodShadowVariant(uint32_t maxVisibleClusters, CLodExtensionOptions options)
    : m_pipeline(CLodExtensionType::Shadow, maxVisibleClusters, options)
    , m_streamingEvents(options.streamingSystem, options.buildContext)
    , m_vsm(RequireVirtualShadowMap(options))
{
    // The pipeline's buffers, then the variant's (the VSM's are made by the build on first use), then the usage hints.
    ConfigureSettings();
    InitializeResources();
    m_pipeline.SetVirtualShadowTargets(MakeVirtualShadowTargets());
    m_pipeline.TagResourceUsages();
    TagResourceUsages();
    // The first writer of the build, ahead of those the host's recipe extensions add when they are made.
    if (const auto& writers = m_vsm->Options().writers) {
        m_vsmWriter = std::make_unique<VsmWriter>(*this);
        writers->Register(*m_vsmWriter);
    }
}

std::shared_ptr<const clod::ICLodInstanceChanges> CLodShadowVariant::MovedShadowCasters() const
{
    // The build's (made once on the host's render thread). Without one in the build's context, the host's default, which builds
    // its query here and so needs the render thread.
    if (const auto& context = m_pipeline.Options().buildContext; context && context->InBuild()) {
        if (const auto& moved = context->GetInputs().movedShadowCasters) {
            return moved;
        }
    }
    return br::render::CLodDefaultMovedShadowCasters();
}

void CLodShadowVariant::AppendMovedInstanceInvalidation(vsm::PassBuilder& builder)
{
    const vsm::FrameResources& vsm = m_vsm->Resources();
    builder.Add(org::ExternalPassDesc::Compute(
        MakeVariantPassName(GetVariantTraits(CLodExtensionType::Shadow), "VirtualShadowInvalidateMovedInstancesPass"),
        std::make_shared<CLodVirtualShadowInvalidateMovedInstancesPass>(
            m_invalidationInputsBuffer,
            m_invalidationCountBuffer,
            m_invalidatedInstancesBitsetBuffer,
            vsm.clipmapInfo,
            vsm.pageTable,
            vsm.dirtyPageFlags,
            vsm.pageMetadata,
            vsm.directionalPageViewInfo,
            vsm.stats,
            MovedShadowCasters())));
}

CLodShadowVariant::~CLodShadowVariant() = default;

void CLodShadowVariant::PrepareForBuild(org::RenderGraph& rg)
{
    m_graph = &rg;
    // Before any gather: the streaming readback (the streaming tail's gather) copies the fallback dependency list.
    const vsm::FrameResources& vsm = m_vsm->Resources();
    m_streamingEvents.PublishShadowResources(CLodVirtualShadowStreamingResources{
        .upgradeUploadBuffers = vsm.upgradeUploadBuffers,
        .fallbackDependencies = vsm.predictedPages,
        .fallbackDependencyCount = vsm.predictedPageCount,
    });
}

void CLodShadowVariant::GatherStructuralPasses(org::RenderGraph&, std::vector<org::ExternalPassDesc>&)
{
    // Every pass of the variant is the VSM's to gather: the moved-instance invalidation as the writer's preparation, the culling
    // and raster chain as its raster (GatherRaster).
}

void CLodShadowVariant::GatherRaster(vsm::PassBuilder& builder)
{
    if (!m_graph) {
        throw std::logic_error("CLodShadowVariant gathered its raster passes before the graph prepared it");
    }
    // The chain starts after the builder's point (AppendPrelude) and ends with the completion report (AppendStructuralTail).
    m_rasterStartPass = builder.LastPassName();
    m_lastRasterPass.clear();
    std::vector<org::ExternalPassDesc> passes;
    m_pipeline.GatherStructuralPasses(*m_graph, *this, passes);
    builder.AddOrdered(std::move(passes), m_lastRasterPass);
}

CLodVirtualShadowTargets CLodShadowVariant::MakeVirtualShadowTargets() const
{
    const vsm::FrameResources& vsm = m_vsm->Resources();
    CLodVirtualShadowTargets targets;
    targets.pageTable = vsm.pageTable;
    targets.physicalPages = vsm.physicalPages;
    targets.staticPhysicalPages = vsm.staticPhysicalPages;
    targets.dirtyPageHierarchy = vsm.dirtyPageHierarchy;
    targets.clipmapInfo = vsm.clipmapInfo;
    targets.stats = vsm.stats;
    targets.activeBlockMetadata = vsm.activeBlockMetadata;
    targets.dynamicActiveBlockMetadata = vsm.dynamicActiveBlockMetadata;
    targets.blockClusterCoverage = m_shadowBlockClusterCoverageBuffer;
    targets.receiverSubpageMask = vsm.receiverSubpageMask;
    targets.predictiveInvalidationCandidates = vsm.predictiveCandidates;
    targets.predictiveInvalidationCandidateCount = vsm.predictiveCandidateCount;
    targets.invalidationCount = m_invalidationCountBuffer;
    targets.invalidatedInstancesBitset = m_invalidatedInstancesBitsetBuffer;
    targets.expandedVisibleClustersSw = m_vsmExpandedVisibleClustersBufferSw;
    targets.expandedVisibleClusterTransformIndicesSw = m_vsmExpandedVisibleClusterTransformIndicesBufferSw;
    targets.expandedRecordCapacity = m_shadowExpandedRecordCapacity;
    return targets;
}

std::string CLodShadowVariant::AppendFineRasterPassForPhase(
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    std::vector<org::ExternalPassDesc>& outPasses,
    uint32_t phaseIndex)
{
    if (traits.type != CLodExtensionType::Shadow) {
        return {};
    }

    const vsm::FrameResources& vsm = m_vsm->Resources();
    const ShadowRasterPhase phase = static_cast<ShadowRasterPhase>(phaseIndex);
    const bool isPhase2 = phase == ShadowRasterPhase::Phase2;
    const auto phaseSuffix = isPhase2 ? "2" : "1";
    const std::string reyesShadowRasterPassName = MakeVariantPassName(
        traits,
        std::string("ReyesVirtualShadowRasterPass") + phaseSuffix);
    outPasses.push_back(
        org::ExternalPassDesc::Compute(
            reyesShadowRasterPassName,
            std::make_shared<ReyesVirtualShadowRasterizationPass>(
                m_pipeline.Resources().m_visibleClustersBuffer,
                m_pipeline.Resources().m_visibleClusterTransformIndicesBuffer,
                m_pipeline.Resources().m_reyesDiceQueueBuffer,
                m_pipeline.Resources().m_reyesDiceQueueCounterBuffer,
                isPhase2 ? m_pipeline.Resources().m_reyesRasterWorkBufferPhase2 : m_pipeline.Resources().m_reyesRasterWorkBuffer,
                isPhase2 ? m_pipeline.Resources().m_reyesRasterWorkCounterBufferPhase2 : m_pipeline.Resources().m_reyesRasterWorkCounterBuffer,
                m_pipeline.Resources().m_reyesTessTableConfigsBuffer,
                m_pipeline.Resources().m_reyesTessTableVerticesBuffer,
                m_pipeline.Resources().m_reyesTessTableTrianglesBuffer,
                isPhase2 ? m_pipeline.Resources().m_reyesRasterWorkIndirectArgsBufferPhase2 : m_pipeline.Resources().m_reyesRasterWorkIndirectArgsBuffer,
                isPhase2 ? m_pipeline.Resources().m_reyesTelemetryBufferPhase2 : m_pipeline.Resources().m_reyesTelemetryBufferPhase1,
                vsm.pageTable,
                vsm.staticPhysicalPages,
                vsm.physicalPages,
                vsm.clipmapInfo,
                slabGroup,
                MakeVariantResourceName(
                    traits,
                    isPhase2
                        ? "Reyes Virtual Shadow View Raster Info Buffer Phase2"
                        : "Reyes Virtual Shadow View Raster Info Buffer"),
                static_cast<uint32_t>(phase))));

    return reyesShadowRasterPassName;
}

void CLodShadowVariant::ConfigureSettings()
{
    m_shadowComputeClusterCapacity =
        CLodVirtualShadowGetConfiguredComputeClusterCapacity(m_pipeline.MaxVisibleClusters());
    const uint64_t budgetedExpandedRecordCapacity =
        static_cast<uint64_t>(m_shadowComputeClusterCapacity) *
        static_cast<uint64_t>(CLodVirtualShadowExpandedRecordCapacityMultiplier);
    m_shadowExpandedRecordCapacity = static_cast<uint32_t>(
        std::max<uint64_t>(
            1u,
            std::min({
                budgetedExpandedRecordCapacity,
                static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) })));
}

std::string CLodShadowVariant::AppendPrelude(const CLodVariantTraits&, std::vector<org::ExternalPassDesc>&)
{
    // Page management is the VSM extension's; phase-1 culling follows the point the writer's raster starts from.
    return m_rasterStartPass;
}

void CLodShadowVariant::AppendStructuralTail(
    const CLodVariantTraits& traits,
    std::vector<org::ExternalPassDesc>& outPasses,
    const std::string& shadowClearDirtyBitsAfterPassName,
    bool reyesQueuesResetEachFrame)
{
    if (traits.type != CLodExtensionType::Shadow || shadowClearDirtyBitsAfterPassName.empty()) {
        return;
    }

    // Whether CLod's shadow work all ran this frame, into the VSM's writers-incomplete flag. The VSM extension's writer raster
    // passes and tail follow it.
    const std::string reportPassName = MakeVariantPassName(traits, "VirtualShadowReportCompletionPass");
    auto reportPass = org::ExternalPassDesc::Compute(
        reportPassName,
        std::make_shared<CLodVirtualShadowReportCompletionPass>(
            m_pipeline.Resources().m_occlusionReplayStateBuffer,
            reyesQueuesResetEachFrame
                ? std::array<std::shared_ptr<org::Buffer>, 3>{m_pipeline.Resources().m_reyesSplitQueueOverflowBufferA,
                      m_pipeline.Resources().m_reyesSplitQueueOverflowBufferB, m_pipeline.Resources().m_reyesDiceQueueOverflowBuffer}
                : std::array<std::shared_ptr<org::Buffer>, 3>{},
            m_vsm->Resources().writersIncomplete));
    reportPass.At(org::ExternalInsertPoint::After(shadowClearDirtyBitsAfterPassName));
    outPasses.push_back(std::move(reportPass));
    m_lastRasterPass = reportPassName;
}

std::string CLodShadowVariant::AppendReyesRasterPasses(
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    uint32_t phaseIndex,
    std::vector<org::ExternalPassDesc>& outPasses)
{
    return AppendFineRasterPassForPhase(traits, slabGroup, outPasses, phaseIndex);
}

void CLodShadowVariant::InitializeResources()
{
    const auto& traits = GetVariantTraits(m_pipeline.Type());
    const uint32_t vsmExpandedRecordCapacity = m_shadowExpandedRecordCapacity;
    clod::CLodBuildContext* const diagnostics = m_pipeline.Options().buildContext.get();

    m_invalidationInputsBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMaxInvalidationInputs, sizeof(CLodVirtualShadowInvalidationInput), false, false, false);
    m_invalidationInputsBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Invalidation Inputs Buffer"));
    PublishCLodResource<CLodVirtualShadowInvalidationInputsTag>(diagnostics, traits, m_invalidationInputsBuffer);

    m_invalidationCountBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), false, false, false);
    m_invalidationCountBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Invalidation Count Buffer"));
    PublishCLodResource<CLodVirtualShadowInvalidationCountTag>(diagnostics, traits, m_invalidationCountBuffer);

    m_invalidatedInstancesBitsetBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodVirtualShadowMovedInstanceBitWordCount(), sizeof(uint32_t), false, false, false);
    m_invalidatedInstancesBitsetBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Invalidated Instances Bitset Buffer"));

    m_shadowBlockClusterCoverageBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        m_shadowComputeClusterCapacity,
        sizeof(uint32_t),
        true,
        false,
        false,
        false);
    m_shadowBlockClusterCoverageBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Block Cluster Coverage Buffer"));

    m_vsmExpandedVisibleClustersBuffer = CreateAliasedUnmaterializedRawBuffer(
        static_cast<uint64_t>(vsmExpandedRecordCapacity) * PackedVisibleClusterStrideBytes,
        true,
        false);
    m_vsmExpandedVisibleClustersBuffer->SetName(MakeVariantResourceName(traits, "Virtual Shadow Expanded Visible Clusters Buffer"));

    m_vsmExpandedVisibleClustersBufferSw = m_vsmExpandedVisibleClustersBuffer;

    m_vsmExpandedVisibleClusterTransformIndicesBufferSw = CreateAliasedUnmaterializedStructuredBuffer(
        vsmExpandedRecordCapacity,
        CLodVisibleClusterSideBandStride,
        true,
        false,
        false,
        true);
    m_vsmExpandedVisibleClusterTransformIndicesBufferSw->SetName(MakeVariantResourceName(traits, "Virtual Shadow Expanded Visible Cluster Transform Indices Buffer SW"));
}

void CLodShadowVariant::TagResourceUsages()
{
    for (const auto* buffer : {&m_invalidationInputsBuffer, &m_invalidationCountBuffer, &m_invalidatedInstancesBitsetBuffer,
             &m_shadowBlockClusterCoverageBuffer, &m_vsmExpandedVisibleClustersBuffer,
             &m_vsmExpandedVisibleClustersBufferSw, &m_vsmExpandedVisibleClusterTransformIndicesBufferSw}) {
        if (*buffer) {
            org::memory::SetResourceUsageHint(**buffer, "Cluster LOD virtual shadow maps");
        }
    }
}
