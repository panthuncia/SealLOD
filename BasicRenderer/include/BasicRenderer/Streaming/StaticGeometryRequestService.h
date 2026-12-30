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
    // given to others at once. A mesh goes with its last template, and is added again like a new one (AddMeshesBulk).
    void ReleaseStaticMeshTemplates(const std::vector<uint32_t>& meshTemplateIndices) const;
    // Whether a frame that draws the template finds geometry everywhere. It loads for as long as this is asked, but need not come: a
    // template can be drawn without. Of a registered template, on the lane that adds and releases them.
    [[nodiscard]] bool IsStaticMeshTemplateReady(uint32_t meshTemplateIndex) const;
	std::uint64_t PublishDesiredBufferState() const;
	std::optional<ArtifactRequirement> DesiredBufferStateRequirement() const;
	std::optional<ArtifactRequirement> DesiredBufferStateRequirement(std::uint64_t& coverage) const;
private:
    MeshManager* m_meshes = nullptr;
    std::weak_ptr<SceneRetirementQueue> m_retirements;
};

}
