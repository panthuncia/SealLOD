#pragma once

#include <atomic>
#include <memory>
#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "BasicRenderer/Scene/Animation/Skeleton.h"
#include <BasicRenderer/Streaming/SkinnedAssemblySlots.h>

class Material;
namespace br::render { class PoseInstanceRegistrationService; struct MeshMaterialUse; }

class MeshInstance {
public:

	static std::shared_ptr<MeshInstance> CreateShared(std::shared_ptr<Mesh> mesh) {
		return std::shared_ptr<MeshInstance>(new MeshInstance(mesh));
	}
    // Capture editable instance state while retaining immutable mesh and
    // material artifacts. The copy has no template row of its own; it shares the
    // source's skinning slot and material use, which stay until both have let go.
    static std::shared_ptr<MeshInstance> CreateFrozenCopy(const MeshInstance& source);
    static std::unique_ptr<MeshInstance> CreateUnique(std::shared_ptr<Mesh> mesh) {
        return std::unique_ptr<MeshInstance>(new MeshInstance(mesh));
    }

    ~MeshInstance();

	org::BufferView* GetPerMeshInstanceBufferView() { return m_perMeshInstanceBufferView.get(); }

	void SetBufferViews(std::unique_ptr<org::BufferView> perMeshInstanceBufferView);
    void SetBufferViewUsingBaseMesh(std::unique_ptr<org::BufferView> perMeshInstanceBufferView);

    // The skeletons that pose the instance, in the order of the mesh's skeleton slots.
    void SetSkeletons(std::vector<std::shared_ptr<Skeleton>> skeletons);
    void SyncSkinningStateFromSkeleton();

    // The first slot's skeleton.
    std::shared_ptr<Skeleton> GetSkin() const {
        return m_skeletons.empty() ? nullptr : m_skeletons.front();
    }
    const std::vector<std::shared_ptr<Skeleton>>& GetSkins() const { return m_skeletons; }
    // Where they are among the skinning rows; null while they have none.
    const br::render::SkinnedAssemblySlots& GetSkeletonSlots() const { return m_poseLease; }

    std::shared_ptr<Mesh>& GetMesh() {
        return m_mesh;
    }

    std::shared_ptr<Material> GetEffectiveMaterial() const;
    std::shared_ptr<Material> GetMaterialOverride() const { return m_materialOverride; }
    void SetMaterialOverride(std::shared_ptr<Material> material);
    bool HasMaterialOverride() const { return m_materialOverride != nullptr; }

	uint64_t GetPerMeshInstanceBufferOffset() const {
		return m_perMeshInstanceBufferView->GetOffset();
	}

    bool HasSkin() const { return !m_skeletons.empty(); }

    // lifetime: expires with the manager, so that an instance that outlives it does not give its row back to it.
    void SetCurrentMeshManager(MeshManager* manager, std::weak_ptr<const void> lifetime) {
        m_pCurrentMeshManager = manager;
        m_meshManagerLifetime = std::move(lifetime);
    }

    void SetPoseRegistrationService(br::render::PoseInstanceRegistrationService* service);
    // Takes neighbouring skinning slots for the skeletons from the service, in place of those held before.
    void AcquirePose();
    // Gives back everything the instance holds in the renderer's stores: the template row, the material use and the skinning
    // slot. The only way they are released: a scene that is deactivated calls it, and the destructor does. A second call does
    // nothing.
    void ReleaseResidency();

	const PerMeshInstanceCB& GetPerMeshInstanceBufferData() const {
		return m_perMeshInstanceBufferData;
	}

	void SetAnimationSpeed(float speed) {
		m_animationSpeed = speed;
		if (!m_skeletons.empty()) {
			for (const auto& skeleton : m_skeletons) skeleton->SetAnimationSpeed(speed);
            SyncSkinningStateFromSkeleton();
		}
	}

    // Draws with the records of the material use: its palette's, its override's or the mesh's own. The mesh must have its row.
    void UpdateMaterialSlots();
    // The mesh's CLod::MeshMetadata row (the geometry store's PartOf), which the template row carries to CLod.
    void SetClodMeshMetadataIndex(uint32_t index);
    uint32_t GetPerMeshBufferIndex() const { return m_perMeshInstanceBufferData.materialSlotBase; }

    // Null while the instance is not resident. Setting another one drops this instance's share of the old.
    const std::shared_ptr<br::render::MeshMaterialUse>& GetMaterialUse() const { return m_materialUse; }
    void SetMaterialUse(std::shared_ptr<br::render::MeshMaterialUse> use) { m_materialUse = std::move(use); }

private:
    void InitializeBoundsFromMesh_();

    MeshInstance(std::shared_ptr<Mesh> mesh)
        : m_mesh(mesh) {
        InitializeBoundsFromMesh_();
        if (mesh->HasBaseSkin()) {
            std::vector<std::shared_ptr<Skeleton>> skeletons;
            for (const MeshSkeletonSlot& slot : mesh->GetSkeletonSlots()) skeletons.push_back(slot.skeleton->CopySkeleton());
            SetSkeletons(std::move(skeletons));
        }
    }
    PerMeshInstanceCB m_perMeshInstanceBufferData = {};
    std::shared_ptr<Mesh> m_mesh;
    std::shared_ptr<Material> m_materialOverride;
    std::vector<std::shared_ptr<Skeleton>> m_skeletons; // Runtime skeletons, by slot; may be shared by a skeleton variant set.
    MeshManager* m_pCurrentMeshManager = nullptr;
    std::weak_ptr<const void> m_meshManagerLifetime;
    br::render::PoseInstanceRegistrationService* m_poseRegistration = nullptr;
    std::weak_ptr<std::atomic_bool> m_poseRegistrationLifetime;
    br::render::SkinnedAssemblySlots m_poseLease;
    std::shared_ptr<br::render::MeshMaterialUse> m_materialUse;
    std::unique_ptr<org::BufferView> m_perMeshInstanceBufferView;

	float m_animationSpeed = 1.0f;
};
