#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include <rhi.h>

#include <BasicRenderer/Extensions/VirtualGeometry/CLodGeometryTypes.h>
#include <ORGModuleServices/Modules/FileReadService.h>

// CLod's disk streaming: the queue of group reads, the I/O tasks that read a group's pages from its cache file, and the reads
// straight into the page pool (an IFileReadService batch). Every read that is not CPU code of the cache format goes through the
// IFileReadService: the GPU reads, and the read into memory that follows a failed memory-mapped read. The geometry storage that
// owns the groups and the page pool answers the few questions it has through ICLodDiskStreamingStorage.
namespace br::render {

	// A mesh's CLod cache file as disk streaming reads it. The geometry storage keeps one per mesh; reads in flight share it.
	struct CLodMeshDiskSource {
		ClusterLODCacheSource cacheSource{};
		std::wstring resolvedContainerPath;
		std::vector<ClusterLODGroupDiskLocator> pageDiskLocators;
		std::shared_ptr<const CLodCache::MappedContainerLease> mappedContainerLease;
		std::unique_ptr<std::atomic<uint8_t>[]> mappedPageWarmStates;
		uint32_t mappedPageWarmStateCount = 0u;
	};

	// A group to read, as the storage resolves it when the read is queued.
	struct CLodDiskReadGroup {
		uint32_t groupLocalIndex = 0;
		uint32_t groupsBase = 0;
		uint32_t pageMapBase = 0;
		std::vector<uint32_t> meshPageIndices;
		std::shared_ptr<CLodMeshDiskSource> source;
	};

	// The group a finished read lands in, looked up again when the read completes.
	struct CLodDiskCompletionTarget {
		uint32_t groupLocalIndex = 0;
		uint32_t groupsBase = 0;
		ClusterLODGroupChunk baselineChunk{};
		std::shared_ptr<CLodMeshDiskSource> source;
	};

	class ICLodDiskStreamingStorage {
	public:
		virtual ~ICLodDiskStreamingStorage() = default;
		// The group's read if it needs one. False when the group is unknown, is resident with its pages, has no cache file,
		// or a page of it has no disk locator.
		virtual bool ResolveCLodDiskReadGroup(uint32_t groupGlobalIndex, CLodDiskReadGroup& out) = 0;
		// Held while finished reads become completions.
		virtual std::unique_lock<std::mutex> LockCLodResidency() = 0;
		// Under LockCLodResidency. False when the group is gone.
		virtual bool GetCLodCompletionTarget(uint32_t groupGlobalIndex, CLodDiskCompletionTarget& out) = 0;
		// The pool reads land in; null when there is none.
		virtual PagePool* GetCLodPagePool() const = 0;
	};

	class CLodDiskStreamingPipeline {
	public:
		// fileReads: the host's file reads (GPU reads and reads into memory); null reads through the cache format's CPU code
		// only. It must outlive the pipeline. device makes the GPU reads' completion timeline.
		CLodDiskStreamingPipeline(ICLodDiskStreamingStorage& storage, rhi::Device device, org::modules::IFileReadService* fileReads);
		CLodDiskStreamingPipeline(const CLodDiskStreamingPipeline&) = delete;
		CLodDiskStreamingPipeline& operator=(const CLodDiskStreamingPipeline&) = delete;

		// The clodStreamingEnableDirectStorage setting: allows the file-read service's GPU reads and its reads into memory.
		void SetDirectStorageEnabled(bool enabled) noexcept { m_clodStreamingDirectStorageEnabled.store(enabled, std::memory_order_release); }
		bool IsDirectStorageEnabled() const noexcept { return m_clodStreamingDirectStorageEnabled.load(std::memory_order_acquire); }
		// Bumped by Invalidate; reads queued under an older value complete as failed.
		uint64_t Generation() const noexcept { return m_clodDiskStreamingGeneration.load(std::memory_order_acquire); }

