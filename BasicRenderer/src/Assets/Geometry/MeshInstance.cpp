#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include "Integrations/CLod/MeshManager.h"
#include "Scene/Ingestion/MeshMaterialUse.h"
#include "BasicRenderer/Runtime/Detail/PoseInstanceRegistrationService.h"
#include "BasicRenderer/Assets/Material.h"

#include <algorithm>
#include <stdexcept>

std::shared_ptr<MeshInstance> MeshInstance::CreateFrozenCopy(const MeshInstance& source) {
    auto frozen = std::shared_ptr<MeshInstance>(new MeshInstance(source.m_mesh));
    frozen->m_materialOverride = source.m_materialOverride;
    frozen->m_perMeshInstanceBufferData = source.m_perMeshInstanceBufferData;
    frozen->m_animationSpeed = source.m_animationSpeed;
    frozen->m_materialUse = source.m_materialUse;
    frozen->m_poseLease = source.m_poseLease;
    frozen->m_skeletons.clear();
    for (const auto& skeleton : source.m_skeletons) frozen->m_skeletons.push_back(std::make_shared<Skeleton>(*skeleton));
    return frozen;
}

MeshInstance::~MeshInstance() {
    ReleaseResidency();
}

void MeshInstance::ReleaseResidency() {
    if (m_perMeshInstanceBufferView != nullptr && m_meshManagerLifetime.lock()) {
        m_pCurrentMeshManager->RemoveMeshInstance(this);
    }
    m_materialUse.reset();
    m_poseLease.reset();
}

void MeshInstance::InitializeBoundsFromMesh_()
{
    if (m_mesh != nullptr) {
        m_perMeshInstanceBufferData.boundingSphere = m_mesh->GetGeometryInfo().boundingSphere;
    }
}

void MeshInstance::AcquirePose() {
    const auto lifetime = m_poseRegistrationLifetime.lock();
    if (m_poseRegistration == nullptr || m_skeletons.empty() || !lifetime || !lifetime->load(std::memory_order_acquire)) {
        return;
    }
    m_poseLease = m_poseRegistration->Acquire(m_skeletons, m_mesh->GetSkeletonSlots());
}

void MeshInstance::SetPoseRegistrationService(br::render::PoseInstanceRegistrationService* service) {
    m_poseRegistration = service;
    if (service != nullptr) {
        m_poseRegistrationLifetime = service->GetLifetimeToken();
    }
    else {
        m_poseRegistrationLifetime.reset();
    }
}

std::shared_ptr<Material> MeshInstance::GetEffectiveMaterial() const {
    if (m_materialOverride) {
        return m_materialOverride;
    }
    return m_mesh ? m_mesh->material : nullptr;
}

void MeshInstance::SetMaterialOverride(std::shared_ptr<Material> material) {
    m_materialOverride = std::move(material);
}

void MeshInstance::SyncSkinningStateFromSkeleton() {
    if (!m_skeletons.empty()) {
        m_perMeshInstanceBufferData.skinningInstanceSlot = m_skeletons.front()->GetSkinningInstanceSlot();
        m_perMeshInstanceBufferData.deformedBoundsScale = m_mesh->GetSkinnedTraversalBoundsScale();
        for (const auto& skeleton : m_skeletons) {
            m_perMeshInstanceBufferData.deformedBoundsScale = (std::max)(
                m_perMeshInstanceBufferData.deformedBoundsScale, skeleton->GetCurrentAnimationConservativeBoundsScale());
        }
        m_perMeshInstanceBufferData.boundingSphere = m_mesh->GetAnimatedBoundingSphere(m_skeletons);
    }
    else {
        m_perMeshInstanceBufferData.skinningInstanceSlot = 0xFFFFFFFF;
        m_perMeshInstanceBufferData.deformedBoundsScale = m_mesh->GetSkinnedTraversalBoundsScale();
        m_perMeshInstanceBufferData.boundingSphere = m_mesh->GetGeometryInfo().boundingSphere;
    }

    if (m_pCurrentMeshManager != nullptr && m_perMeshInstanceBufferView != nullptr) {
        m_pCurrentMeshManager->UpdatePerMeshInstanceBuffer(m_perMeshInstanceBufferView, m_perMeshInstanceBufferData);
    }
}

void MeshInstance::SetBufferViews(std::unique_ptr<org::BufferView> perMeshInstanceBufferView) {
	m_perMeshInstanceBufferView = std::move(perMeshInstanceBufferView);
	if (!m_perMeshInstanceBufferView) {
        return; // nothing to update
    }
    // With a skeleton the bounds are the active animation's (SyncSkinningStateFromSkeleton).
    if (m_skeletons.empty()) {
        InitializeBoundsFromMesh_();
    }

	if (m_pCurrentMeshManager != nullptr) {
		m_pCurrentMeshManager->UpdatePerMeshInstanceBuffer(m_perMeshInstanceBufferView, m_perMeshInstanceBufferData);
	}
}

void MeshInstance::SetBufferViewUsingBaseMesh(std::unique_ptr<org::BufferView> perMeshInstanceBufferView) {
	m_perMeshInstanceBufferView = std::move(perMeshInstanceBufferView);
    if (m_skeletons.empty()) {
        InitializeBoundsFromMesh_();
    }

	if (m_perMeshInstanceBufferView == nullptr) {
		return; // no need to update
	}

	if (m_pCurrentMeshManager != nullptr) {
		m_pCurrentMeshManager->UpdatePerMeshInstanceBuffer(m_perMeshInstanceBufferView, m_perMeshInstanceBufferData);
	}
}

void MeshInstance::SetSkeletons(std::vector<std::shared_ptr<Skeleton>> skeletons) {
    if (m_skeletons == skeletons) {
        SyncSkinningStateFromSkeleton();
        return;
    }
    if (std::ranges::contains(skeletons, nullptr)) {
        throw std::invalid_argument("MeshInstance::SetSkeletons: a slot has no skeleton");
    }

    m_poseLease.reset();
    m_skeletons = std::move(skeletons);
    if (!m_skeletons.empty()) {
        for (const auto& skeleton : m_skeletons) skeleton->SetAnimationSpeed(m_animationSpeed);
        AcquirePose();
    }
    SyncSkinningStateFromSkeleton();
}

void MeshInstance::UpdateMaterialSlots() {
	const bool palette = m_materialUse && !m_materialUse->paletteMaterialRows.empty();
	const org::BufferView* row = m_materialUse && m_materialUse->overrideRow ? m_materialUse->overrideRow.get() : m_mesh->GetPerMeshBufferView().get();
	m_perMeshInstanceBufferData.materialSlotBase = palette ? m_materialUse->paletteBase : static_cast<uint32_t>(row->GetOffset() / sizeof(PerMeshCB));
	m_perMeshInstanceBufferData.materialSlotCount = palette ? static_cast<uint32_t>(m_materialUse->paletteMaterialRows.size()) : PerMeshInstanceCB{}.materialSlotCount;
	if (m_pCurrentMeshManager && m_perMeshInstanceBufferView) {
		m_pCurrentMeshManager->UpdatePerMeshInstanceBuffer(m_perMeshInstanceBufferView, m_perMeshInstanceBufferData);
	}
}
void MeshInstance::SetClodMeshMetadataIndex(uint32_t index) {
	m_perMeshInstanceBufferData.clodMeshMetadataIndex = index;
	if (m_pCurrentMeshManager && m_perMeshInstanceBufferView) {
		m_pCurrentMeshManager->UpdatePerMeshInstanceBuffer(m_perMeshInstanceBufferView, m_perMeshInstanceBufferData);
	}
}
