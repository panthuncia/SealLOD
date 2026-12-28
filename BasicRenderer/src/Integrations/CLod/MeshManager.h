#pragma once

#include <tbb/concurrent_queue.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include <BasicRenderer/Extensions/VirtualGeometry/CLodGeometryTypes.h>
#include <BasicRenderer/Streaming/GeometryRequests.h>
#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include <ORGClusterLOD/Runtime/CLodGeometryStore.h>
#include "Integrations/CLod/BrTemplateDisplacement.h"
#include "Runtime/Settings/SettingsManager.h"
#include "RenderPasses/Base/PassReturn.h"
#include <BasicRenderer/Streaming/ArtifactTypes.h>
#include "Runtime/Publication/StateBuildRetry.h"
#include <ORGClusterLOD/Runtime/CLodRuntime.h>
#include "BasicRenderer/Extensions/VirtualGeometry/CLodPagePool.h"
#include "Interfaces/IResourceProvider.h"

class Mesh;
class Skeleton;
class SkeletonManager;
class MeshInstance;
class Material;
namespace org { class DynamicBuffer; }
namespace org { class ResourceGroup; }
namespace org { class BufferView; }
class ViewManager;
namespace org::clod { class ICLodGeometryStorage; }
class MeshManagerCLodGeometryStorage;
namespace br::render { class RendererStateRequestService; class CLodResidencyStorageDirectory; struct GeometryResidencyDelta; struct GeometryResidencyPublication; }
namespace org::services { class BackingPool; struct PublishedBufferVersion; }
namespace br::render {
struct PublishedRendererState;
using VersionedGpuBufferBackingPool = org::services::BackingPool;
using PublishedGpuBufferVersion = org::services::PublishedBufferVersion;
}
namespace org::runtime { class IUploadService; }
class PublishedStateResourceResolver;

// BasicRenderer's side of CLod geometry: the mesh records (PerMeshCB) and material palette rows, the wind type skeletons,
// Mesh and MeshInstance bookkeeping, and the publication of the geometry tables. CLod's own tables, templates and streaming
// are the CLod geometry store's (CLodGeometryStore.h), which it owns; its streaming calls forward there.
class MeshManager : public org::IResourceProvider {
public:
	static std::unique_ptr<MeshManager> CreateUnique() {
		return std::unique_ptr<MeshManager>(new MeshManager());
	}
	~MeshManager();
	bool AddMesh(std::shared_ptr<Mesh>& mesh, bool useMeshletReorderedVertices);
	bool AddMeshInstance(MeshInstance* mesh, bool useMeshletReorderedVertices);
	void RemoveMesh(Mesh* mesh);
	void RemoveMeshInstance(MeshInstance* mesh);

	// False when the tables are still growing: nothing was added, retry later. True when every mesh was tried: one without a
	// PerMesh view was refused, and trying it again gives the same answer.
	bool AddMeshesBulk(const std::vector<std::shared_ptr<Mesh>>& meshes, bool useMeshletReorderedVertices);
	void SetSkeletonManager(SkeletonManager* manager) { m_skeletonManager = manager; }
	void SetRendererStateServices(br::render::RendererStateRequestService* service,
		std::shared_ptr<org::runtime::IUploadService> uploads, std::uint32_t framesInFlight);
	void SetRendererStateRequestService(br::render::RendererStateRequestService* service);
	std::uint64_t PublishDesiredBufferState();
	std::optional<br::render::ArtifactRequirement> DesiredBufferStateRequirement() const;
	// Also reports the geometry mutation sequence the returned cut covers: every
	// journal mutation counted at or below it is contained in that cut.
	std::optional<br::render::ArtifactRequirement> DesiredBufferStateRequirement(std::uint64_t& coverage) const;
	// Sum of the geometry journals' write sequences. Every component only grows,
	// so a cut whose captured sum reaches a value read after some writes contains
	// those writes; the newest cut always reaches the current value.
	[[nodiscard]] std::uint64_t GeometryMutationSequence() const;
	void AcknowledgePublishedBufferState(
		const std::shared_ptr<const br::render::PublishedRendererState>& published);
	org::clod::ICLodGeometryStorage& GetCLodGeometryStorage() noexcept;
	org::clod::CLodGeometryStore& GetCLodGeometryStore() noexcept { return *m_store; }
	const org::clod::CLodGeometryStore& GetCLodGeometryStore() const noexcept { return *m_store; }
	[[nodiscard]] std::optional<br::render::ArtifactVersionHandle>
		GeometryResidencyVersion() const;
	std::vector<br::render::StaticMeshTemplateRegistration> AddStaticMeshTemplatesBulk(const std::vector<br::render::StaticMeshTemplateRequest>& requests);
	// Posts the requests and returns: preparation runs on one serialized consumer, so
	// import workers never wait on the authoring registry. Any thread.
	void PrepareStaticMeshTemplateResourcesAsync(const std::vector<br::render::StaticMeshTemplateRequest>& requests);

