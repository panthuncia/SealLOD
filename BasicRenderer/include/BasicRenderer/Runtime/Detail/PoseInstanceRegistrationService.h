#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include <BasicRenderer/Streaming/SkinnedAssemblySlots.h>

class Skeleton;
class SkeletonManager;
struct MeshSkeletonSlot;

namespace br::render {

class SceneRetirementQueue;

// Serialized scene-ingestion operation for registering pose instances. The
// scene and mesh instances retain this narrow contract rather than borrowing
// the pose storage implementation.
class PoseInstanceRegistrationService {
public:
    void Configure(SkeletonManager* storage, std::weak_ptr<SceneRetirementQueue> retirements) noexcept;
    [[nodiscard]] bool Available() const noexcept { return m_storage != nullptr; }
    // The skinning rows of one renderable's instances, which pose the mesh's slots: neighbours in their order. The rows, their palettes
    // and the slots' transforms are held until the lease's last copy is gone and no frame can read them any more (SceneRetirementQueue).
    // A copy may be dropped on any thread. Null while there is no storage.
    [[nodiscard]] SkinnedAssemblySlots Acquire(
        std::vector<std::shared_ptr<Skeleton>> instances, std::span<const MeshSkeletonSlot> meshSlots) const;
    [[nodiscard]] std::weak_ptr<std::atomic_bool> GetLifetimeToken() const noexcept;

private:
    SkeletonManager* m_storage = nullptr;
    std::weak_ptr<SceneRetirementQueue> m_retirements;
};

} // namespace br::render
