#pragma once

// The virtual shadow caster names writers used before the VSM's writer contract (ORGVirtualShadowMaps/VsmWriter.h, namespace org::vsm). They stay
// for writers that have not moved to it yet; new code uses vsm:: directly.

#include <cstdint>
#include <memory>
#include <string_view>

#include <ORGVirtualShadowMaps/VsmWriter.h>

using VirtualShadowCasterMobility = org::vsm::CasterMobility;
using VirtualShadowInvalidationBounds = org::vsm::InvalidationBounds;
using VirtualShadowInvalidationBatch = org::vsm::InvalidationBatch;
using VirtualShadowInvalidationQueue = org::vsm::InvalidationQueue;
using VirtualShadowCasterBuildContext = org::vsm::WriterContext;
using VirtualShadowCasterTelemetryTag = org::vsm::TelemetryTag;
using VirtualShadowPassBuilder = org::vsm::PassBuilder;
using VirtualShadowCasterRegistry = org::vsm::WriterRegistry;

inline constexpr bool VirtualShadowCasterUsesDynamicLayer(
    VirtualShadowCasterMobility mobility,
    uint32_t clipmapFlags,
    uint32_t dynamicSkinnedFlag = org::vsm::kClipmapDynamicSkinnedFlag) noexcept
{
    return org::vsm::UsesDynamicLayer(mobility, clipmapFlags, dynamicSkinnedFlag);
}

// A writer under its old method names.
class IVirtualShadowCasterProvider : public org::vsm::IWriter {
public:
    virtual std::string_view GetVirtualShadowCasterProviderId() const noexcept = 0;
    virtual float GetRequestedDynamicShadowRadius() const { return 0.0f; }
    virtual void OnVirtualShadowCasterRegistered(const std::shared_ptr<VirtualShadowInvalidationQueue>& queue) { (void)queue; }
    virtual void GatherVirtualShadowPreparationPasses(const VirtualShadowCasterBuildContext& context, VirtualShadowPassBuilder& builder) = 0;
    virtual void GatherVirtualShadowRasterPasses(const VirtualShadowCasterBuildContext& context, VirtualShadowPassBuilder& builder) = 0;

    std::string_view Id() const noexcept final { return GetVirtualShadowCasterProviderId(); }
    float RequestedDynamicRadius() const final { return GetRequestedDynamicShadowRadius(); }
    void OnRegistered(const org::vsm::Registration& registration) final { OnVirtualShadowCasterRegistered(registration.invalidationQueue); }
    void GatherPreparation(const org::vsm::WriterContext& context, org::vsm::PassBuilder& builder) final
    {
        GatherVirtualShadowPreparationPasses(context, builder);
    }
    void GatherRaster(const org::vsm::WriterContext& context, org::vsm::PassBuilder& builder) final { GatherVirtualShadowRasterPasses(context, builder); }
};