	// CLod streaming: the store's (CLodGeometryStore.h has their contracts).
	uint32_t GetCLodMaxTraversalDepth() const { return m_store->GetCLodMaxTraversalDepth(); }
	void GetCLodActiveUniqueAssetGroupRanges(std::vector<org::clod::CLodActiveGroupRange>& outRanges, uint32_t& outMaxGroupIndex) const { m_store->GetCLodActiveUniqueAssetGroupRanges(outRanges, outMaxGroupIndex); }
	void GetCLodCoarsestUniqueAssetGroupRanges(std::vector<org::clod::CLodActiveGroupRange>& outRanges) const { m_store->GetCLodCoarsestUniqueAssetGroupRanges(outRanges); }
	// Slow fallback snapshot for registry/device reset recovery. Normal CLod
	// streaming consumes incremental domain events instead.
	void GetCLodStreamingDomainSnapshot(org::clod::CLodStreamingDomainSnapshot& outSnapshot) const { m_store->GetCLodStreamingDomainSnapshot(outSnapshot); }
	void DrainCLodStreamingDomainEvents(std::vector<org::clod::CLodStreamingDomainEvent>& outEvents, uint64_t& outGeneration) { m_store->DrainCLodStreamingDomainEvents(outEvents, outGeneration); }
	void GetCLodParentGroups(uint32_t groupGlobalIndex, std::vector<uint32_t>& outParentGroups) const { m_store->GetCLodParentGroups(groupGlobalIndex, outParentGroups); }
	void GetCLodChildGroups(uint32_t parentGroupGlobalIndex, std::vector<uint32_t>& outChildGroups) const { m_store->GetCLodChildGroups(parentGroupGlobalIndex, outChildGroups); }
	// The CLOD_BRANCH_* the frame's views take (forked DAGs). With the voxel branch active, parents and children follow
	// it; otherwise the triangle branch's. The streaming system sets this (CLodStreamingSystem::SetActiveBranches).
	void SetCLodActiveBranches(uint32_t branches) noexcept { m_store->SetCLodActiveBranches(branches); }
	uint32_t GetCLodActiveBranches() const noexcept { return m_store->GetCLodActiveBranches(); }
	org::clod::CLodStreamingDebugStats GetCLodStreamingDebugStats() const { return m_store->GetCLodStreamingDebugStats(); }
	// False when the group isn't resident right now. Takes no lock that publication holds.
	bool GetCLodRayTracingGroup(uint32_t groupGlobalIndex, org::clod::CLodRayTracingGroupLookup& out) const { return m_store->GetCLodRayTracingGroup(groupGlobalIndex, out); }
	void ProcessCLodDiskStreamingIO() { m_store->ProcessCLodDiskStreamingIO(); }
	// Drains groups that completed disk streaming since the last call.
	void DrainCompletedCLodDiskStreamingGroups(std::vector<org::clod::CLodDiskStreamingCompletion>& outCompletions) { m_store->DrainCompletedCLodDiskStreamingGroups(outCompletions); }
	// Focused eviction: frees a resident group's page-pool pages, marks it
	// non-resident, and uploads the chunk table.  Returns true on success.
	bool FreeCLodGroupEviction(uint32_t groupGlobalIndex) { return m_store->FreeCLodGroupEviction(groupGlobalIndex); }
	bool EvictCLodGroupResidency(uint32_t groupGlobalIndex, bool clearPageMapEntries) { return m_store->EvictCLodGroupResidency(groupGlobalIndex, clearPageMapEntries); }
	void MarkCLodGroupUnloadable(uint32_t groupGlobalIndex) { m_store->MarkCLodGroupUnloadable(groupGlobalIndex); }
	bool CommitCLodGroupResidency(
		uint32_t groupGlobalIndex,
		const org::clod::ClusterLODGroupChunk& chunk,
		std::span<const uint32_t> meshPageIndices,
		std::span<const org::clod::GroupPageMapEntry> pageMapEntries,
		std::span<const org::clod::PagePool::PageAllocation> pageAllocations,
		uint64_t streamedBytes = 0u) {
		return m_store->CommitCLodGroupResidency(groupGlobalIndex, chunk, meshPageIndices, pageMapEntries, pageAllocations, streamedBytes);
	}
	// Queues disk I/O for a group without any residency side-effects.
	uint32_t QueueCLodGroupDiskIOBatch(const std::vector<org::clod::CLodGroupDiskIOBatchRequest>& requests, std::vector<bool>* outQueuedByRequest = nullptr) { return m_store->QueueCLodGroupDiskIOBatch(requests, outQueuedByRequest); }
	bool QueueCLodGroupDiskIO(uint32_t groupGlobalIndex, const std::vector<bool>& segmentNeedsFetch = {}, const std::vector<uint32_t>& preAllocatedPages = {}, uint32_t priority = 0u, const org::clod::CLodCache::GroupPayloadLayoutMetadata* prefetchedLayout = nullptr) { return m_store->QueueCLodGroupDiskIO(groupGlobalIndex, segmentNeedsFetch, preAllocatedPages, priority, prefetchedLayout); }
	bool TryGetCLodGroupPayloadLayout(uint32_t groupGlobalIndex, org::clod::CLodCache::GroupPayloadLayoutMetadata& outLayout, std::string* outMessage = nullptr) { return m_store->TryGetCLodGroupPayloadLayout(groupGlobalIndex, outLayout, outMessage); }
	bool IsCLodStreamingDirectStorageEnabled() const { return m_store->IsCLodStreamingDirectStorageEnabled(); }
	bool HasPendingCLodDirectStorageLaunches() const { return m_store->HasPendingCLodDirectStorageLaunches(); }
	bool HasPendingCLodDirectStorageUploads() const { return m_store->HasPendingCLodDirectStorageUploads(); }
	std::pair<std::size_t, std::size_t> GetPendingCLodDirectStorageCounts() const { return m_store->GetPendingCLodDirectStorageCounts(); }
	bool LaunchPendingCLodDirectStorageUploads(rhi::Timeline waitTimeline, uint64_t waitValue) { return m_store->LaunchPendingCLodDirectStorageUploads(waitTimeline, waitValue); }
	// Returns true if the group currently has disk I/O queued or in-flight.
	bool IsCLodGroupDiskIOQueued(uint32_t groupGlobalIndex) const { return m_store->IsCLodGroupDiskIOQueued(groupGlobalIndex); }
	// Invalidates all in-flight and queued disk streaming IO (e.g. render graph rebuild).
	void InvalidateCLodDiskStreamingPipeline() { m_store->InvalidateCLodDiskStreamingPipeline(); }
	org::clod::CLodGroupStreamingInfo GetCLodGroupStreamingInfo(uint32_t groupGlobalIndex) const { return m_store->GetCLodGroupStreamingInfo(groupGlobalIndex); }
	// Access the CLod page pool (may be null if no CLod meshes loaded).
	org::clod::PagePool* GetCLodPagePool() const { return m_store->GetCLodPagePool(); }
	std::shared_ptr<org::ResourceGroup> GetCLodSlabResourceGroup() const { return m_store->GetCLodSlabResourceGroup(); }
	void SetCLodStreamingUploadFunction(org::clod::PagePool::UploadFn fn) { m_store->SetCLodStreamingUploadFunction(std::move(fn)); }
	void SetCLodStreamingWakeFunction(std::function<void()> fn) { m_store->SetCLodStreamingWakeFunction(std::move(fn)); }
	void RequestCLodPart(uint32_t standInGroup, uint32_t priority) { m_store->RequestCLodPart(standInGroup, priority); }
	void ServiceCLodParts() { m_store->ServiceCLodParts(); }
	org::clod::CLodPartLoadStats GetCLodPartLoadStats() const { return m_store->GetCLodPartLoadStats(); }
	// Called, on a background thread, when portals open parts that were loaded since: a geometry state has to publish them. Set before
	// anything is added.
	void SetPartsAttachedObserver(std::function<void()> observer) { m_partsAttachedObserver = std::move(observer); }
	uint64_t GetActiveMeshletCount() const { return m_store->GetActiveMeshletCount(); }

