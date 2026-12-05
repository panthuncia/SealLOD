#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <rhi.h>

#include "Resources/ResourceIdentifier.h"
#include <BasicRenderer/Extensions/VirtualGeometry/CLodGeometryTypes.h>
#include <BasicRenderer/Extensions/VirtualGeometry/CLodGpuTypes.h>
#include <BasicRenderer/Extensions/VirtualGeometry/CLodMeshAsset.h>
#include <BasicRenderer/Extensions/VirtualGeometry/CLodPagePool.h>
#include <BasicRenderer/Extensions/VirtualGeometry/CLodSceneLayouts.h>
#include <BasicRenderer/Assets/Import/CLodCache.h>
#include "VirtualGeometry/GeometryStorage/CLodDiskStreaming.h"

namespace org { class DynamicBuffer; class ResourceGroup; class BufferView; class Resource; }

// CLod's geometry store: the GPU tables of every registered CLod mesh asset and of the mesh templates that draw them, and the
// streaming state over them (group residency, the page pool and disk streaming). It knows CLod mesh assets
// (CLodMeshAsset.h) and template rows (CLodMeshTemplate), never a host's mesh or material objects: a host registers an asset
// with the facts of its own it needs (the host mesh record row, the mesh identity, the vertex layout), and creates template
// rows whose host fields it fills itself.
//
// Registration is serialized by AuthoringMutex(). A host that writes rows of its own in the same transaction (BasicRenderer:
// its mesh records) holds it across both, so that a publication cut taken under it sees both or neither.
namespace clod {

	// What registering an asset takes besides the asset.
	struct CLodMeshRegistration {
		std::shared_ptr<CLodMeshAsset> asset;
		uint64_t meshIdentity = 0;         // the host's stable mesh identity (CLodMeshMetadata::meshIdentity*)
		bool skinned = false;              // whether the node skinning sidecar is uploaded and required
		// The host's vertex layout, as the asset's pages hold it (CLodMeshMetadata::vertexFlags and siblings).
		uint32_t vertexFlags = 0;
		uint32_t vertexByteSize = 0;       // also the streaming payload's vertex size
		uint32_t numVertices = 0;
		// The assets of the parts the asset's part portals open, in portal order. Each is registered before the asset.
		std::vector<const CLodMeshAsset*> portalParts;
	};

	enum class CLodMeshCheck {
		Ok,
		Empty,            // nothing to upload: neither host geometry nor a disk-backed hierarchy
		Invalid,          // the node skinning header is malformed
		AlreadyUploaded,  // uploaded before (the upload releases the CPU hierarchy, so it can't be uploaded twice)
	};

	// Bytes the registration of a set of assets adds to each table (bulk registration reserves them first).
	struct CLodMeshTableBytes {
		size_t meshes = 0;
		size_t groups = 0;
		size_t segments = 0;
		size_t nodes = 0;
		size_t nodeSkinningInfos = 0;
		size_t nodeBoneIndices = 0;
		size_t assemblyTransforms = 0;
		size_t assemblyMaterialBases = 0;
		size_t assemblyInstances = 0;
		size_t assemblyBoneRemaps = 0;
		size_t assemblyBoneRemapIndices = 0;
		size_t groupChunks = 0;
		size_t levelInfos = 0;
		size_t meshMetadata = 0;
		size_t pageMap = 0;

		void Add(const CLodMeshAsset& asset, bool skinned);
		size_t Total() const;
	};

	// A static template: a mesh template row shared by every instance that draws the asset with one material binding.
	struct CLodStaticTemplateDesc {
		const CLodMeshAsset* asset = nullptr;
		uint64_t meshIdentity = 0;
		CLodMeshTemplate row{};  // host fields filled; the store sets the CLod identity checks
		// The parts the asset's portals open: the template keeps their streaming active.
		std::vector<const CLodMeshAsset*> portalParts;
	};

	struct CLodTemplateRegistration {
		uint32_t meshTemplateIndex = 0;
		uint32_t clodOffsetIndex = 0;
		bool valid = false;
		bool pendingResources = false;  // the tables are growing: retry later
	};

