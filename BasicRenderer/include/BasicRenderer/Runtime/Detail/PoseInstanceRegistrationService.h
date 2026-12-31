#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

class Skeleton;
class SkeletonManager;

namespace br::render {

class SceneRetirementQueue;

// Serialized scene-ingestion operation for registering pose instances. The
// scene and mesh instances retain this narrow contract rather than borrowing
// the pose storage implementation.
class PoseInstanceRegistrationService {
public:
    void Configure(SkeletonManager* storage, std::weak_ptr<SceneRetirementQueue> retirements) noexcept;
    [[nodiscard]] bool Available() const noexcept { return m_storage != nullptr; }
    // The skinning slots of one renderable's instances, neighbours in their order, and their palette rows, held until the lease's last copy is gone and no frame can read them any
    // more (SceneRetirementQueue). A copy may be dropped on any thread. Null while there is no storage.
    [[nodiscard]] std::shared_ptr<const void> Acquire(std::vector<std::shared_ptr<Skeleton>> instances) const;
    [[nodiscard]] std::weak_ptr<std::atomic_bool> GetLifetimeToken() const noexcept;

private:
    SkeletonManager* m_storage = nullptr;
    std::weak_ptr<SceneRetirementQueue> m_retirements;
};

} // namespace br::render
