#pragma once

#include <memory>

#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Extensions/ShaderBuffers.h"

namespace org { class BufferView; }
class MaterialManager;
class Mesh;
class MeshInstance;
class MeshManager;

namespace br::render {

class SceneRetirementQueue;
struct MeshMaterialUse;

// Serialized dynamic-scene residency boundary. It coordinates the related
// geometry and material allocations as operations, without exposing their
// backing stores to scene ingestion.
class SceneRenderableResidencyService {
public:
    void Configure(MeshManager* meshes, MaterialManager* materials, std::weak_ptr<SceneRetirementQueue> retirements) noexcept;
    [[nodiscard]] bool Available() const noexcept;

    unsigned int AcquireMaterial(Material& material, unsigned int count = 1u) const;
    void MergeReyesUvDensity(Mesh& mesh, Material& material) const;
    unsigned int AcquireRasterBucket(MaterialRasterFlags flags, unsigned int count = 1u) const;

    std::unique_ptr<org::BufferView> AllocateMeshOverride(const PerMeshCB& data) const;
    // The material row a mesh instance draws with, for its voxel geometry's program variant (MeshManager::NoteVoxelMaterialRow).
    void NoteVoxelMaterialRow(const Mesh& mesh, unsigned int materialRow) const;
    // Acquires the rest of the mesh's palette for a use that holds its first material and raster bucket: the further materials with
    // theirs, the displacement row and the palette's records.
    void AcquirePalette(Mesh& mesh, unsigned int firstRasterBucket, MeshMaterialUse& use) const;
    // Takes over what was acquired above for one mesh instance: a use of the material and of the raster bucket, the override row
    // or the palette if there is one, and the counted draws. It all goes back once, after the last copy of the pointer is gone and no frame can
    // read it any more (SceneRetirementQueue).
    [[nodiscard]] std::shared_ptr<MeshMaterialUse> HoldMaterialUse(MeshMaterialUse&& use) const;
    bool MaterializeMesh(std::shared_ptr<Mesh>& mesh, bool reordered) const;
    bool MaterializeInstance(MeshInstance& instance, bool reordered) const;
    // Gives back the instance's template row; nothing when it has none.
    void ReleaseInstance(MeshInstance& instance) const;

private:
    MeshManager* m_meshes = nullptr;
    MaterialManager* m_materials = nullptr;
    std::weak_ptr<SceneRetirementQueue> m_retirements;
};

} // namespace br::render
