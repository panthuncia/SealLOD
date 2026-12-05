#include "VirtualGeometry/GraphIntegration/CLodExtension.h"
#include "Render/RenderGraph/RenderGraph.h"

#include <memory>
#include <string>
#include <string_view>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodBuildContext.h"
#include "VirtualGeometry/GraphIntegration/CLodCoreExports.h"
#include "VirtualGeometry/GraphIntegration/CLodManifest.h"
#include "VirtualGeometry/GraphIntegration/CLodExtensionShared.h"
#include "VirtualGeometry/GraphIntegration/CLodViewTables.h"
#include "VirtualGeometry/GraphIntegration/CLodVisibilityVariant.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodSettings.h"
#include "VirtualGeometry/Streaming/CLodStreamingSystem.h"
#include "Resources/Buffers/Buffer.h"

void CLodCoreExports::Export(std::string_view name, std::shared_ptr<org::Resource> resource)
{
    if (resource) {
        m_resources[std::string(name)] = std::move(resource);
    }
}

std::shared_ptr<org::Resource> CLodCoreExports::Find(std::string_view name) const
{
    const auto found = m_resources.find(std::string(name));
    return found == m_resources.end() ? nullptr : found->second;
}

std::shared_ptr<org::Buffer> CLodCoreExports::FindBuffer(std::string_view name) const
{
    return std::dynamic_pointer_cast<org::Buffer>(Find(name));
}

CLodExtension::CLodExtension(uint32_t maxVisibleClusters, CLodExtensionOptions options)
    : m_pipeline(CLodExtensionType::VisiblityBuffer, maxVisibleClusters, std::move(options))
    , m_manifest(clod::MakeCLodManifest(clod::CLodManifestRole::Core))
{
    // Module init: CLod's settings through the host's settings service (once per host) and its debug panels.
    br::render::RegisterCLodWithModuleHost();
    m_pipeline.TagResourceUsages();
    // Clusters write their visible-cluster index, Reyes patches the patch base (CLodReyesPatchVisibilityIndexBase, the cluster
    // capacity) plus their dice queue index. ConfigureInternal logs when those reach the external producers' ids.
    const auto& resources = m_pipeline.Resources();
    (void)m_visKeySpace.ConfigureInternal(resources.m_visibleClusterCapacity, resources.m_reyesDiceQueuePhysicalCapacity);
}

CLodExtension::~CLodExtension() = default;

void CLodExtension::PublishPrimaryBuffersToBuild() const
{
    const auto& context = m_pipeline.Options().buildContext;
    if (!context || !context->InBuild()) {
        return;
    }
    // The same buffers the directory lists under the visibility buffer type, which the renderer's pass declarations
    // used to query: the Reyes ones only while they are listed.
    const auto& resources = m_pipeline.Resources();
    auto& primary = context->primary;
    primary = {};
    primary.visibleClusters = resources.m_visibleClustersBuffer;
    primary.visibleClusterCounter = resources.m_visibleClustersCounterBuffer;
    primary.visibleClusterTransformIndices = resources.m_visibleClusterTransformIndicesBuffer;
    primary.visibleClusterCapacity = resources.m_visibleClusterCapacity;
    if (resources.m_reyesResourcesPublished) {
        primary.reyesDiceQueue = resources.m_reyesDiceQueueBuffer;
        primary.reyesTessTableConfigs = resources.m_reyesTessTableConfigsBuffer;
        primary.reyesTessTableVertices = resources.m_reyesTessTableVerticesBuffer;
        primary.reyesTessTableTriangles = resources.m_reyesTessTableTrianglesBuffer;
    }
}

void CLodExtension::PublishExports()
{
    const auto& context = m_pipeline.Options().buildContext;
    if (!context || !context->InBuild()) {
        return;
    }
    const auto& resources = m_pipeline.Resources();
    m_exports = std::make_shared<CLodCoreExports>();
    m_exports->Export(CLodCoreExportNames::VisibleClusters, resources.m_visibleClustersBuffer);
    m_exports->Export(CLodCoreExportNames::VisibleClusterTransformIndices, resources.m_visibleClusterTransformIndicesBuffer);
    m_exports->Export(CLodCoreExportNames::VisibleClustersCounter, resources.m_visibleClustersCounterBuffer);
    m_exports->visibleClusterCapacity = resources.m_visibleClusterCapacity;
    if (resources.m_rtVisibleClustersBuffer) {
        m_exports->Export(CLodCoreExportNames::RayTracingVisibleClusters, resources.m_rtVisibleClustersBuffer);
        m_exports->Export(CLodCoreExportNames::RayTracingVisibleClusterTransformIndices, resources.m_rtVisibleClusterTransformIndicesBuffer);
        m_exports->Export(CLodCoreExportNames::RayTracingVisibleClustersCounter, resources.m_rtVisibleClustersCounterBuffer);
        m_exports->rayTracingVisibleClusterCapacity = resources.m_rtVisibleClusterCapacity;
    }
    context->core = m_exports;
}

void CLodExtension::PrepareForBuild(org::RenderGraph& rg)
{
    (void)rg;
    // Runs once: the instance belongs to this graph alone. Before the other CLod extensions' PrepareForBuild, which read the
    // exports.
    PublishPrimaryBuffersToBuild();
    PublishExports();
}

