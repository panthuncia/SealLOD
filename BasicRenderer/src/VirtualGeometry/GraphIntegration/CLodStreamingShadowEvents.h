#pragma once

#include <memory>
#include <vector>

#include "VirtualShadows/StreamingIntegration/VirtualShadowUpgradeService.h"

namespace org { class Buffer; }
namespace clod { class CLodBuildContext; }
class CLodStreamingSystem;

// What a virtual shadow map consumer hands CLod streaming for one graph build.
struct CLodVirtualShadowStreamingResources {
    // The upload slots streaming writes page upgrades into.
    std::vector<std::shared_ptr<org::Buffer>> upgradeUploadBuffers;
    // The pages drawn with fallback geometry this frame, which streaming's readback copies back.
    std::shared_ptr<org::Buffer> fallbackDependencies;
    std::shared_ptr<org::Buffer> fallbackDependencyCount;
};

// The event channel between CLod streaming and a virtual shadow map consumer (the clod-vsm extension). Core owns it. The
// consumer subscribes by making one over the renderer's streaming service. Without a service, both directions do nothing.
//
// - Shadow side to streaming: each build, the consumer publishes its upload slots and fallback dependency list. They go into
//   the build's streaming binding, which the renderer attaches to the service after the build.
// - Streaming to shadow side: when geometry that a shadow page was drawn without becomes resident, streaming queues the
//   page's upgrade. The consumer's page admission pass drains the queue each frame.
class CLodStreamingShadowEvents {
public:
    // `buildContext`: the build the consumer was made for, whose streaming binding takes the published resources.
    CLodStreamingShadowEvents(std::shared_ptr<CLodStreamingSystem> streamingSystem, std::shared_ptr<clod::CLodBuildContext> buildContext)
        : m_streamingSystem(std::move(streamingSystem)), m_buildContext(std::move(buildContext)) {}

    // For the build in progress, before any extension gathers its passes: the streaming readback copies the fallback list.
    void PublishShadowResources(const CLodVirtualShadowStreamingResources& resources) const;
    // The residency upgrades queue, or an empty queue without a streaming service.
    VirtualShadowUpgradeQueue ResidencyUpgrades() const;

private:
    std::shared_ptr<CLodStreamingSystem> m_streamingSystem;
    std::shared_ptr<clod::CLodBuildContext> m_buildContext;
};
