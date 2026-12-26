#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <BasicRenderer/Extensions/ShaderBuffers.h>
#include <ORGMaterials/MaterialBindingSpans.h>
#include <BasicRenderer/Pipeline/DrawWorkload.h>
#include <BasicRenderer/Streaming/ArtifactTypes.h>
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"

namespace org { class Resource; }
class Material;
class TextureAsset;
struct MaterialDescription;
struct MaterialGraphSource;

namespace br::render {

struct MaterialTextureBindingDependencyDTO {
    std::uint32_t streamingTextureID = 0;
    std::uint64_t bindingRevision = 0;
    std::uint32_t imageDescriptorIndex = 0;
    std::uint32_t samplerDescriptorIndex = 0;
};
struct MaterialUsageBatchEntry {
    std::uint32_t materialID = 0;
    std::uint32_t count = 0;
    MaterialData base{}; // with its program record flags (MaterialManager::CaptureMaterialData)
    // The binding entries, unsorted (P3.3): the OpenPBR coat/fuzz textures and the program textures.
    std::vector<::org::materials::MaterialBindingSpanEntry> bindings;
    bool alphaTest = false; // the technique's: coverage keeps its alpha-tested textures' mips
    // The technique's raster flags and whether it blends: a bound program's raster key is applied against them (OP6.5).
    std::uint32_t techniqueRasterFlags = 0;
    bool techniqueBlend = false;
    std::vector<std::shared_ptr<org::Resource>> retainedTextureResources;
    std::vector<MaterialTextureBindingDependencyDTO> textureBindings;
    // What the row offers to content programs when it lands (Materials_Cutover.md stage 2c): the material's description and
    // name. A null description keeps the row on its variant's bin.
    std::shared_ptr<const MaterialDescription> programSource;
    std::string name;
    // Or the material's graph source (OP9.5: a glTF material, Material::CreateFromGraphSource), when it has no description.
    std::shared_ptr<const MaterialGraphSource> graphSource;
};

struct MaterialUsageCapture {
    MaterialUsageBatchEntry entry;
    std::vector<std::shared_ptr<TextureAsset>> textureServiceInputs;
    // The material itself, registered again when the usage commits: its last retirement forgot it, and a material the manager does
    // not know cannot be marked dirty. Empty: the caller keeps it registered otherwise.
    std::weak_ptr<Material> source;
};

void AppendTextureDisplayRequirements(
    const Material& material, std::vector<ArtifactRequirement>& requirements);
struct PublishedMaterialUsageBatch;

class MaterialUsageReservation {
public:
    using ResolveFn = std::function<bool(bool commit)>;
    MaterialUsageReservation(
        std::shared_ptr<const PublishedMaterialUsageBatch> result,
        ResolveFn resolve)
        : m_result(std::move(result)), m_resolve(std::move(resolve)) {}
    ~MaterialUsageReservation() { (void)Resolve(false); }
    MaterialUsageReservation(const MaterialUsageReservation&) = delete;
    MaterialUsageReservation& operator=(const MaterialUsageReservation&) = delete;
    [[nodiscard]] bool Commit() const { return Resolve(true); }
    [[nodiscard]] const std::shared_ptr<const PublishedMaterialUsageBatch>& Result() const noexcept {
        return m_result;
    }

private:
    bool Resolve(bool commit) const {
        std::scoped_lock lock(m_resolveMutex);
        if (m_resolved) return m_committed;
        m_resolved = true;
        m_committed = m_resolve ? m_resolve(commit) : !commit;
        return m_committed;
    }
    std::shared_ptr<const PublishedMaterialUsageBatch> m_result;
    ResolveFn m_resolve;
    mutable std::mutex m_resolveMutex;
    mutable bool m_resolved = false;
    mutable bool m_committed = false;
};
// One capture of a batch's material usage: the rows it reserved and the texture
// bindings they were captured against.
struct MaterialUsageAdmission {
    std::vector<MaterialUsageBatchEntry> entries;
    std::shared_ptr<const MaterialUsageReservation> reservation;
};
struct MaterialUsageBatchBuildInput {
    // Captures and reserves the batch's usage. The producer captures again when a
    // texture binding has moved past the capture, so the batch's consumers wait
    // for the successor instead of failing.
    std::function<std::shared_ptr<const MaterialUsageAdmission>()> capture;
};



struct PublishedMaterialUsageBatch {
    std::uint64_t sourceFingerprint = 0;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> materialSlots;
};
} // namespace br::render