	// A drawn asset's CLod facts for a template that draws it (dynamic instances).
	struct CLodMeshActivation {
		uint32_t clodMeshMetadataIndex = 0;
		bool registered = false;
		bool wasInactive = false;
	};

	// One table the host publishes: its name, buffer, catalog variant and row stride.
	struct CLodStoreTable {
		org::ResourceIdentifier identifier;
		std::shared_ptr<org::DynamicBuffer> buffer;
		uint64_t catalogVariant = 0;
		uint32_t elementStride = 0;
	};

	class CLodGeometryStore final : private br::render::ICLodDiskStreamingStorage {
	public:
		CLodGeometryStore();
		~CLodGeometryStore();
		CLodGeometryStore(const CLodGeometryStore&) = delete;
		CLodGeometryStore& operator=(const CLodGeometryStore&) = delete;

		std::recursive_mutex& AuthoringMutex() const { return m_authoringMutex; }

		// Mesh assets. The caller holds AuthoringMutex().
		CLodMeshCheck CheckMesh(const CLodMeshAsset& asset, bool skinned, bool hasHostGeometry, uint64_t meshIdentity) const;
		bool RegisterMesh(const CLodMeshRegistration& registration);
		bool IsMeshRegistered(const CLodMeshAsset* asset) const;
		// The sum of the asset's meshlets, 0 when it is not registered.
		uint32_t RegisteredMeshletCount(const CLodMeshAsset* asset) const;

		// Bulk registration's capacity: false (and growth requested) when the tables can't take bytes yet.
		bool CanAllocate(const CLodMeshTableBytes& bytes) const;
		void RequestReserve(const CLodMeshTableBytes& bytes);
		void ReserveCpuShadows(const CLodMeshTableBytes& bytes);
		void RequestTemplateReserve(size_t templateRows);
		// Resolves the cache containers of assets about to be registered, off the registration path. Any thread.
		void PrepareContainers(std::span<const std::shared_ptr<CLodMeshAsset>> assets);

		// Static templates (live as long as the store). The caller holds AuthoringMutex().
		std::vector<CLodTemplateRegistration> CreateStaticTemplates(std::span<const CLodStaticTemplateDesc> descs);

		// Dynamic instance templates. The caller holds AuthoringMutex().
		std::unique_ptr<org::BufferView> AddTemplateRow(const CLodMeshTemplate& row);
		void UpdateTemplateRow(std::unique_ptr<org::BufferView>& view, CLodMeshTemplate& row);
		void ReleaseTemplateRow(const org::BufferView* view);
		// Counts one more template drawing asset (its streaming becomes active with the first).
		CLodMeshActivation ActivateMesh(const CLodMeshAsset* asset);
		std::unique_ptr<org::BufferView> AddOffsetsRow(uint32_t clodMeshMetadataIndex);
		void ReleaseOffsetsRow(const org::BufferView* view);
		// Streams the asset's groups for the template at meshTemplateIndex until UntrackInstance. False when the asset has
		// no groups to stream (nothing to untrack).
		bool TrackInstance(uint32_t meshTemplateIndex, const CLodMeshAsset* asset, bool wasInactive);
		void UntrackInstance(uint32_t meshTemplateIndex);
		void AddActiveMeshlets(int64_t meshlets) { m_activeMeshletCount += static_cast<uint64_t>(meshlets); }
		uint64_t GetActiveMeshletCount() const { return m_activeMeshletCount; }

		// Tables, for the host's graph and publication. PublishedTables() is in publication order (catalog variants 2-17).
		const std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::Resource>, org::ResourceIdentifier::Hasher>& Resources() const { return m_resources; }
		std::vector<CLodStoreTable> PublishedTables() const;

		// Streaming events go out through observer (the host's residency publication), in the order they happen.
		void SetDomainEventObserver(std::function<void(const br::render::CLodStreamingDomainEvent&)> observer);
		void SetDirectStorageEnabled(bool enabled);
		uint64_t DiskStreamingGeneration() const;
		std::shared_ptr<PagePool> GetCLodPagePoolShared() const { return m_clodPagePool; }

