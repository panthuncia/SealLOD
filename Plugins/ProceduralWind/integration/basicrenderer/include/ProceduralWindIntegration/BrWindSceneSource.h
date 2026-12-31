#pragma once

// BasicRenderer's scene for the procedural wind module (IWindSceneSource): the frame's UpdateContext (wind settings, primary
// view, output type, published pose and object buffer state, the transient wind palette service), the build-time context
// (br::render::BuildUpdateContext), the skeletons' LOD variants and authored wind metadata, and the CLod telemetry snapshot
// the visibility counters publish to.

#include "ProceduralWind/WindSceneSource.h"

namespace br::wind {

class BrWindSceneSource final : public IWindSceneSource {
public:
    bool ReadFrame(const org::IHostExecutionData* hostData, WindHostFrame& out) const override;
    bool ReadScene(const org::IHostExecutionData* hostData, WindSceneFrame& out) const override;
    bool HasBuildFrame() const override;
    bool ReadBuildScene(WindSceneFrame& out) const override;
    WindTransientRegion ReserveTransientRegion(const org::IHostExecutionData* hostData, std::uint32_t capacityMatrices) const override;
    void EnsureTransientInstanceSlots(const org::IHostExecutionData* hostData, std::uint32_t rowCount) const override;
    // kSkinningTransientSlotBase, where SkeletonManager sizes its transient instance slots.
    std::uint32_t TransientSkinSlotBase() const override;
    void ForEachWindSkeleton(const org::IHostExecutionData* hostData,
        const std::function<void(const WindSkeletonInstance&)>& visit) const override;
    void ForEachActivePlacement(const org::IHostExecutionData* hostData,
        const std::function<void(std::uint32_t skinningTypeSlot, const DirectX::XMFLOAT4& bindSphere, float scale)>& visit) const override;
    void SetWindReach(const org::IHostExecutionData* hostData, std::uint32_t instanceSlot, float reach) const override;
    bool DescribeSkeleton(const void* skeleton, WindSkeletonDescription& out) const override;
    void PublishVisibilityTelemetry(const WindVisibilityTelemetry& telemetry) const override;
};

} // namespace br::wind