	// The displacement bound of every material row that displaces, object units (MaterialManager::SetDisplacementBoundsObserver). Writes
	// the template rows it changes; true when there were any, and a geometry state has to publish them. Any thread.
	bool SetMaterialDisplacementBounds(std::span<const std::pair<uint32_t, float>> bounds);
	// A template's displacement bound now, object units (CLodMeshTemplate::displacementBound). It changes with the material. Any thread.
	float TemplateDisplacementBound(uint32_t meshTemplateIndex) const;
	// By skinning slot, the largest bound of the templates that use it; null when none displaces. Another list when one changes. Any thread.
	std::shared_ptr<const std::vector<float>> SkinDisplacementBounds() const;

	void UpdatePerMeshBuffer(std::unique_ptr<org::BufferView>& view, PerMeshCB& data);
	void UpdatePerMeshInstanceBuffer(std::unique_ptr<org::BufferView>& view, PerMeshInstanceCB& data);
	std::unique_ptr<org::BufferView> AllocatePerMeshOverrideBuffer(const PerMeshCB& data);
	// A scene mesh instance's material row, when its geometry has voxels: the program table builds that row's program's voxel
	// variant at bind, as for static templates (NoteVoxelMaterialRows; Materials_Cutover.md stage 14b).
	void NoteVoxelMaterialRow(const Mesh& mesh, uint32_t materialRow);
	void ReleasePerMeshOverrideBuffer(std::unique_ptr<org::BufferView>& view);
	void SetViewManager(ViewManager* viewManager) { m_pViewManager = viewManager; }

