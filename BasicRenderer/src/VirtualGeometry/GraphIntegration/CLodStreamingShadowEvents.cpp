#include "VirtualGeometry/GraphIntegration/CLodStreamingShadowEvents.h"

#include "VirtualGeometry/GraphIntegration/CLodRasterPipeline.h"
#include "VirtualGeometry/Streaming/CLodStreamingGraphBinding.h"
#include "VirtualGeometry/Streaming/CLodStreamingSystem.h"

void CLodStreamingShadowEvents::PublishShadowResources(const CLodVirtualShadowStreamingResources& resources) const
{
    if (!m_streamingSystem) {
        return;
    }
    auto* binding = BuildCLodStreamingBinding(m_buildContext.get());
    if (!binding) {
        return;
    }
    binding->virtualShadowUpgradeUploadBuffers = resources.upgradeUploadBuffers;
    binding->virtualShadowFallbackDependencies = resources.fallbackDependencies;
    binding->virtualShadowFallbackDependencyCount = resources.fallbackDependencyCount;
}

VirtualShadowUpgradeQueue CLodStreamingShadowEvents::ResidencyUpgrades() const
{
    return m_streamingSystem ? m_streamingSystem->GetVirtualShadowUpgradeQueue() : VirtualShadowUpgradeQueue{};
}
