#include "BasicRenderer/Runtime/Detail/PoseInstanceRegistrationService.h"

#include <utility>

#include "Animation/Skeletons/SkeletonManager.h"
#include "BasicRenderer/Scene/Animation/Skeleton.h"
#include "Scene/Ingestion/SceneRetirementQueue.h"

namespace br::render {

void PoseInstanceRegistrationService::Configure(SkeletonManager* storage, std::weak_ptr<SceneRetirementQueue> retirements) noexcept {
    m_storage = storage;
    m_retirements = std::move(retirements);
}

std::shared_ptr<const void> PoseInstanceRegistrationService::Acquire(
    std::vector<std::shared_ptr<Skeleton>> instances) const {
    if (m_storage == nullptr || instances.empty()) return {};
    m_storage->AcquireSkinningInstances(instances);
    const void* const first = instances.front().get();
    return std::shared_ptr<const void>(first, [storage = m_storage, retirements = m_retirements, instances = std::move(instances)](const void*) mutable {
        if (const auto queue = retirements.lock()) {
            queue->Retire([storage, instances = std::move(instances)] {
                for (const auto& instance : instances) storage->ReleaseSkinningInstance(instance.get());
            });
        }
    });
}

std::weak_ptr<std::atomic_bool> PoseInstanceRegistrationService::GetLifetimeToken() const noexcept {
    return m_storage != nullptr
        ? m_storage->GetLifetimeToken()
        : std::weak_ptr<std::atomic_bool>{};
}

} // namespace br::render