	// Published CLod residency bitsets: built by CLod streaming, required by every
	// geometry cut for the groups its table references. Null until the renderer
	// state services are installed.
	std::shared_ptr<br::render::CLodResidencyStorageDirectory> GetCLodResidencyStorages() const {
		std::lock_guard lock(m_geometryBufferGraphMutex);
		return m_clodResidencyStorages;
	}

	std::shared_ptr<org::Resource> ProvideResource(org::ResourceIdentifier const& key) override;
	std::vector<org::ResourceIdentifier> GetSupportedKeys() override;
	std::shared_ptr<org::IResourceResolver> ProvideResolver(org::ResourceIdentifier const& key) override;
	std::vector<org::ResourceIdentifier> GetSupportedResolverKeys() override;

private:
	MeshManager();
	// The store's tables and BasicRenderer's, as one provider.
	std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::Resource>, org::ResourceIdentifier::Hasher> m_resources;

	// Base meshes
	std::shared_ptr<org::DynamicBuffer> m_perMeshBuffers; // PerMeshCB material records: meshes', material overrides' and palette rows
	// CLod's tables, templates and streaming.
	std::unique_ptr<org::clod::CLodGeometryStore> m_store;

	std::mutex m_materialPaletteMutex;
	std::unordered_map<std::string, uint32_t> m_materialPaletteRows; // palette bytes -> first row
	std::vector<std::unique_ptr<org::BufferView>> m_materialPaletteViews;
	uint32_t AcquireMaterialPaletteRows(const std::vector<org::clod::CLodMaterialPaletteEntry>& palette, uint32_t displacementRow);

	// Held while a template row is written after its registration, so that no write puts an older bound back. No lock is taken under
	// it but the buffers'.
	mutable std::mutex m_templateDisplacementMutex;
	br::render::BrTemplateDisplacement m_templateDisplacement;
	// The material row that a record (a row of m_perMeshBuffers) names.
	void NoteMaterialRecord(uint32_t record, uint32_t materialRow);
	void WriteTemplateRowsLocked(const br::render::BrTemplateDisplacement::ChangedRows& rows);

