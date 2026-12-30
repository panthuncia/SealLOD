#include "BasicRenderer/Runtime/Detail/SceneRenderableResidencyService.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "Integrations/Materials/Store/MaterialManager.h"
#include "Integrations/CLod/MeshManager.h"
#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include "Scene/Ingestion/MeshMaterialUse.h"
#include "Scene/Ingestion/SceneRetirementQueue.h"
#include "BasicRenderer/StaticImport/Advanced/StaticImportPreparation.h"

namespace br::render {
namespace {
template <typename T> T& Storage(T* value, const char* name) {
    if (!value) throw std::logic_error(name);
    return *value;
}
}

void SceneRenderableResidencyService::Configure(
    MeshManager* meshes, MaterialManager* materials, std::weak_ptr<SceneRetirementQueue> retirements) noexcept {
    m_meshes = meshes;
    m_materials = materials;
    m_retirements = std::move(retirements);
}

bool SceneRenderableResidencyService::Available() const noexcept {
    return m_meshes != nullptr && m_materials != nullptr;
}

unsigned int SceneRenderableResidencyService::AcquireMaterial(
    Material& material, unsigned int count) const {
    return Storage(m_materials, "Renderable residency material storage is unavailable")
        .IncrementMaterialUsageCount(material, true, count);
}

void SceneRenderableResidencyService::MergeReyesUvDensity(
    Mesh& mesh, Material& material) const {
    const uint32_t heightUvSetIndex = material.GetData().heightUvSetIndex;
    auto density = mesh.EstimateReyesUvDensity(heightUvSetIndex);
    if ((material.GetMaterialFlags() & MaterialFlags::MATERIAL_TERRAIN)
        != MaterialFlags::MATERIAL_FLAGS_NONE) {
        density.x = (std::max)(density.x, 1.0f);
        density.y = (std::max)(density.y, 1.0f);
    }
    const auto previous = material.GetReyesUvDensity();
    material.MergeReyesUvDensity(density);
    const auto updated = material.GetReyesUvDensity();
    if (updated.x != previous.x || updated.y != previous.y) {
        Storage(m_materials, "Renderable residency material storage is unavailable")
            .MarkMaterialDirty(material);
    }
}

unsigned int SceneRenderableResidencyService::AcquireRasterBucket(
    MaterialRasterFlags flags, unsigned int count) const {
    return Storage(m_materials, "Renderable residency material storage is unavailable")
        .AcquireRasterBucket(flags, count);
}

std::unique_ptr<org::BufferView> SceneRenderableResidencyService::AllocateMeshOverride(
    const PerMeshCB& data) const {
    return Storage(m_meshes, "Renderable residency geometry storage is unavailable")
        .AllocatePerMeshOverrideBuffer(data);
}

void SceneRenderableResidencyService::NoteVoxelMaterialRow(const Mesh& mesh, unsigned int materialRow) const {
    Storage(m_meshes, "Renderable residency geometry storage is unavailable").NoteVoxelMaterialRow(mesh, materialRow);
}

void SceneRenderableResidencyService::AcquirePalette(Mesh& mesh, unsigned int firstRasterBucket, MeshMaterialUse& use) const {
    auto& materials = Storage(m_materials, "Renderable residency material storage is unavailable");
    const auto& palette = mesh.GetMaterialPalette();
    const auto& slotScales = mesh.GetCLodAsset()->MaterialSlotScales();
    std::vector<org::clod::CLodMaterialPaletteEntry> entries;
    std::vector<std::pair<uint32_t, float>> displacing; // the root's bounds hold the largest displacement among its materials
    for (std::size_t slot = 0; slot < palette.size(); ++slot) {
        Material& material = *palette[slot];
        unsigned int row = use.materialRow, bucket = firstRasterBucket;
        if (slot != 0u) {
            row = AcquireMaterial(material);
            MergeReyesUvDensity(mesh, material);
            NoteVoxelMaterialRow(mesh, row);
            const auto flags = br::staticimport::ComposeDirectStaticRasterFlags(mesh, material);
            bucket = AcquireRasterBucket(flags);
            use.furtherMaterials.push_back({ palette[slot], flags });
        }
        use.paletteMaterialRows.push_back(row);
        entries.push_back(MakeMaterialPaletteEntry({ row, bucket, MaterialRoutes(mesh, material) }));
        if ((material.Technique().rasterFlags & MaterialRasterFlagsGeometricDisplacement) != 0u) {
            displacing.emplace_back(row, slot < slotScales.size() ? slotScales[slot] : 1.0f);
        }
    }
    if (!displacing.empty()) use.paletteDisplacementRow = materials.AcquirePaletteDisplacementRow(displacing);
    use.paletteBase = Storage(m_meshes, "Renderable residency geometry storage is unavailable")
        .AcquireMaterialPaletteRows(entries, use.paletteDisplacementRow.value_or(use.materialRow));
}

std::shared_ptr<MeshMaterialUse> SceneRenderableResidencyService::HoldMaterialUse(MeshMaterialUse&& use) const {
    return std::shared_ptr<MeshMaterialUse>(new MeshMaterialUse(std::move(use)),
        [meshes = m_meshes, materials = m_materials, retirements = m_retirements](MeshMaterialUse* released) {
            std::shared_ptr<MeshMaterialUse> owned(released);
            const auto queue = retirements.lock();
            if (!queue) return;
            queue->Retire([meshes, materials, owned = std::move(owned)] {
                if (owned->releaseDraws) owned->releaseDraws(*owned);
                materials->ReleaseRasterBucket(owned->rasterFlags);
                materials->DecrementMaterialUsageCount(*owned->material);
                for (const auto& [material, rasterFlags] : owned->furtherMaterials) {
                    materials->ReleaseRasterBucket(rasterFlags);
                    materials->DecrementMaterialUsageCount(*material);
                }
                if (owned->paletteDisplacementRow) materials->ReleasePaletteDisplacementRow(*owned->paletteDisplacementRow);
                if (!owned->paletteMaterialRows.empty()) meshes->ReleaseMaterialPaletteRows(owned->paletteBase);
                meshes->ReleasePerMeshOverrideBuffer(owned->overrideRow);
            });
        });
}

bool SceneRenderableResidencyService::MaterializeMesh(
    std::shared_ptr<Mesh>& mesh, bool reordered) const {
    return Storage(m_meshes, "Renderable residency geometry storage is unavailable")
        .AddMesh(mesh, reordered);
}

bool SceneRenderableResidencyService::MaterializeInstance(
    MeshInstance& instance, bool reordered) const {
    return Storage(m_meshes, "Renderable residency geometry storage is unavailable")
        .AddMeshInstance(&instance, reordered);
}

void SceneRenderableResidencyService::ReleaseInstance(MeshInstance& instance) const {
    Storage(m_meshes, "Renderable residency geometry storage is unavailable")
        .RemoveMeshInstance(&instance);
}

} // namespace br::render
