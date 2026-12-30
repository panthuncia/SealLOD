#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include "Integrations/CLod/MeshManager.h"
#include "Scene/Ingestion/MeshMaterialUse.h"
#include "BasicRenderer/Runtime/Detail/PoseInstanceRegistrationService.h"
#include "BasicRenderer/Assets/Material.h"

#include <algorithm>

std::shared_ptr<MeshInstance> MeshInstance::CreateFrozenCopy(const MeshInstance& source) {
    auto frozen = std::shared_ptr<MeshInstance>(new MeshInstance(source.m_mesh));
    frozen->m_materialOverride = source.m_materialOverride;
    frozen->m_perMeshInstanceBufferData = source.m_perMeshInstanceBufferData;
    frozen->m_animationSpeed = source.m_animationSpeed;
    frozen->m_materialUse = source.m_materialUse;
    frozen->m_poseLease = source.m_poseLease;
    if (source.m_skeleton) {
        frozen->m_skeleton = std::make_shared<Skeleton>(*source.m_skeleton);
    } else {
        frozen->m_skeleton.reset();
    }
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
    if (m_poseRegistration == nullptr || m_skeleton == nullptr || !lifetime || !lifetime->load(std::memory_order_acquire)) {
        return;
    }
    m_poseLease = m_poseRegistration->Acquire(m_skeleton);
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
    if (m_skeleton != nullptr) {
        m_perMeshInstanceBufferData.skinningInstanceSlot = m_skeleton->GetSkinningInstanceSlot();
        m_perMeshInstanceBufferData.deformedBoundsScale = (std::max)(
            m_mesh->GetSkinnedTraversalBoundsScale(),
            m_skeleton->GetCurrentAnimationConservativeBoundsScale());
        m_perMeshInstanceBufferData.boundingSphere =
            m_mesh->GetAnimatedBoundingSphere(m_skeleton->GetActiveAnimationIndex());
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
    if (m_skeleton == nullptr) {
        InitializeBoundsFromMesh_();
    }

	if (m_pCurrentMeshManager != nullptr) {
		m_pCurrentMeshManager->UpdatePerMeshInstanceBuffer(m_perMeshInstanceBufferView, m_perMeshInstanceBufferData);
	}
}

void MeshInstance::SetBufferViewUsingBaseMesh(std::unique_ptr<org::BufferView> perMeshInstanceBufferView) {
	m_perMeshInstanceBufferView = std::move(perMeshInstanceBufferView);
    if (m_skeleton == nullptr) {
        InitializeBoundsFromMesh_();
    }

	if (m_perMeshInstanceBufferView == nullptr) {
		return; // no need to update
	}

	if (m_pCurrentMeshManager != nullptr) {
		m_pCurrentMeshManager->UpdatePerMeshInstanceBuffer(m_perMeshInstanceBufferView, m_perMeshInstanceBufferData);
	}
}

void MeshInstance::SetSkeleton(std::shared_ptr<Skeleton> skeleton) {
    if (m_skeleton == skeleton) {
        SyncSkinningStateFromSkeleton();
        return;
    }

    m_poseLease.reset();
	m_skeleton = skeleton;
    if (m_skeleton != nullptr) {
        m_skeleton->SetAnimationSpeed(m_animationSpeed);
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

void MeshInstance::SetSkinningInstanceSlot(uint32_t slot) {
	m_perMeshInstanceBufferData.skinningInstanceSlot = slot;
    if (m_skeleton != nullptr) {
        m_skeleton->SetSkinningInstanceSlot(slot);
    }
	if (m_pCurrentMeshManager && m_perMeshInstanceBufferView) {
		m_pCurrentMeshManager->UpdatePerMeshInstanceBuffer(m_perMeshInstanceBufferView, m_perMeshInstanceBufferData);
	}
}
