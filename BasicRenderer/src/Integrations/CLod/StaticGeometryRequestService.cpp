#include <BasicRenderer/Streaming/StaticGeometryRequestService.h>
#include "Integrations/CLod/MeshManager.h"
#include "Scene/Ingestion/SceneRetirementQueue.h"
#include <stdexcept>

namespace br::render {
namespace { MeshManager& Storage(MeshManager* value) { if (!value) throw std::logic_error("StaticGeometryRequestService is not configured"); return *value; } }
bool StaticGeometryRequestService::AddMeshesBulk(const std::vector<std::shared_ptr<Mesh>>& meshes, bool reordered) const { return Storage(m_meshes).AddMeshesBulk(meshes, reordered); }
std::vector<StaticMeshTemplateRegistration> StaticGeometryRequestService::AddStaticMeshTemplatesBulk(const std::vector<StaticMeshTemplateRequest>& requests) const { return Storage(m_meshes).AddStaticMeshTemplatesBulk(requests); }
void StaticGeometryRequestService::PrepareStaticMeshTemplateResourcesAsync(const std::vector<StaticMeshTemplateRequest>& requests) const { Storage(m_meshes).PrepareStaticMeshTemplateResourcesAsync(requests); }
ReturnedRoots& StaticGeometryRequestService::ReturnedTemplateRoots() const { return Storage(m_meshes).ReturnedTemplateRoots(); }
void StaticGeometryRequestService::RetireAfterFrames(std::function<void()> release) const {
    if (const auto retirements = m_retirements.lock()) retirements->Retire(std::move(release));
}
void StaticGeometryRequestService::ReleaseStaticMeshTemplates(const std::vector<uint32_t>& meshTemplateIndices) const { Storage(m_meshes).ReleaseStaticMeshTemplates(meshTemplateIndices); }
bool StaticGeometryRequestService::IsStaticMeshTemplateReady(uint32_t meshTemplateIndex) const { return Storage(m_meshes).IsStaticMeshTemplateReady(meshTemplateIndex); }
std::uint64_t StaticGeometryRequestService::PublishDesiredBufferState() const { return Storage(m_meshes).PublishDesiredBufferState(); }
std::optional<ArtifactRequirement> StaticGeometryRequestService::DesiredBufferStateRequirement() const { return Storage(m_meshes).DesiredBufferStateRequirement(); }
std::optional<ArtifactRequirement> StaticGeometryRequestService::DesiredBufferStateRequirement(std::uint64_t& coverage) const { return Storage(m_meshes).DesiredBufferStateRequirement(coverage); }
}
