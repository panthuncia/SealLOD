#pragma once
#include "Integrations/CLod/MeshManager.h"
#include "Integrations/CLod/Publication/CLodResidencyStorageArtifacts.h"
#include <ORGClusterLOD/Runtime/CLodGeometryStorage.h>

class MeshManagerCLodGeometryStorage final : public org::clod::ICLodGeometryStorage {
public:
	explicit MeshManagerCLodGeometryStorage(MeshManager& owner) : m_owner(owner) {}
	void GetCLodStreamingDomainSnapshot(org::clod::CLodStreamingDomainSnapshot& value) const override { m_owner.GetCLodStreamingDomainSnapshot(value); }
	void DrainCLodStreamingDomainEvents(std::vector<org::clod::CLodStreamingDomainEvent>& value, uint64_t& generation) override { m_owner.DrainCLodStreamingDomainEvents(value, generation); }
	void GetCLodParentGroups(uint32_t group, std::vector<uint32_t>& parents) const override { m_owner.GetCLodParentGroups(group, parents); }
	void GetCLodChildGroups(uint32_t group, std::vector<uint32_t>& children) const override { m_owner.GetCLodChildGroups(group, children); }
	void SetCLodActiveBranches(uint32_t branches) override { m_owner.SetCLodActiveBranches(branches); }
	org::clod::CLodStreamingDebugStats GetCLodStreamingDebugStats() const override { return m_owner.GetCLodStreamingDebugStats(); }
	void ProcessCLodDiskStreamingIO() override { m_owner.ProcessCLodDiskStreamingIO(); }
	void DrainCompletedCLodDiskStreamingGroups(std::vector<org::clod::CLodDiskStreamingCompletion>& value) override { m_owner.DrainCompletedCLodDiskStreamingGroups(value); }
	bool EvictCLodGroupResidency(uint32_t group, bool clear) override { return m_owner.EvictCLodGroupResidency(group, clear); }
	void MarkCLodGroupUnloadable(uint32_t group) override { m_owner.MarkCLodGroupUnloadable(group); }
	bool CommitCLodGroupResidency(uint32_t group, const org::clod::ClusterLODGroupChunk& chunk,
		std::span<const uint32_t> indices, std::span<const org::clod::GroupPageMapEntry> entries,
		std::span<const org::clod::PagePool::PageAllocation> allocations, uint64_t bytes) override {
		return m_owner.CommitCLodGroupResidency(group, chunk, indices, entries, allocations, bytes);
	}
	uint32_t QueueCLodGroupDiskIOBatch(const std::vector<org::clod::CLodGroupDiskIOBatchRequest>& requests, std::vector<bool>* queued) override { return m_owner.QueueCLodGroupDiskIOBatch(requests, queued); }
	bool QueueCLodGroupDiskIO(uint32_t group, const std::vector<bool>& fetch,
		const std::vector<uint32_t>& pages, uint32_t priority,
		const org::clod::CLodCache::GroupPayloadLayoutMetadata* layout) override {
		return m_owner.QueueCLodGroupDiskIO(group, fetch, pages, priority, layout);
	}
	bool TryGetCLodGroupPayloadLayout(uint32_t group,
		org::clod::CLodCache::GroupPayloadLayoutMetadata& layout, std::string* message) override {
		return m_owner.TryGetCLodGroupPayloadLayout(group, layout, message);
	}
	bool IsCLodGpuDirectReadEnabled() const override { return m_owner.IsCLodStreamingDirectStorageEnabled(); }
	std::pair<std::size_t, std::size_t> GetPendingCLodGpuReadCounts() const override { return m_owner.GetPendingCLodDirectStorageCounts(); }
	bool LaunchPendingCLodGpuReads(org::modules::FileReadFencePoint after) override { return m_owner.LaunchPendingCLodDirectStorageUploads(after.timeline, after.value); }
	void InvalidateCLodDiskStreamingPipeline() override { m_owner.InvalidateCLodDiskStreamingPipeline(); }
	org::clod::CLodGroupStreamingInfo GetCLodGroupStreamingInfo(uint32_t group) const override { return m_owner.GetCLodGroupStreamingInfo(group); }
	org::clod::PagePool* GetCLodPagePool() const override { return m_owner.GetCLodPagePool(); }
	void SetCLodStreamingUploadFunction(org::clod::PagePool::UploadFn fn) override { m_owner.SetCLodStreamingUploadFunction(std::move(fn)); }
	void SetCLodStreamingWakeFunction(std::function<void()> fn) override { m_owner.SetCLodStreamingWakeFunction(std::move(fn)); }
	void RequestCLodPart(uint32_t standInGroup, uint32_t priority) override { m_owner.RequestCLodPart(standInGroup, priority); }
	void ServiceCLodParts() override { m_owner.ServiceCLodParts(); }
	std::shared_ptr<org::clod::ICLodResidencyPublisher> GetCLodResidencyStorages() const override { return m_owner.GetCLodResidencyStorages(); }

private:
	MeshManager& m_owner;
};