		uint32_t QueueBatch(const std::vector<CLodGroupDiskIOBatchRequest>& requests, std::vector<bool>* outQueuedByRequest = nullptr);
		bool Queue(uint32_t groupGlobalIndex, const std::vector<bool>& segmentNeedsFetch = {}, const std::vector<uint32_t>& preAllocatedPages = {},
			uint32_t priority = 0u, const CLodCache::GroupPayloadLayoutMetadata* prefetchedLayout = nullptr);
		// Dispatches queued reads, turns finished ones into completions and finalizes finished GPU reads.
		void ProcessIO();
		void DrainCompletions(std::vector<CLodDiskStreamingCompletion>& outCompletions);
		bool IsGroupQueued(uint32_t groupGlobalIndex) const;
		bool HasPendingGpuReadLaunches() const;
		bool HasPendingGpuReadUploads() const;
		std::pair<std::size_t, std::size_t> GetPendingGpuReadCounts() const;
		bool LaunchPendingGpuReads(rhi::Timeline waitTimeline, uint64_t waitValue);
		// Waits for GPU reads in flight, then drops every queued, in-flight and finished read. The caller serializes it with
		// the storage's publication.
		void Invalidate();
		void SetWakeFunction(std::function<void()> fn);
		// The queue and result fields of the stats; the storage fills the residency ones.
		void FillDebugStats(CLodStreamingDebugStats& stats) const;

	private:
		struct CLodDiskStreamingRequest {
			uint32_t groupGlobalIndex = 0;
			ClusterLODCacheSource cacheSource{};
			uint32_t groupsBase = 0;
			uint32_t groupLocalIndex = 0;
			std::optional<CLodCache::GroupPayloadLayoutMetadata> prefetchedLayout;
			std::shared_ptr<CLodMeshDiskSource> sharedState;
			uint32_t pageMapBase = 0;
			uint32_t pageCount = 0;
			std::vector<uint32_t> meshPageIndices;
			std::vector<bool> segmentNeedsFetch; // true = fetch from disk; false = reuse existing slab data
			std::vector<uint32_t> preAllocatedPages; // page IDs pre-allocated by the LRU
			std::vector<uint32_t> childLayoutPrefetchGroups;
			bool deferCpuPayloadCopy = false;
			uint64_t generation = 0; // generation at time of request
			uint32_t priority = 0; // streaming priority for I/O dispatch ordering
			uint64_t ioTaskQueuedNs = 0;
		};

		struct CLodDiskStreamingResult {
			uint32_t groupGlobalIndex = 0;
			bool success = false;
			ClusterLODCacheSource cacheSource{};
			std::string uploadPathLabel = "CpuReadThenCpuUpload";
			std::optional<ClusterLODGroupChunk> groupChunkMetadata;
			std::vector<bool> segmentNeedsFetch;
			std::vector<uint32_t> meshPageIndices;
			std::vector<uint32_t> directStoragePageBlobSizes;
			std::vector<uint64_t> directStoragePageBlobOffsets;
			bool directStorageGpuUploadPending = false;
			std::vector<std::vector<std::byte>> pageBlobs;
			std::shared_ptr<const CLodCache::MappedContainerLease> mappedContainer;
			std::vector<uint32_t> mappedPageBlobSizes;
			std::vector<uint64_t> mappedPageBlobOffsets;
			std::vector<uint32_t> preAllocatedPages; // forwarded from request
			std::vector<CLodPrefetchedChildLayout> prefetchedChildLayouts;
			uint64_t generation = 0; // generation at time of request
			uint64_t ioTaskQueuedNs = 0;
			uint64_t ioTaskStartedNs = 0;
			uint64_t ioTaskCompletedNs = 0;
		};

