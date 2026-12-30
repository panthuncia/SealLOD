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
	void SetCLodActiveBranches(uint32_t branches) override { m_owner.SetCLodActiveBranches(branches); }
	org::clod::CLodStreamingDebugStats GetCLodStreamingDebugStats() const override { return m_owner.GetCLodStreamingDebugStats(); }
	void ProcessCLodDiskStreamingIO() override { m_owner.ProcessCLodDiskStreamingIO(); }
	void QueueCLodPageReads(std::vector<org::clod::CLodPageReadRequest> requests, std::vector<bool>& accepted) override { m_owner.QueueCLodPageReads(std::move(requests), accepted); }
	void DrainCompletedCLodPageReads(std::vector<org::clod::CLodPageReadCompletion>& value) override { m_owner.DrainCompletedCLodPageReads(value); }
	void SetCLodRootPageAddress(uint32_t part, uint32_t address) override { m_owner.SetCLodRootPageAddress(part, address); }
	void SetCLodPageAddresses(uint32_t part, uint32_t entry, std::span<const uint32_t> addresses) override { m_owner.SetCLodPageAddresses(part, entry, addresses); }
	bool IsCLodGpuDirectReadEnabled() const override { return m_owner.IsCLodStreamingDirectStorageEnabled(); }
	std::pair<std::size_t, std::size_t> GetPendingCLodGpuReadCounts() const override { return m_owner.GetPendingCLodDirectStorageCounts(); }
	bool LaunchPendingCLodGpuReads(org::modules::FileReadFencePoint after) override { return m_owner.LaunchPendingCLodDirectStorageUploads(after.timeline, after.value); }
	void InvalidateCLodDiskStreamingPipeline() override { m_owner.InvalidateCLodDiskStreamingPipeline(); }
	org::clod::PagePool* GetCLodPagePool() const override { return m_owner.GetCLodPagePool(); }
	void SetCLodStreamingUploadFunction(org::clod::PagePool::UploadFn fn) override { m_owner.SetCLodStreamingUploadFunction(std::move(fn)); }
	void SetCLodStreamingWakeFunction(std::function<void()> fn) override { m_owner.SetCLodStreamingWakeFunction(std::move(fn)); }
	void RequestCLodPart(uint32_t standInPart, uint32_t priority) override { m_owner.RequestCLodPart(standInPart, priority); }
	void ServiceCLodParts() override { m_owner.ServiceCLodParts(); }
	std::shared_ptr<org::clod::ICLodResidencyPublisher> GetCLodResidencyStorages() const override { return m_owner.GetCLodResidencyStorages(); }

private:
	MeshManager& m_owner;
};
