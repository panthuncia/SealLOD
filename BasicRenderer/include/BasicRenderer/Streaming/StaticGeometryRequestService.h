#pragma once

#include <BasicRenderer/Streaming/GeometryRequests.h>
#include <BasicRenderer/Streaming/ArtifactTypes.h>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

class MeshManager;

namespace br::render {

class SceneRetirementQueue;

class StaticGeometryRequestService {
public:
    void Configure(MeshManager* meshes, std::weak_ptr<SceneRetirementQueue> retirements) noexcept {
        m_meshes = meshes;
        m_retirements = std::move(retirements);
    }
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
    // Runs `release` on the render thread once no frame can draw any more with what has left the draw set's authoring state
    // by now (SceneRetirementQueue). Any thread. When the renderer is gone it does not run.
    void RetireAfterFrames(std::function<void()> release) const;
    // Forgets templates whose roots their owner let go of (RootRecord::TryLetGo), after RetireAfterFrames: their rows are
    // given to others at once. CLod keeps its own rows and bases of them until it can release a root.
    void ReleaseStaticMeshTemplates(const std::vector<uint32_t>& meshTemplateIndices) const;
	std::uint64_t PublishDesiredBufferState() const;
	std::optional<ArtifactRequirement> DesiredBufferStateRequirement() const;
	std::optional<ArtifactRequirement> DesiredBufferStateRequirement(std::uint64_t& coverage) const;
private:
    MeshManager* m_meshes = nullptr;
    std::weak_ptr<SceneRetirementQueue> m_retirements;
};

}