		uint32_t GetCLodMaxTraversalDepth() const { return m_clodActiveMaxTraversalDepth.load(std::memory_order_acquire); }
		void GetCLodActiveUniqueAssetGroupRanges(std::vector<br::render::CLodActiveGroupRange>& outRanges, uint32_t& outMaxGroupIndex) const;
		void GetCLodCoarsestUniqueAssetGroupRanges(std::vector<br::render::CLodActiveGroupRange>& outRanges) const;
		void GetCLodStreamingDomainSnapshot(br::render::CLodStreamingDomainSnapshot& outSnapshot) const;
		void DrainCLodStreamingDomainEvents(std::vector<br::render::CLodStreamingDomainEvent>& outEvents, uint64_t& outGeneration);
		bool TryGetCLodParentGroup(uint32_t groupGlobalIndex, uint32_t& outParentGlobalIndex) const;
		void GetCLodChildGroups(uint32_t parentGroupGlobalIndex, std::vector<uint32_t>& outChildGroups) const;
		void SetCLodActiveBranches(uint32_t branches) noexcept { m_clodActiveBranches.store(branches, std::memory_order_release); }
		uint32_t GetCLodActiveBranches() const noexcept { return m_clodActiveBranches.load(std::memory_order_acquire); }
		void PatchCLodGroupError(uint32_t groupGlobalIndex, float error);
		br::render::CLodStreamingDebugStats GetCLodStreamingDebugStats() const;
		bool GetCLodRayTracingGroup(uint32_t groupGlobalIndex, br::render::CLodRayTracingGroupLookup& out) const;
		void ProcessCLodDiskStreamingIO();
		void DrainCompletedCLodDiskStreamingGroups(std::vector<br::render::CLodDiskStreamingCompletion>& outCompletions);
		bool FreeCLodGroupEviction(uint32_t groupGlobalIndex);
		bool EvictCLodGroupResidency(uint32_t groupGlobalIndex, bool clearPageMapEntries);
		bool CommitCLodGroupResidency(
			uint32_t groupGlobalIndex,
			const ClusterLODGroupChunk& chunk,
			std::span<const uint32_t> meshPageIndices,
			std::span<const GroupPageMapEntry> pageMapEntries,
			std::span<const PagePool::PageAllocation> pageAllocations,
			uint64_t streamedBytes = 0u);
		uint32_t QueueCLodGroupDiskIOBatch(const std::vector<br::render::CLodGroupDiskIOBatchRequest>& requests, std::vector<bool>* outQueuedByRequest = nullptr);
		bool QueueCLodGroupDiskIO(uint32_t groupGlobalIndex, const std::vector<bool>& segmentNeedsFetch = {}, const std::vector<uint32_t>& preAllocatedPages = {}, uint32_t priority = 0u, const CLodCache::GroupPayloadLayoutMetadata* prefetchedLayout = nullptr);
		bool TryGetCLodGroupPayloadLayout(uint32_t groupGlobalIndex, CLodCache::GroupPayloadLayoutMetadata& outLayout, std::string* outMessage = nullptr);
		bool IsCLodStreamingDirectStorageEnabled() const { return m_clodDiskStreaming->IsDirectStorageEnabled(); }
		bool HasPendingCLodDirectStorageLaunches() const;
		bool HasPendingCLodDirectStorageUploads() const;
		std::pair<std::size_t, std::size_t> GetPendingCLodDirectStorageCounts() const;
		bool LaunchPendingCLodDirectStorageUploads(rhi::Timeline waitTimeline, uint64_t waitValue);
		bool IsCLodGroupDiskIOQueued(uint32_t groupGlobalIndex) const;
		void InvalidateCLodDiskStreamingPipeline();
		br::render::CLodGroupStreamingInfo GetCLodGroupStreamingInfo(uint32_t groupGlobalIndex) const;

		PagePool* GetCLodPagePool() const override { return m_clodPagePool.get(); }
		std::shared_ptr<org::ResourceGroup> GetCLodSlabResourceGroup() const {
			return m_clodPagePool ? m_clodPagePool->GetSlabResourceGroup() : nullptr;
		}
		void SetCLodStreamingUploadFunction(PagePool::UploadFn fn);
		void SetCLodStreamingWakeFunction(std::function<void()> fn);

