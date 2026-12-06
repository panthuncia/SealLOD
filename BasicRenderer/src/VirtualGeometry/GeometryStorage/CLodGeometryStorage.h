#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <BasicRenderer/Extensions/VirtualGeometry/CLodGeometryTypes.h>
#include <ORGModuleServices/Modules/FileReadService.h>
#include <CLod/Runtime/CLodPublishedState.h>

// Narrow renderer-scoped storage and residency service used by CLOD streaming.
// It deliberately excludes mesh authoring, scene objects, views and resource
// provider lookup from the streaming worker contract.
class ICLodGeometryStorage {
public:
	virtual ~ICLodGeometryStorage() = default;
	virtual void GetCLodStreamingDomainSnapshot(br::render::CLodStreamingDomainSnapshot&) const = 0;
	virtual void DrainCLodStreamingDomainEvents(
		std::vector<br::render::CLodStreamingDomainEvent>&, uint64_t&) = 0;
	virtual bool TryGetCLodParentGroup(uint32_t, uint32_t&) const = 0;
	virtual void GetCLodChildGroups(uint32_t, std::vector<uint32_t>&) const = 0;
	// The CLOD_BRANCH_* the views take; parents and children of forked DAGs follow it.
	virtual void SetCLodActiveBranches(uint32_t) = 0;
	virtual br::render::CLodStreamingDebugStats GetCLodStreamingDebugStats() const = 0;
	virtual void ProcessCLodDiskStreamingIO() = 0;
	virtual void DrainCompletedCLodDiskStreamingGroups(
		std::vector<br::render::CLodDiskStreamingCompletion>&) = 0;
	virtual bool EvictCLodGroupResidency(uint32_t, bool) = 0;
	virtual bool CommitCLodGroupResidency(uint32_t, const ClusterLODGroupChunk&,
		std::span<const uint32_t>, std::span<const GroupPageMapEntry>,
		std::span<const PagePool::PageAllocation>, uint64_t = 0u) = 0;
	virtual uint32_t QueueCLodGroupDiskIOBatch(
		const std::vector<br::render::CLodGroupDiskIOBatchRequest>&,
		std::vector<bool>* = nullptr) = 0;
	virtual bool QueueCLodGroupDiskIO(uint32_t, const std::vector<bool>& = {},
		const std::vector<uint32_t>& = {}, uint32_t = 0u,
		const CLodCache::GroupPayloadLayoutMetadata* = nullptr) = 0;
	virtual bool TryGetCLodGroupPayloadLayout(uint32_t,
		CLodCache::GroupPayloadLayoutMetadata&, std::string* = nullptr) = 0;
	// Whether groups whose pages are pre-allocated read straight into the page pool (the storage's GPU reads), so their
	// children's layouts are worth prefetching with them.
	virtual bool IsCLodGpuDirectReadEnabled() const = 0;
	// GPU reads prepared but not launched, and launched but not finished.
	virtual std::pair<std::size_t, std::size_t> GetPendingCLodGpuReadCounts() const = 0;
	// Launches every prepared GPU read as one batch that waits for after (the point past the last GPU use of the target
	// pages). False when nothing was launched.
	virtual bool LaunchPendingCLodGpuReads(org::modules::FileReadFencePoint after) = 0;
	virtual void InvalidateCLodDiskStreamingPipeline() = 0;
	virtual br::render::CLodGroupStreamingInfo GetCLodGroupStreamingInfo(uint32_t) const = 0;
	virtual PagePool* GetCLodPagePool() const = 0;
	virtual void SetCLodStreamingUploadFunction(PagePool::UploadFn) = 0;
	virtual void SetCLodStreamingWakeFunction(std::function<void()>) = 0;
	// Where streaming publishes its filled residency bitsets (CLod/Runtime/CLodPublishedState.h); null before the host has one.
	virtual std::shared_ptr<clod::ICLodResidencyPublisher> GetCLodResidencyStorages() const = 0;
};

