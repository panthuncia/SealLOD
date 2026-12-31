#pragma once

#include <cstdint>

#include <BasicRenderer/Assets/ClusterLODTypes.h>

namespace br::render {

struct TransientWindRegion {
    std::uint32_t transformBaseMatrices = 0;
    std::uint32_t previousTransformBaseMatrices = 0;
    std::uint32_t inverseSkinBaseMatrices = 0;
    std::uint32_t capacityMatrices = 0;
    bool valid = false;
};

// Serialized allocator for GPU-written procedural-pose ranges. It owns no
// scene state; immutable skeleton membership comes from PublishedPoseState.
class IWindPaletteService {
public:
    virtual ~IWindPaletteService() = default;
    virtual TransientWindRegion ReserveTransientWindRegion(std::uint32_t matrixCapacity) = 0;
    virtual void EnsureTransientWindInstanceSlots(std::uint32_t drawRecordCapacity) = 0;
    // The farthest the wind can move a point of the skeleton at `instanceSlot` from its bind pose, object units. Instances are culled
    // with spheres that hold the bind pose, grown by this. Costs an upload: call it on a change only.
    virtual void SetWindReach(std::uint32_t instanceSlot, float reach) = 0;
    // The transform of SkinnedAssemblyPlacementGPU::slotTransformIndex; false when nothing holds it any more.
    virtual bool FindSlotTransform(std::uint32_t index, org::clod::ClusterLODAssemblyTransform& toRoot) const = 0;
};

} // namespace br::render
