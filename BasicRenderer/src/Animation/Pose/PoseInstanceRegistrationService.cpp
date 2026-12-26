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
    const std::shared_ptr<Skeleton>& instance) const {
    if (m_storage == nullptr || !instance) return {};
    m_storage->AcquireSkinningInstance(instance);
    return std::shared_ptr<const void>(instance.get(), [storage = m_storage, retirements = m_retirements, instance](const void*) {
        if (const auto queue = retirements.lock())
            queue->Retire([storage, instance] { storage->ReleaseSkinningInstance(instance.get()); });
    });
}

std::weak_ptr<std::atomic_bool> PoseInstanceRegistrationService::GetLifetimeToken() const noexcept {
    return m_storage != nullptr
        ? m_storage->GetLifetimeToken()
        : std::weak_ptr<std::atomic_bool>{};
}

} // namespace br::render