	private:
		// The disk source (br::render::CLodMeshDiskSource) is the part CLod disk streaming reads.
		struct CLodSharedStreamingState : br::render::CLodMeshDiskSource {
			struct ResidentGroupAllocations {
				// Per-child page allocations (one page per child)
				std::vector<PagePool::PageAllocation> pageAllocations;

				void Reset() {
					pageAllocations.clear();
				}
			};

			uint32_t maxTraversalDepth = 0;
			uint32_t vertexByteSize = 0;
			std::vector<ClusterLODRuntimeSummary::GroupChunkHint> groupChunkHints;
			std::unique_ptr<org::BufferView> ownedMeshMetadataView;
			uint32_t clodMeshMetadataIndex = 0;
			uint32_t groupsBase = 0;
			uint32_t groupCount = 0;
			std::unique_ptr<org::BufferView> ownedGroupChunksView;
			std::unique_ptr<org::BufferView> ownedAssemblyMaterialBasesView;
			org::BufferView* groupChunksView = nullptr;
			std::vector<ClusterLODGroupChunk> baselineGroupChunks;
			std::vector<uint8_t> groupResidentFlags;
			std::vector<ResidentGroupAllocations> residentGroupAllocations;
			uint32_t activeInstanceCount = 0;

			// Copies of hierarchy data needed at streaming-apply time.
			// (The asset releases its CPU copies after setup via ReleaseHierarchyCpuData.)
			std::vector<ClusterLODGroup> groups;
			std::vector<ClusterLODGroupSegment> segments;
			std::vector<uint32_t> groupPageReferences;
			std::vector<uint32_t> groupPageReferenceOffsets;

			// Parent-child mapping and original error values, copied from
			// the runtime summary at registration so that the streaming
			// domain snapshot always has reliable data regardless of asset
			// lifetime or summary state.
			std::vector<int32_t> parentGroupByLocal;
			std::vector<std::vector<uint32_t>> childrenByLocalParent;
			// A forked DAG's voxel-branch parents and children (ClusterLODRuntimeSummary::voxelParentGroupByLocal). Empty
			// when the mesh is not forked.
			std::vector<int32_t> voxelParentGroupByLocal;
			std::vector<std::vector<uint32_t>> voxelChildrenByLocalParent;
			std::vector<float> groupErrorByLocal;
			std::vector<ClusterLODRuntimeSummary::GroupRange> coarsestRanges;

			// GroupPageMap buffer view for this mesh's page map entries.
			std::unique_ptr<org::BufferView> ownedPageMapView;
			uint32_t pageMapGlobalBase = 0; // global offset into GroupPageMap buffer
			uint32_t totalPageMapEntries = 0;
			std::vector<GroupPageMapEntry> pageMapEntriesCPU; // CPU mirror for UpdateView
		};

		// One registered asset: its hierarchy table views, and its streaming state once it has one.
		struct RegisteredMesh {
			std::unique_ptr<org::BufferView> groupsView;
			std::unique_ptr<org::BufferView> segmentsView;
			std::unique_ptr<org::BufferView> nodesView;
			std::unique_ptr<org::BufferView> nodeSkinningInfosView;
			std::unique_ptr<org::BufferView> nodeBoneIndicesView;
			std::unique_ptr<org::BufferView> assemblyTransformsView;
			std::unique_ptr<org::BufferView> assemblyInstancesView;
			std::unique_ptr<org::BufferView> assemblyBoneRemapsView;
			std::unique_ptr<org::BufferView> assemblyBoneRemapIndicesView;
			std::vector<const CLodMeshAsset*> portalParts;
			std::shared_ptr<CLodSharedStreamingState> streaming;
		};

		struct CLodSharedStreamingRange {
			uint32_t begin = 0;
			uint32_t end = 0;
			std::shared_ptr<CLodSharedStreamingState> state;
		};

