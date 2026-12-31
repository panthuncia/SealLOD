#include "BasicRenderer/Runtime/Detail/PoseInstanceRegistrationService.h"

#include <utility>

#include "Animation/Skeletons/SkeletonManager.h"
#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "BasicRenderer/Scene/Animation/Skeleton.h"
#include "Scene/Ingestion/SceneRetirementQueue.h"

namespace br::render {

void PoseInstanceRegistrationService::Configure(SkeletonManager* storage, std::weak_ptr<SceneRetirementQueue> retirements) noexcept {
    m_storage = storage;
    m_retirements = std::move(retirements);
}

SkinnedAssemblySlots PoseInstanceRegistrationService::Acquire(
    std::vector<std::shared_ptr<Skeleton>> instances, std::span<const MeshSkeletonSlot> meshSlots) const {
    if (m_storage == nullptr || instances.empty()) return {};
    const std::uint32_t firstRow = m_storage->AcquireSkinningInstances(instances);
    auto slots = std::make_unique<std::vector<SkinnedAssemblySlot>>(instances.size());
    for (std::size_t index = 0; index < instances.size(); ++index) {
        SkinnedAssemblySlot& slot = (*slots)[index];
        slot.typeSlot = firstRow + static_cast<std::uint32_t>(index);
        if (const auto base = instances[index]->GetBaseSkeletonShared(); base && base->HasWindSimulationGroups()) slot.windSkeleton = base.get();
        if (index >= meshSlots.size()) continue;
        slot.bounds = meshSlots[index].sphere;
        if (!meshSlots[index].InMeshSpace()) slot.transformIndex = m_storage->AcquireSlotTransform(meshSlots[index].toRoot);
    }
    return SkinnedAssemblySlots(slots.release(),
        [storage = m_storage, retirements = m_retirements, instances = std::move(instances)](const std::vector<SkinnedAssemblySlot>* held) mutable {
            const std::unique_ptr<const std::vector<SkinnedAssemblySlot>> owner(held);
            if (const auto queue = retirements.lock()) {
                queue->Retire([storage, instances = std::move(instances), slots = *held] {
                    for (const auto& instance : instances) storage->ReleaseSkinningInstance(instance.get());
                    for (const auto& slot : slots) {
                        if (slot.transformIndex != 0xFFFFFFFFu) storage->ReleaseSlotTransform(slot.transformIndex);
                    }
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
