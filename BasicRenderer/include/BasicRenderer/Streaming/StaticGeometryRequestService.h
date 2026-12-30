#pragma once

#include <BasicRenderer/Streaming/GeometryRequests.h>
#include <BasicRenderer/Streaming/ArtifactTypes.h>
#include <optional>

class MeshManager;

namespace br::render {

class StaticGeometryRequestService {
public:
    void Configure(MeshManager* meshes) noexcept { m_meshes = meshes; }
    [[nodiscard]] bool Available() const noexcept { return m_meshes != nullptr; }
    // False when the geometry tables are still growing: nothing was added, retry later. True when every mesh was tried: one
    // without a PerMesh view was refused, and trying it again gives the same answer.
    bool AddMeshesBulk(const std::vector<std::shared_ptr<Mesh>>& meshes, bool reordered) const;
    std::vector<StaticMeshTemplateRegistration> AddStaticMeshTemplatesBulk(
        const std::vector<StaticMeshTemplateRequest>& requests) const;
    void PrepareStaticMeshTemplateResourcesAsync(
        const std::vector<StaticMeshTemplateRequest>& requests) const;
    // The static templates whose last RootHandle went away (StaticMeshTemplateRegistration::root). One thread drains them.
    [[nodiscard]] ReturnedRoots& ReturnedTemplateRoots() const;
    // Forgets templates whose roots their owner let go of (RootRecord::TryLetGo): nothing draws them and nothing will. What their
    // registration took is given back; CLod keeps their rows and bases until it can release a root.
    void ReleaseStaticMeshTemplates(const std::vector<uint32_t>& meshTemplateIndices) const;
	std::uint64_t PublishDesiredBufferState() const;
	std::optional<ArtifactRequirement> DesiredBufferStateRequirement() const;
	std::optional<ArtifactRequirement> DesiredBufferStateRequirement(std::uint64_t& coverage) const;
private:
    MeshManager* m_meshes = nullptr;
};

}