		// Global group index -> shared streaming state, readable from any thread without a lock. Writers hold
		// m_authoringMutex. The index space is cut into chunks of 4096 groups; each chunk holds the ranges
		// that overlap it, sorted by begin, as an immutable vector swapped in atomically. A write therefore costs the
		// chunks its range touches, never the scene, and a read is one atomic load and a binary search.
		class CLodGroupRangeIndex {
		public:
			CLodGroupRangeIndex() = default;
			CLodGroupRangeIndex(const CLodGroupRangeIndex&) = delete;
			CLodGroupRangeIndex& operator=(const CLodGroupRangeIndex&) = delete;
			~CLodGroupRangeIndex();
			void Insert(const CLodSharedStreamingRange& range);
			// Removes the range [begin, end) if it still belongs to state.
			void Remove(uint32_t begin, uint32_t end, const CLodSharedStreamingState* state);
			std::shared_ptr<CLodSharedStreamingState> Find(uint32_t groupGlobalIndex, uint32_t& outGroupLocalIndex) const;

		private:
			using Chunk = std::vector<CLodSharedStreamingRange>;
			using ChunkSlot = std::atomic<std::shared_ptr<const Chunk>>;
			static constexpr uint32_t kChunkShift = 12u;
			static constexpr uint32_t kBlockShift = 10u;
			static constexpr uint32_t kBlockCount = 256u; // 2^30 groups.
			struct Block {
				std::array<ChunkSlot, 1u << kBlockShift> chunks;
			};
			ChunkSlot* WritableSlot(uint32_t chunk);
			const ChunkSlot* ReadableSlot(uint32_t chunk) const;
			template <typename Edit> void EditChunks(uint32_t begin, uint32_t end, Edit&& edit);
			std::array<std::atomic<Block*>, kBlockCount> m_blocks{};
		};

		struct CLodStreamingInstanceState {
			uint32_t meshInstanceIndex = 0;
			uint32_t groupsBase = 0;
			uint32_t groupCount = 0;
			std::shared_ptr<CLodSharedStreamingState> sharedMeshState;
		};

		struct PreparedCLodContainer {
			std::weak_ptr<CLodMeshAsset> asset;
			std::wstring resolvedPath;
			std::shared_ptr<const CLodCache::MappedContainerLease> lease;
			uint32_t pageCount = 0;
		};

		std::shared_ptr<CLodSharedStreamingState> FindSharedState(const CLodMeshAsset* asset) const;
		void RaiseActiveMaxTraversalDepth(uint32_t meshTraversalDepth);

		std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::Resource>, org::ResourceIdentifier::Hasher> m_resources;

		std::shared_ptr<org::DynamicBuffer> m_meshTemplates;
		std::shared_ptr<org::DynamicBuffer> m_perMeshInstanceClodOffsets;
		std::shared_ptr<org::DynamicBuffer> m_clodSharedGroupChunks;
		std::shared_ptr<org::DynamicBuffer> m_clodMeshMetadata;
		std::shared_ptr<org::DynamicBuffer> m_clodHierarchyLevelInfos;
		std::shared_ptr<org::DynamicBuffer> m_clusterLODGroups;
		std::shared_ptr<org::DynamicBuffer> m_clusterLODSegments;
		std::shared_ptr<org::DynamicBuffer> m_clusterLODNodes;
		std::shared_ptr<org::DynamicBuffer> m_clusterLODNodeSkinningInfos;
		std::shared_ptr<org::DynamicBuffer> m_clusterLODNodeBoneIndices;
		std::shared_ptr<org::DynamicBuffer> m_clusterLODAssemblyTransforms;
		std::shared_ptr<org::DynamicBuffer> m_clusterLODAssemblyInstances;
		std::shared_ptr<org::DynamicBuffer> m_clusterLODAssemblyBoneRemaps;
		std::shared_ptr<org::DynamicBuffer> m_clusterLODAssemblyBoneRemapIndices;
		std::shared_ptr<org::DynamicBuffer> m_clodGroupPageMap;
		std::shared_ptr<org::DynamicBuffer> m_clodAssemblyMaterialBases; // uint per assembly transform
		uint64_t m_activeMeshletCount = 0;

		std::mutex m_preparedCLodContainersMutex;
		std::unordered_map<const CLodMeshAsset*, PreparedCLodContainer> m_preparedCLodContainers;