	// A dynamic instance's template row, by instance (the store streams its mesh for it).
	std::unordered_map<const MeshInstance*, uint32_t> m_clodStreamingInstanceIndexByPtr;
	// Both require the store's authoring mutex.
	void DrainPendingTemplatePrepares();
	// The rows whose geometry in this template has voxels go to rows, those of parts that are not loaded yet to m_voxelRowsByPart.
	void NoteVoxelMaterialRows(const br::render::StaticMeshTemplateRequest& request, std::vector<uint32_t>& rows);
	// True when the part is loaded and has voxels. Of one that is not loaded, the row is noted when it is.
	bool PartHasVoxels(const org::clod::ClusterLODExternalPart& part, uint32_t materialRow);
	void OnPartsAttached(std::span<const org::clod::CLodAttachedPart> parts);
	std::unordered_map<std::string, std::vector<uint32_t>> m_voxelRowsByPart;
	void PrepareStaticMeshTemplateResources(const std::vector<br::render::StaticMeshTemplateRequest>& requests);
	tbb::concurrent_queue<br::render::StaticMeshTemplateRequest> m_pendingTemplatePrepares;
	std::atomic_bool m_templatePrepareScheduled{ false };
	std::shared_ptr<org::clod::ICLodTaskScope> m_templatePrepareScope;
	struct GraphBufferBinding {
		org::ResourceIdentifier identifier;
		std::shared_ptr<org::DynamicBuffer> buffer;
		br::render::ArtifactKey key;
		std::uint64_t catalogVariant = 0;
		std::uint32_t elementStride = 0;
		br::render::ArtifactVersionID submittedVersion{};
		std::shared_ptr<br::render::VersionedGpuBufferBackingPool> backingPool;
		std::shared_ptr<const br::render::PublishedGpuBufferVersion> published;  // last acknowledged
		br::render::ArtifactVersionHandle submittedHandle{};
		std::uint64_t failedBuilds = 0;

		// A revision that failed is never built again, so each failure moves the ones after it up.
		std::uint64_t Revision(std::uint64_t writeSequence) const { return (std::max<std::uint64_t>)(writeSequence, 1u) + failedBuilds; }
	};
	std::vector<GraphBufferBinding> m_graphBufferBindings;
	std::unordered_map<org::ResourceIdentifier, std::shared_ptr<PublishedStateResourceResolver>,
		org::ResourceIdentifier::Hasher> m_graphBufferResolvers;
	std::shared_ptr<org::runtime::IUploadService> m_geometryUploadService;
	mutable std::mutex m_geometryBufferGraphMutex;
	std::atomic_bool m_geometryBufferGraphDirty{ true };
	std::uint64_t m_geometryBufferStateCoverage = 0;
	std::uint64_t m_geometryBufferStateRevision = 0;
	std::uint64_t m_geometryBufferFingerprint = 0;
	br::render::ArtifactVersionHandle m_geometryBufferStateVersion{};
	br::render::StateBuildRetry m_geometryBufferRetry;
	// After the newest state failed to build, drops what failed so that it is posted again. False while the retry waits.
	bool RetireFailedBufferStateLocked();
	std::shared_ptr<br::render::CLodResidencyStorageDirectory> m_clodResidencyStorages;
	// Capacity gate per required group capacity (powers of two), geometry graph mutex.
	std::unordered_map<std::uint32_t, br::render::ArtifactVersionHandle> m_clodResidencyGates;
	std::uint64_t m_clodResidencyGateRevision = 1;
	std::uint32_t m_geometryFramesInFlight = 1;
	SkeletonManager* m_skeletonManager = nullptr;
	std::unordered_map<const Skeleton*, std::shared_ptr<Skeleton>> m_windTypeSkeletons;
	mutable std::mutex m_geometryResidencyPublicationMutex;
	br::render::RendererStateRequestService* m_rendererStateRequests = nullptr;
	std::shared_ptr<br::render::GeometryResidencyPublication> m_geometryResidencyPublication;
	// Declared after the store it feeds, so the store outlives it.
	SettingsManager::Subscription m_clodStreamingDirectStorageSubscription;

	void EnqueueGeometryResidencyDelta(br::render::GeometryResidencyDelta delta);
	// The store's domain-event observer: residency deltas for the published residency.
	void PublishGeometryResidencyDelta(const org::clod::CLodStreamingDomainEvent& event);

	std::function<void()> m_partsAttachedObserver;

	ViewManager* m_pViewManager;
	std::unique_ptr<MeshManagerCLodGeometryStorage> m_clodGeometryStorage;
	// Last, so it goes first: mesh instances that outlive the manager see it expired (MeshInstance::ReleaseResidency).
	std::shared_ptr<const void> m_lifetime = std::make_shared<char>();
};
