#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Render/RenderGraph/RenderGraphExtension.h"

namespace org { class Buffer; }
namespace org { class Resource; }
struct CLodVariantTraits;

// The names under which the CLod core extension exports its resources (CLodCoreExports).
namespace CLodCoreExportNames {
    inline constexpr std::string_view VisibleClusters = "CLodCore::VisibleClusters";
    inline constexpr std::string_view VisibleClusterTransformIndices = "CLodCore::VisibleClusterTransformIndices";
    inline constexpr std::string_view VisibleClustersCounter = "CLodCore::VisibleClustersCounter";
    // Unified culling only: the ray tracing view's cluster list that core's phase-1 culling writes.
    inline constexpr std::string_view RayTracingVisibleClusters = "CLodCore::RayTracing::VisibleClusters";
    inline constexpr std::string_view RayTracingVisibleClusterTransformIndices = "CLodCore::RayTracing::VisibleClusterTransformIndices";
    inline constexpr std::string_view RayTracingVisibleClustersCounter = "CLodCore::RayTracing::VisibleClustersCounter";
}

// The pass names the CLod extensions place passes against. Core's pipeline and streaming guarantee them.
namespace CLodCoreAnchors {
    // CLod streaming's frame head, the first CLod pass of Visibility's graph.
    inline constexpr std::string_view StreamingBeginFrame = "CLod::StreamingBeginFramePass";
    // Core's phase-1 culling.
    inline constexpr std::string_view OpaqueCullingPhase1 = "CLodOpaque::HierarchicalCullingPass1";
    // Core's last linear depth downsample, after both raster phases.
    inline constexpr std::string_view OpaqueDepthDownsamplePhase2 = "CLodOpaque::LinearDepthDownsamplePass2";
}

// What the CLod core extension of one build exports to the CLod extensions that consume it (clod-rt, clod-vsm,
// clod-transparency). Core makes it in its PrepareForBuild and records it in the build's Visibility outputs
// (FrameBuildOutputs::clodCore). The other extensions' PrepareForBuild runs after core's, so they find it there.
class CLodCoreExports {
public:
    // Passes another extension contributes to core's own pass list, at a fixed point of core's schedule. Its passes keep the
    // place in core's extension-local order they would have if core emitted them itself.
    using PassContributor = std::function<void(const CLodVariantTraits& traits, std::vector<org::ExternalPassDesc>& outPasses)>;

    void Export(std::string_view name, std::shared_ptr<org::Resource> resource);
    // Null when core did not export the name.
    std::shared_ptr<org::Resource> Find(std::string_view name) const;
    std::shared_ptr<org::Buffer> FindBuffer(std::string_view name) const;

    // The capacity of the ray tracing view's cluster list (RayTracingVisibleClusters), or 0 without unified culling.
    uint32_t rayTracingVisibleClusterCapacity = 0u;
    uint32_t visibleClusterCapacity = 0u;

    // Called right after core's phase-1 raster bucket compaction, when core's phase 1 also writes the ray tracing view's
    // cluster list (unified culling). The ray tracing extension builds the BVH there.
    void SetAfterPhase1Compaction(PassContributor contributor) { m_afterPhase1Compaction = std::move(contributor); }
    const PassContributor& AfterPhase1Compaction() const { return m_afterPhase1Compaction; }

private:
    std::unordered_map<std::string, std::shared_ptr<org::Resource>> m_resources;
    PassContributor m_afterPhase1Compaction;
};