		std::unordered_map<uint32_t, CLodStreamingInstanceState> m_clodStreamingStateByInstanceIndex;
		std::unordered_map<const CLodMeshAsset*, RegisteredMesh> m_registeredMeshes;
		// Serializes the mutable authoring registry. Render consumers never acquire
		// this lock; they consume immutable geometry-buffer versions from a frame snapshot.
		mutable std::recursive_mutex m_authoringMutex;
		CLodGroupRangeIndex m_clodGroupRangeIndex;
		mutable std::mutex m_clodStreamingDomainEventsMutex;
		std::vector<br::render::CLodStreamingDomainEvent> m_clodStreamingDomainEvents;
		std::atomic<uint64_t> m_clodStreamingDomainEventGeneration{0};
		std::atomic<uint32_t> m_clodActiveBranches{ 3u };
		std::function<void(const br::render::CLodStreamingDomainEvent&)> m_domainEventObserver;
		std::unique_ptr<br::render::CLodDiskStreamingPipeline> m_clodDiskStreaming;

		// Incremental debug-stats counters — updated in place by residency mutations.
		std::atomic<uint32_t> m_debugResidentGroups{0};
		std::atomic<uint32_t> m_debugResidentAllocations{0};
		std::atomic<uint64_t> m_debugResidentAllocationBytes{0};
		std::atomic<uint64_t> m_debugTotalStreamedBytes{0};
		std::atomic<uint32_t> m_clodActiveMaxTraversalDepth{0};

		PagePool::UploadFn m_clodStreamingUploadFn;

		// Guards CLodSharedStreamingState interiors (groupResidentFlags,
		// baselineGroupChunks, residentGroupAllocations),
		// m_clodPagePool, and m_clodSharedGroupChunks UpdateView calls.
		mutable std::mutex m_clodResidencyMutex;

		// br::render::ICLodDiskStreamingStorage (GetCLodPagePool is the public one above).
		bool ResolveCLodDiskReadGroup(uint32_t groupGlobalIndex, br::render::CLodDiskReadGroup& out) override;
		std::unique_lock<std::mutex> LockCLodResidency() override { return std::unique_lock<std::mutex>(m_clodResidencyMutex); }
		bool GetCLodCompletionTarget(uint32_t groupGlobalIndex, br::render::CLodDiskCompletionTarget& out) override;

		void UploadCLodGroupChunkTable(const CLodSharedStreamingState& state);
		void UploadCLodGroupChunk(const CLodSharedStreamingState& state, uint32_t groupLocalIndex);
		void UploadCLodGroupPageMapRange(
			CLodSharedStreamingState& state,
			uint32_t pageMapOffset,
			std::span<const GroupPageMapEntry> pageMapEntries);
		bool IsCLodGroupResident(const CLodSharedStreamingState& state, uint32_t groupLocalIndex) const;
		bool IsCLodMeshPageReferencedByResidentGroup(const CLodSharedStreamingState& state, uint32_t meshPageIndex) const;
		void DeallocateCLodGroupChunkAllocations(CLodSharedStreamingState& state, uint32_t groupLocalIndex);
		void ReleaseAllCLodGroupChunkAllocations(CLodSharedStreamingState& state);
		static void ZeroCLodGroupChunkCounts(ClusterLODGroupChunk& chunk);
		bool ApplyCLodGroupEviction(CLodSharedStreamingState& state, uint32_t groupLocalIndex, bool clearPageMapEntries);

		void PublishCLodStreamingDomainEvent(br::render::CLodStreamingDomainEvent event);
		void PublishCLodStreamingDomainEventForSharedState(br::render::CLodStreamingDomainEventKind kind, const std::shared_ptr<CLodSharedStreamingState>& sharedState);
		void RecomputeCLodActiveMaxTraversalDepth();
		std::shared_ptr<CLodSharedStreamingState> FindCLodSharedStreamingStateByGlobalGroup(uint32_t groupGlobalIndex, uint32_t& outGroupLocalIndex) const {
			return m_clodGroupRangeIndex.Find(groupGlobalIndex, outGroupLocalIndex);
		}
		std::vector<uint32_t> GetCLodGroupMeshPageIndices(const CLodSharedStreamingState& state, uint32_t groupLocalIndex) const;
		std::vector<uint32_t> GetCLodGroupPageMapOffsets(const CLodSharedStreamingState& state, uint32_t groupLocalIndex) const;

		// Page pool for CLod streaming
		std::shared_ptr<PagePool> m_clodPagePool;
	};

} // namespace clod