void CLodExtension::Initialize(org::RenderGraph& rg)
{
    (void)rg;
    const auto& streamingSystem = m_pipeline.StreamingSystem();
    if (GetVariantTraits(m_pipeline.Type()).ownsStreaming && streamingSystem) {
        // The binding is attached after the build. Its async upload queue is the streaming tail's graph's.
        const auto& context = m_pipeline.Options().buildContext;
        if (auto* binding = BuildCLodStreamingBinding(context.get())) {
            binding->activeBranches = m_pipeline.Options().streamingActiveBranches;
            m_streamingBinding = context->Streaming();
        }
    }
}

void CLodExtension::Shutdown(org::RenderGraph& rg)
{
    // The streaming service is the renderer's and outlives this graph. Stop it only if it still runs with this graph's
    // binding (the graph went without a successor); a retired graph's binding is no longer the attached one.
    (void)rg;
    if (m_pipeline.StreamingSystem() && m_streamingBinding) {
        m_pipeline.StreamingSystem()->DetachGraph(m_streamingBinding.get());
    }
    // The converted views of the frames this graph ran keep their resources only until here (a later frame converts again).
    ReleaseCLodFrameViews();
}

void CLodExtension::GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses)
{
    m_pipeline.GatherStructuralPasses(rg, *this, outPasses);
}

void CLodExtension::AfterExecute(org::RenderGraph& rg)
{
    // Streaming's after-execution work is CLodStreamingTailExtension's.
    (void)rg;
}

std::string CLodExtension::AppendReyesRasterPasses(
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    uint32_t phaseIndex,
    std::vector<org::ExternalPassDesc>& outPasses)
{
    if (phaseIndex == 1u) {
        CLodVisibilityVariant::AppendPhase1ReyesRasterPasses(m_pipeline, traits, slabGroup, outPasses);
    }
    else {
        CLodVisibilityVariant::AppendPhase2ReyesRasterPasses(m_pipeline, traits, slabGroup, outPasses);
    }
    return {};
}

void CLodExtension::AppendAfterPhase1Compaction(const CLodVariantTraits& traits, std::vector<org::ExternalPassDesc>& outPasses)
{
    // Unified culling: the ray tracing extension builds the BVH from phase 1's ray tracing list, right after phase 1.
    if (m_exports && m_exports->AfterPhase1Compaction()) {
        m_exports->AfterPhase1Compaction()(traits, outPasses);
    }
}

CLodStreamingTailExtension::CLodStreamingTailExtension(
    std::shared_ptr<CLodStreamingSystem> streamingSystem, std::shared_ptr<clod::CLodBuildContext> buildContext)
    : m_streamingSystem(std::move(streamingSystem))
    , m_buildContext(std::move(buildContext))
{
}

std::shared_ptr<CLodStreamingGraphBinding> CLodStreamingTailExtension::BuildBinding()
{
    // The build's binding when it declares Visibility (the opaque variant made it; Visibility's graph is built first), else the
    // attached one.
    if (!m_buildContext || !m_buildContext->InBuild()) return nullptr;
    const auto& inputs = m_buildContext->GetInputs();
    if (inputs.declaresCore)
        if (auto made = m_buildContext->Streaming()) return made;
    return inputs.attachedStreaming;
}

void CLodStreamingTailExtension::PrepareForBuild(org::RenderGraph& rg)
{
    // A graph without Visibility's opaque variant (Shading's) registers the binding's buffers itself: its CLod alpha variant
    // writes the feedback by id.
    if (!m_buildContext || !m_buildContext->InBuild() || !m_streamingSystem) return;
    const auto& inputs = m_buildContext->GetInputs();
    const uint32_t host = rg.PassEpochFilter();
    if (host == inputs.untaggedGraphEpoch || (inputs.declaresCore && inputs.coreGraphEpoch == host)) return;
    m_binding = BuildBinding();
    if (m_binding) m_streamingSystem->RegisterGraphResources(rg, *m_binding);
}

void CLodStreamingTailExtension::Initialize(org::RenderGraph& rg)
{
    // The graph's queue registry has its primary queues now: the async uploads' queue, in the graph whose client submits them.
    if (m_streamingSystem) {
        m_uploadQueueSlot = rg.CreateQueue(org::QueueKind::Copy, "CLodAsyncUpload", org::QueueAutoAssignmentPolicy::ManualOnly);
    }
}

void CLodStreamingTailExtension::GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses)
{
    if (!m_streamingSystem) {
        return;
    }
    if (!m_binding) m_binding = BuildBinding();
    if (m_binding) {
        m_work = m_streamingSystem->GatherStructuralTailPasses(rg, *m_binding, outPasses);
    }
}

void CLodStreamingTailExtension::AfterExecute(org::RenderGraph& rg)
{
    // The async uploads and the feedback readback, after the graph that writes the feedback. Only while the service runs with
    // this graph's buffers.
    if (m_streamingSystem && m_binding) {
        m_streamingSystem->SubmitExternalWork(rg.GetExternalClient(), m_binding.get(), m_work, m_uploadQueueSlot);
    }
}