		struct CLodPendingDirectStorageUpload {
			uint32_t groupGlobalIndex = 0;
			uint64_t generation = 0;
			std::shared_ptr<CLodMeshDiskSource> sharedState;
			uint32_t groupLocalIndex = 0;
			ClusterLODGroupChunk chunk{};
			std::vector<PagePool::PageAllocation> pageAllocations;
			std::vector<GroupPageMapEntry> pageMapEntries;
			std::vector<uint32_t> meshPageIndices;
			std::vector<bool> segmentNeedsFetch;
			uint32_t fetchedPageCount = 0;
			uint64_t totalBlobBytes = 0;
			std::string uploadPathLabel = "DirectStorageGpuDirect";
			org::modules::FileReadTicket uploadTicket;
			std::vector<uint32_t> pageIds;
			std::vector<CLodPrefetchedChildLayout> prefetchedChildLayouts;
		};

		struct CLodPendingDirectStorageLaunch {
			uint32_t groupGlobalIndex = 0;
			uint64_t generation = 0;
			ClusterLODCacheSource cacheSource{};
			std::shared_ptr<CLodMeshDiskSource> sharedState;
			uint32_t groupLocalIndex = 0;
			ClusterLODGroupChunk chunk{};
			std::vector<PagePool::PageAllocation> pageAllocations;
			std::vector<GroupPageMapEntry> pageMapEntries;
			std::vector<uint32_t> meshPageIndices;
			std::vector<bool> segmentNeedsFetch;
			std::vector<org::modules::FileReadRegion> copies;
			std::vector<uint32_t> pageIds;
			std::vector<CLodPrefetchedChildLayout> prefetchedChildLayouts;
			uint32_t fetchedPageCount = 0;
			uint64_t totalBlobBytes = 0;
			std::string uploadPathLabel = "DirectStorageGpuDirect";
		};

		enum class DiskStreamingApplyResult {
			Prepared,
			DeferredPendingUpload,
			FailedPermanent,
		};

		void DispatchBatch();
		DiskStreamingApplyResult PrepareCompletedResult(CLodDiskStreamingResult& result, const std::vector<uint32_t>& preAllocatedPages,
			CLodDiskStreamingCompletion& outCompletion);
		void FinalizePendingUploads(uint64_t currentGeneration, std::vector<CLodDiskStreamingCompletion>& outCompletions,
			std::vector<uint32_t>& outFinishedGroups);

		ICLodDiskStreamingStorage& m_storage;
		org::modules::IFileReadService* m_clodFileReads = nullptr;
		std::atomic<bool> m_clodStreamingDirectStorageEnabled{ true };

		// Pending requests waiting to be dispatched (guarded by m_clodDiskStreamingMutex).
		mutable std::mutex m_clodDiskStreamingMutex;
		std::vector<CLodDiskStreamingRequest> m_clodDiskStreamingRequests;
		std::unordered_set<uint32_t> m_clodDiskStreamingQueuedGroups;

		// Generation counter for invalidating in-flight disk IO across rebuilds.
		std::atomic<uint64_t> m_clodDiskStreamingGeneration{ 0 };

		// Guards the results, completions, pending launches and uploads, and the wake function.
		mutable std::mutex m_clodDiskStreamingResultsMutex;
		// Completed results waiting to be applied by ProcessIO.
		std::vector<CLodDiskStreamingResult> m_clodDiskStreamingResults;
		std::vector<CLodDiskStreamingCompletion> m_clodDiskStreamingCompletions;
		std::vector<CLodPendingDirectStorageLaunch> m_clodPendingDirectStorageLaunches;
		std::vector<CLodPendingDirectStorageUpload> m_clodPendingDirectStorageUploads;
		// I/O workers copy the callback while publishing, then invoke it after releasing the lock.
		std::function<void()> m_clodStreamingWakeFn;

		// The timeline the GPU read batches signal on completion.
		rhi::TimelinePtr m_clodDirectStorageCompletionFencePtr;
		rhi::Timeline m_clodDirectStorageCompletionFenceHandle;
		std::atomic<uint64_t> m_clodDirectStorageCompletionFenceCounter{ 0 };
	};

} // namespace br::render
