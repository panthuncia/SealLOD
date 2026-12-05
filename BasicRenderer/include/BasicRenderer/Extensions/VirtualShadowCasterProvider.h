#pragma once

// The virtual shadow caster names writers used before the VSM's writer contract (VSM/VsmWriter.h, namespace vsm). They stay
// for writers that have not moved to it yet; new code uses vsm:: directly.

#include <cstdint>
#include <memory>
#include <string_view>

#include <VSM/VsmWriter.h>

using VirtualShadowCasterMobility = vsm::CasterMobility;
using VirtualShadowInvalidationBounds = vsm::InvalidationBounds;
using VirtualShadowInvalidationBatch = vsm::InvalidationBatch;
using VirtualShadowInvalidationQueue = vsm::InvalidationQueue;
using VirtualShadowCasterBuildContext = vsm::WriterContext;
using VirtualShadowCasterTelemetryTag = vsm::TelemetryTag;
using VirtualShadowPassBuilder = vsm::PassBuilder;
using VirtualShadowCasterRegistry = vsm::WriterRegistry;

inline constexpr bool VirtualShadowCasterUsesDynamicLayer(
    VirtualShadowCasterMobility mobility,
    uint32_t clipmapFlags,
    uint32_t dynamicSkinnedFlag = vsm::kClipmapDynamicSkinnedFlag) noexcept
{
    return vsm::UsesDynamicLayer(mobility, clipmapFlags, dynamicSkinnedFlag);
}

// A writer under its old method names.
class IVirtualShadowCasterProvider : public vsm::IWriter {
public:
    virtual std::string_view GetVirtualShadowCasterProviderId() const noexcept = 0;
    virtual float GetRequestedDynamicShadowRadius() const { return 0.0f; }
    virtual void OnVirtualShadowCasterRegistered(const std::shared_ptr<VirtualShadowInvalidationQueue>& queue) { (void)queue; }
    virtual void GatherVirtualShadowPreparationPasses(const VirtualShadowCasterBuildContext& context, VirtualShadowPassBuilder& builder) = 0;
    virtual void GatherVirtualShadowRasterPasses(const VirtualShadowCasterBuildContext& context, VirtualShadowPassBuilder& builder) = 0;

    std::string_view Id() const noexcept final { return GetVirtualShadowCasterProviderId(); }
    float RequestedDynamicRadius() const final { return GetRequestedDynamicShadowRadius(); }
    void OnRegistered(const vsm::Registration& registration) final { OnVirtualShadowCasterRegistered(registration.invalidationQueue); }
    void GatherPreparation(const vsm::WriterContext& context, vsm::PassBuilder& builder) final
    {
        GatherVirtualShadowPreparationPasses(context, builder);
    }
    void GatherRaster(const vsm::WriterContext& context, vsm::PassBuilder& builder) final { GatherVirtualShadowRasterPasses(context, builder); }
};
