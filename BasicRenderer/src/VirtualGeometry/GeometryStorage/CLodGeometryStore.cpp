#include "VirtualGeometry/GeometryStorage/CLodGeometryStore.h"

#include "Resources/ResourceGroup.h"
#include "BasicRenderer/Extensions/Buffers/BufferView.h"
#include "BasicRenderer/Extensions/Buffers/DynamicBuffer.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodRuntime.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include <BasicRenderer/Extensions/VirtualGeometry/CLodHost.h>
#include <BasicRenderer/Modules/BrModuleHost.h>
#include <ORGModuleServices/Modules/FileReadService.h>
#include <ORGModuleServices/Modules/ModuleHost.h>
#include "Render/MemoryIntrospectionAPI.h"
#include <BasicTelemetry/Telemetry.h>
#include <spdlog/spdlog.h>
#include <tracy/Tracy.hpp>
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <span>
#include <unordered_set>

namespace clod {

namespace {

size_t ReserveBytesWithImportHeadroom(size_t requestedBytes, size_t minimumHeadroomBytes) {
	if (requestedBytes == 0) {
		return 0;
	}
	return requestedBytes + std::max(requestedBytes * 3u, minimumHeadroomBytes);
}

// CLod disk streaming's file reads: the CLod module host's service when a host is set and offers one, the renderer's
// DirectStorage service otherwise.
org::modules::IFileReadService* ResolveCLodFileReadService() {
	if (org::modules::IModuleHost* host = br::render::CLodModuleHost()) {
		if (auto* service = host->GetService<org::modules::IFileReadService>()) {
			return service;
		}
	}
	return &br::GetDirectStorageFileReadService();
}

uint32_t TotalPageMapEntries(const CLodMeshAsset& asset) {
	uint32_t totalPageMapEntries = 0;
	for (const auto& group : asset.Groups()) {
		totalPageMapEntries = std::max(totalPageMapEntries, group.pageMapBase + group.pageCount);
	}
	return totalPageMapEntries;
}

}

void CLodMeshTableBytes::Add(const CLodMeshAsset& asset, bool skinned) {
	++meshes;
	groups += asset.Groups().size() * sizeof(ClusterLODGroup);
	segments += asset.Segments().size() * sizeof(ClusterLODGroupSegment);
	nodes += asset.Nodes().size() * sizeof(ClusterLODNode);
	if (skinned) {
		nodeSkinningInfos += asset.NodeSkinningInfos().size() * sizeof(ClusterLODNodeSkinningInfo);
		nodeBoneIndices += std::max<size_t>(asset.NodeBoneIndices().size(), 1u) * sizeof(uint32_t);
	}
	assemblyTransforms += asset.AssemblyTransforms().size() * sizeof(ClusterLODAssemblyTransform);
	assemblyMaterialBases += asset.AssemblyTransforms().size() * sizeof(uint32_t);
	assemblyInstances += asset.AssemblyInstances().size() * sizeof(ClusterLODAssemblyInstance);
	assemblyBoneRemaps += asset.AssemblyBoneRemaps().size() * sizeof(ClusterLODAssemblyBoneRemap);
	assemblyBoneRemapIndices += asset.AssemblyBoneRemapIndices().size() * sizeof(uint32_t);
	groupChunks += asset.GroupChunkHints().size() * sizeof(ClusterLODGroupChunk);
	levelInfos += asset.LodLevelRoots().size() * sizeof(CLodHierarchyLevelInfo);
	meshMetadata += sizeof(CLodMeshMetadata);
	pageMap += static_cast<size_t>(TotalPageMapEntries(asset)) * sizeof(GroupPageMapEntry);
}

size_t CLodMeshTableBytes::Total() const {
	return groups + segments + nodes + nodeSkinningInfos + nodeBoneIndices + assemblyTransforms + assemblyInstances +
		assemblyBoneRemaps + assemblyBoneRemapIndices + groupChunks + levelInfos + meshMetadata + pageMap;
}

CLodGeometryStore::CLodGeometryStore() {
	m_clodDiskStreaming = std::make_unique<br::render::CLodDiskStreamingPipeline>(
		static_cast<br::render::ICLodDiskStreamingStorage&>(*this),
		clod::CLodDevice(),
		ResolveCLodFileReadService());

	m_meshTemplates = org::DynamicBuffer::CreateShared(sizeof(CLodMeshTemplate), 1, "perMeshInstanceBuffers");

	// Cluster LOD data
	m_perMeshInstanceClodOffsets = org::DynamicBuffer::CreateShared(sizeof(MeshInstanceClodOffsets), 10000, "perMeshInstanceClodOffsets");
	m_clodSharedGroupChunks = org::DynamicBuffer::CreateShared(sizeof(ClusterLODGroupChunk), 10000, "clodSharedGroupChunks");
	m_clodMeshMetadata = org::DynamicBuffer::CreateShared(sizeof(CLodMeshMetadata), 10000, "clodMeshMetadata");
	m_clodHierarchyLevelInfos = org::DynamicBuffer::CreateShared(sizeof(CLodHierarchyLevelInfo), 10000, "clodHierarchyLevelInfos");
	m_clusterLODGroups = org::DynamicBuffer::CreateShared(sizeof(ClusterLODGroup), 10000, "clusterLODGroups");
	m_clusterLODSegments = org::DynamicBuffer::CreateShared(sizeof(ClusterLODGroupSegment), 10000, "clusterLODSegments");
	m_clusterLODNodes = org::DynamicBuffer::CreateShared(sizeof(ClusterLODNode), 10000, "clusterLODNodes");
	m_clusterLODNodeSkinningInfos = org::DynamicBuffer::CreateShared(sizeof(ClusterLODNodeSkinningInfo), 10000, "clusterLODNodeSkinningInfos");
	m_clusterLODNodeBoneIndices = org::DynamicBuffer::CreateShared(sizeof(uint32_t), 10000, "clusterLODNodeBoneIndices");
	m_clusterLODAssemblyTransforms = org::DynamicBuffer::CreateShared(sizeof(ClusterLODAssemblyTransform), 10000, "clusterLODAssemblyTransforms");
	m_clusterLODAssemblyInstances = org::DynamicBuffer::CreateShared(sizeof(ClusterLODAssemblyInstance), 10000, "clusterLODAssemblyInstances");
	m_clusterLODAssemblyBoneRemaps = org::DynamicBuffer::CreateShared(sizeof(ClusterLODAssemblyBoneRemap), 10000, "clusterLODAssemblyBoneRemaps");
	m_clusterLODAssemblyBoneRemapIndices = org::DynamicBuffer::CreateShared(sizeof(uint32_t), 10000, "clusterLODAssemblyBoneRemapIndices");
	m_clodGroupPageMap = org::DynamicBuffer::CreateShared(sizeof(GroupPageMapEntry), 10000, "clodGroupPageMap");
	m_clodAssemblyMaterialBases = org::DynamicBuffer::CreateShared(sizeof(uint32_t), 10000, "clodAssemblyMaterialBases");

	m_clodSharedGroupChunks->SetUploadPolicyTag(org::runtime::UploadPolicyTag::Coalesced);
	m_clodGroupPageMap->SetUploadPolicyTag(org::runtime::UploadPolicyTag::Coalesced);

	// Tag resources for memory statistics
	org::memory::SetResourceUsageHint(*m_meshTemplates, "PerMesh, PerMeshInstance, PerObject");
	org::memory::SetResourceUsageHint(*m_perMeshInstanceClodOffsets, "Cluster LOD data");
	org::memory::SetResourceUsageHint(*m_clodSharedGroupChunks, "Cluster LOD data");
	org::memory::SetResourceUsageHint(*m_clodMeshMetadata, "Cluster LOD data");
	org::memory::SetResourceUsageHint(*m_clodHierarchyLevelInfos, "Cluster LOD data");
	org::memory::SetResourceUsageHint(*m_clusterLODGroups, "Cluster LOD data");
	org::memory::SetResourceUsageHint(*m_clusterLODSegments, "Cluster LOD data");
	org::memory::SetResourceUsageHint(*m_clusterLODNodes, "Cluster LOD data");
	org::memory::SetResourceUsageHint(*m_clusterLODNodeSkinningInfos, "Cluster LOD data");
	org::memory::SetResourceUsageHint(*m_clusterLODNodeBoneIndices, "Cluster LOD data");
	org::memory::SetResourceUsageHint(*m_clusterLODAssemblyTransforms, "Cluster LOD data");
	org::memory::SetResourceUsageHint(*m_clusterLODAssemblyInstances, "Cluster LOD data");
	org::memory::SetResourceUsageHint(*m_clusterLODAssemblyBoneRemaps, "Cluster LOD data");
	org::memory::SetResourceUsageHint(*m_clusterLODAssemblyBoneRemapIndices, "Cluster LOD data");
	org::memory::SetResourceUsageHint(*m_clodGroupPageMap, "Cluster LOD streaming");

	m_resources[CLodIn::Scene::MeshTemplates] = m_meshTemplates;

	m_resources[CLod::Offsets] = m_perMeshInstanceClodOffsets;
	m_resources[CLod::GroupChunks] = m_clodSharedGroupChunks;
	m_resources[CLod::MeshMetadata] = m_clodMeshMetadata;
	m_resources[CLod::LevelInfos] = m_clodHierarchyLevelInfos;
	m_resources[CLod::Groups] = m_clusterLODGroups;
	m_resources[CLod::Segments] = m_clusterLODSegments;
	m_resources[CLod::Nodes] = m_clusterLODNodes;
	m_resources[CLod::NodeSkinningInfos] = m_clusterLODNodeSkinningInfos;
	m_resources[CLod::NodeBoneIndices] = m_clusterLODNodeBoneIndices;
	m_resources[CLod::AssemblyTransforms] = m_clusterLODAssemblyTransforms;
	m_resources[CLod::AssemblyInstances] = m_clusterLODAssemblyInstances;
	m_resources[CLod::AssemblyBoneRemaps] = m_clusterLODAssemblyBoneRemaps;
	m_resources[CLod::AssemblyBoneRemapIndices] = m_clusterLODAssemblyBoneRemapIndices;
	m_resources[CLod::GroupPageMap] = m_clodGroupPageMap;
	m_resources[CLod::AssemblyMaterialBases] = m_clodAssemblyMaterialBases;

	// Page pool
	{
		PagePool::Config ppConfig;
		ppConfig.slabSize     = 64 * 1024 * 1024;   // The unit of growth and of rebalancing between classes
		ppConfig.pinnedSlabSize = 4 * 1024 * 1024;  // Small per-class pinned growth
		// A cap, not a size: each class starts at one slab and grows only when the pages it would evict are in use; at the
		// cap, a slab of a class with a slab of slack changes class (CLodStreamingSystem::RequestSlabRebalance). A split
		// fixed at startup thrashed: the path-traced merged r100 scene streamed 550 MiB/s through one full class.
		ppConfig.numStreamingSlabs = 36;            // 2.25 GiB
		ppConfig.initialStreamingSlabs = { 0u, 0u, 1u, 1u, 1u, 1u, 1u };
		// Forced-leaf evaluation renders of one large asset can need more than the cap, and over it they evict their
		// own pages and fall back to coarser groups without saying so. See docs/clod-evaluation.md.
		if (const char* slabs = std::getenv("BASICRENDERER_CLOD_PAGE_POOL_SLABS")) {
			ppConfig.numStreamingSlabs = std::max(ppConfig.numStreamingSlabs, static_cast<uint32_t>(std::strtoul(slabs, nullptr, 10)));
		}
		ppConfig.debugName    = "CLodPagePool";
		m_clodPagePool = std::make_shared<PagePool>(ppConfig);
	}
	org::memory::SetResourceUsageHint(*m_clodPagePool->GetPageTableBuffer(), "Cluster LOD streaming");
	m_resources[CLod::PageTable] = m_clodPagePool->GetPageTableBuffer();
	// Slab buffers are registered dynamically as they're allocated.
	// The PagePoolSlabBase descriptor is resolved per-pass from the first slab.
}

CLodGeometryStore::~CLodGeometryStore() = default;

std::vector<CLodStoreTable> CLodGeometryStore::PublishedTables() const {
	// GroupChunks and GroupPageMap are mutable CLOD residency state, not immutable
	// mesh topology. CLodStreamingSystem owns their stable backing and updates it
	// through ticketed frame snapshots. Publishing alternate geometry backings for
	// them makes the upload stream write one resource while render passes resolve
	// another, and can leave captured copy offsets beyond the stale backing size.
	return {
		{ org::ResourceIdentifier{ CLodIn::Scene::MeshTemplates }, m_meshTemplates, 2ull, uint32_t(sizeof(CLodMeshTemplate)) },
		{ org::ResourceIdentifier{ CLod::Offsets }, m_perMeshInstanceClodOffsets, 3ull, uint32_t(sizeof(MeshInstanceClodOffsets)) },
		{ org::ResourceIdentifier{ CLod::MeshMetadata }, m_clodMeshMetadata, 5ull, uint32_t(sizeof(CLodMeshMetadata)) },
		{ org::ResourceIdentifier{ CLod::LevelInfos }, m_clodHierarchyLevelInfos, 6ull, uint32_t(sizeof(CLodHierarchyLevelInfo)) },
		{ org::ResourceIdentifier{ CLod::Groups }, m_clusterLODGroups, 7ull, uint32_t(sizeof(ClusterLODGroup)) },
		{ org::ResourceIdentifier{ CLod::Segments }, m_clusterLODSegments, 8ull, uint32_t(sizeof(ClusterLODGroupSegment)) },
		{ org::ResourceIdentifier{ CLod::Nodes }, m_clusterLODNodes, 9ull, uint32_t(sizeof(ClusterLODNode)) },
		{ org::ResourceIdentifier{ CLod::NodeSkinningInfos }, m_clusterLODNodeSkinningInfos, 10ull, uint32_t(sizeof(ClusterLODNodeSkinningInfo)) },
		{ org::ResourceIdentifier{ CLod::NodeBoneIndices }, m_clusterLODNodeBoneIndices, 11ull, uint32_t(sizeof(uint32_t)) },
		{ org::ResourceIdentifier{ CLod::AssemblyTransforms }, m_clusterLODAssemblyTransforms, 12ull, uint32_t(sizeof(ClusterLODAssemblyTransform)) },
		{ org::ResourceIdentifier{ CLod::AssemblyInstances }, m_clusterLODAssemblyInstances, 13ull, uint32_t(sizeof(ClusterLODAssemblyInstance)) },
		{ org::ResourceIdentifier{ CLod::AssemblyBoneRemaps }, m_clusterLODAssemblyBoneRemaps, 14ull, uint32_t(sizeof(ClusterLODAssemblyBoneRemap)) },
		{ org::ResourceIdentifier{ CLod::AssemblyBoneRemapIndices }, m_clusterLODAssemblyBoneRemapIndices, 15ull, uint32_t(sizeof(uint32_t)) },
		{ org::ResourceIdentifier{ CLod::AssemblyMaterialBases }, m_clodAssemblyMaterialBases, 17ull, uint32_t(sizeof(uint32_t)) },
	};
}

void CLodGeometryStore::SetDomainEventObserver(std::function<void(const br::render::CLodStreamingDomainEvent&)> observer) {
	m_domainEventObserver = std::move(observer);
}

void CLodGeometryStore::SetDirectStorageEnabled(bool enabled) {
	m_clodDiskStreaming->SetDirectStorageEnabled(enabled);
}

uint64_t CLodGeometryStore::DiskStreamingGeneration() const {
	return m_clodDiskStreaming->Generation();
}

CLodMeshCheck CLodGeometryStore::CheckMesh(const CLodMeshAsset& asset, bool skinned, bool hasHostGeometry, uint64_t meshIdentity) const {
	// An asset is uploaded once: the upload releases the CPU hierarchy it is built from, so another would publish its
	// groups empty, and leak the first's buffer ranges and global indices.
	if (IsMeshRegistered(&asset)) {
		return CLodMeshCheck::AlreadyUploaded;
	}
	const auto& pageDiskLocators = asset.PageDiskLocators();
	const bool hasDiskBackedGroupChunks = !pageDiskLocators.empty() && asset.HasDiskStreamingSource();
	const bool hasCLodHierarchy = asset.IsCLodMesh() &&
		!asset.Groups().empty() &&
		!asset.Segments().empty() &&
		!asset.Nodes().empty();
	if (!hasHostGeometry && !(hasCLodHierarchy && hasDiskBackedGroupChunks)) {
		return CLodMeshCheck::Empty;
	}

	for (const auto& group : asset.Groups()) {
		const uint64_t pageEnd = static_cast<uint64_t>(group.pageMapBase) + static_cast<uint64_t>(group.pageCount);
		if (pageEnd > static_cast<uint64_t>((std::numeric_limits<uint32_t>::max)())) {
			spdlog::warn("CLOD mesh page-map allocation exceeds uint32_t range; skipping mesh");
			return CLodMeshCheck::Invalid;
		}
	}
	const auto& nodeSkinningInfos = asset.NodeSkinningInfos();
	const auto& nodeBoneIndices = asset.NodeBoneIndices();
	const uint32_t nodeBoneLimit = asset.NodeBoneLimit();
	const bool requiresNodeSkinningSidecar = skinned;
	if (requiresNodeSkinningSidecar &&
		(nodeSkinningInfos.size() != asset.Nodes().size() ||
		nodeSkinningInfos.size() > (std::numeric_limits<uint32_t>::max)() ||
		nodeBoneIndices.size() > (std::numeric_limits<uint32_t>::max)() ||
		nodeBoneLimit < 1u || nodeBoneLimit > CLOD_NODE_BONE_LIMIT_HARD_MAX)) {
		spdlog::error("MeshManager::AddMesh: invalid CLOD node skinning header for mesh globalID={} nodes={} infos={} limit={}",
			meshIdentity, asset.Nodes().size(), nodeSkinningInfos.size(), nodeBoneLimit);
		return CLodMeshCheck::Invalid;
	}
	constexpr uint16_t validNodeSkinningFlags =
		CLOD_NODE_SKINNING_FLAG_OVERFLOW | CLOD_NODE_SKINNING_FLAG_COARSE_FALLBACK;
	for (size_t nodeIndex = 0; requiresNodeSkinningSidecar && nodeIndex < nodeSkinningInfos.size(); ++nodeIndex) {
		const ClusterLODNodeSkinningInfo& info = nodeSkinningInfos[nodeIndex];
		const uint64_t boneEnd = static_cast<uint64_t>(info.boneListOffset) + info.boneCount;
		if ((info.flags & ~validNodeSkinningFlags) != 0u || info.flags == validNodeSkinningFlags ||
			(info.flags != 0u && info.boneCount != 0u) ||
			info.boneCount > nodeBoneLimit || boneEnd > nodeBoneIndices.size()) {
			spdlog::error("MeshManager::AddMesh: invalid CLOD node skinning entry for mesh globalID={} node={} offset={} count={} flags=0x{:X}",
				meshIdentity, nodeIndex, info.boneListOffset, info.boneCount, info.flags);
			return CLodMeshCheck::Invalid;
		}
	}
	return CLodMeshCheck::Ok;
}

bool CLodGeometryStore::IsMeshRegistered(const CLodMeshAsset* asset) const {
	const auto it = m_registeredMeshes.find(asset);
	return it != m_registeredMeshes.end() && it->second.streaming != nullptr;
}

std::shared_ptr<CLodGeometryStore::CLodSharedStreamingState> CLodGeometryStore::FindSharedState(const CLodMeshAsset* asset) const {
	const auto it = m_registeredMeshes.find(asset);
	return it != m_registeredMeshes.end() ? it->second.streaming : nullptr;
}

bool CLodGeometryStore::CanAllocate(const CLodMeshTableBytes& bytes) const {
	return m_clusterLODGroups->CanAllocateBytes(bytes.groups) &&
		m_clusterLODSegments->CanAllocateBytes(bytes.segments) &&
		m_clusterLODNodes->CanAllocateBytes(bytes.nodes) &&
		m_clusterLODNodeSkinningInfos->CanAllocateBytes(bytes.nodeSkinningInfos) &&
		m_clusterLODNodeBoneIndices->CanAllocateBytes(bytes.nodeBoneIndices) &&
		m_clusterLODAssemblyTransforms->CanAllocateBytes(bytes.assemblyTransforms) &&
		m_clodAssemblyMaterialBases->CanAllocateBytes(bytes.assemblyMaterialBases) &&
		m_clusterLODAssemblyInstances->CanAllocateBytes(bytes.assemblyInstances) &&
		m_clusterLODAssemblyBoneRemaps->CanAllocateBytes(bytes.assemblyBoneRemaps) &&
		m_clusterLODAssemblyBoneRemapIndices->CanAllocateBytes(bytes.assemblyBoneRemapIndices) &&
		m_clodSharedGroupChunks->CanAllocateBytes(bytes.groupChunks) &&
		m_clodHierarchyLevelInfos->CanAllocateBytes(bytes.levelInfos) &&
		m_clodMeshMetadata->CanAllocateBytes(bytes.meshMetadata) &&
		m_clodGroupPageMap->CanAllocateBytes(bytes.pageMap);
}

void CLodGeometryStore::RequestReserve(const CLodMeshTableBytes& bytes) {
	m_clusterLODGroups->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.groups, 2ull * 1024ull * 1024ull));
	m_clusterLODSegments->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.segments, 512ull * 1024ull));
	m_clusterLODNodes->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.nodes, 2ull * 1024ull * 1024ull));
	m_clusterLODNodeSkinningInfos->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.nodeSkinningInfos, 512ull * 1024ull));
	m_clusterLODNodeBoneIndices->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.nodeBoneIndices, 512ull * 1024ull));
	m_clusterLODAssemblyTransforms->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.assemblyTransforms, 512ull * 1024ull));
	m_clodAssemblyMaterialBases->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.assemblyMaterialBases, 128ull * 1024ull));
	m_clusterLODAssemblyInstances->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.assemblyInstances, 512ull * 1024ull));
	m_clusterLODAssemblyBoneRemaps->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.assemblyBoneRemaps, 512ull * 1024ull));
	m_clusterLODAssemblyBoneRemapIndices->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.assemblyBoneRemapIndices, 512ull * 1024ull));
	m_clodSharedGroupChunks->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.groupChunks, 512ull * 1024ull));
	m_clodHierarchyLevelInfos->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.levelInfos, 256ull * 1024ull));
	m_clodMeshMetadata->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.meshMetadata, 256ull * 1024ull));
	m_clodGroupPageMap->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(bytes.pageMap, 512ull * 1024ull));
}

void CLodGeometryStore::ReserveCpuShadows(const CLodMeshTableBytes& bytes) {
	m_clusterLODGroups->ReserveCpuShadowAdditionalBytes(bytes.groups);
	m_clusterLODSegments->ReserveCpuShadowAdditionalBytes(bytes.segments);
	m_clusterLODNodes->ReserveCpuShadowAdditionalBytes(bytes.nodes);
	m_clusterLODNodeSkinningInfos->ReserveCpuShadowAdditionalBytes(bytes.nodeSkinningInfos);
	m_clusterLODNodeBoneIndices->ReserveCpuShadowAdditionalBytes(bytes.nodeBoneIndices);
	m_clusterLODAssemblyTransforms->ReserveCpuShadowAdditionalBytes(bytes.assemblyTransforms);
	m_clodAssemblyMaterialBases->ReserveCpuShadowAdditionalBytes(bytes.assemblyMaterialBases);
	m_clusterLODAssemblyInstances->ReserveCpuShadowAdditionalBytes(bytes.assemblyInstances);
	m_clusterLODAssemblyBoneRemaps->ReserveCpuShadowAdditionalBytes(bytes.assemblyBoneRemaps);
	m_clusterLODAssemblyBoneRemapIndices->ReserveCpuShadowAdditionalBytes(bytes.assemblyBoneRemapIndices);
	m_clodSharedGroupChunks->ReserveCpuShadowAdditionalBytes(bytes.groupChunks);
	m_clodHierarchyLevelInfos->ReserveCpuShadowAdditionalBytes(bytes.levelInfos);
	m_clodMeshMetadata->ReserveCpuShadowAdditionalBytes(bytes.meshMetadata);
	m_clodGroupPageMap->ReserveCpuShadowAdditionalBytes(bytes.pageMap);
}

void CLodGeometryStore::RequestTemplateReserve(size_t templateRows) {
	if (templateRows == 0) {
		return;
	}
	m_meshTemplates->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(templateRows * sizeof(CLodMeshTemplate), 256ull * 1024ull));
	m_perMeshInstanceClodOffsets->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(templateRows * sizeof(MeshInstanceClodOffsets), 256ull * 1024ull));
}

void CLodGeometryStore::PrepareContainers(std::span<const std::shared_ptr<CLodMeshAsset>> assets) {
	if (assets.empty()) {
		return;
	}
	ZoneScopedN("MeshManager::PrepareStaticMeshTemplateResourcesAsync::PrepareContainerPaths");
	BASIC_TELEMETRY_SCOPE("MeshManager::PrepareStaticMeshTemplateResourcesAsync::PrepareContainerPaths");
	std::vector<std::pair<const CLodMeshAsset*, PreparedCLodContainer>> preparedContainers;
	preparedContainers.reserve(assets.size());
	for (const auto& asset : assets) {
		BASIC_TELEMETRY_SCOPE("MeshManager::PrepareStaticMeshTemplateResourcesAsync::PrepareOneMappedContainer");
		const auto& pageDiskLocators = asset->PageDiskLocators();
		if (pageDiskLocators.empty() ||
			!asset->HasDiskStreamingSource() ||
			pageDiskLocators.size() > (std::numeric_limits<uint32_t>::max)()) {
			continue;
		}

		const auto cacheSource = asset->CacheSource();
		if (cacheSource.containerFileName.empty()) {
			continue;
		}

		std::wstring resolvedPath;
		{
			ZoneScopedN("MeshManager::PrepareStaticMeshTemplateResourcesAsync::ResolveContainerPath");
			BASIC_TELEMETRY_SCOPE("MeshManager::PrepareStaticMeshTemplateResourcesAsync::ResolveContainerPath");
			resolvedPath = CLodCache::ResolveContainerPath(cacheSource);
		}
		if (resolvedPath.empty()) {
			continue;
		}
		preparedContainers.emplace_back(
			asset.get(),
			PreparedCLodContainer{
				.asset = asset,
				.resolvedPath = std::move(resolvedPath),
				.lease = {},
				.pageCount = static_cast<uint32_t>(pageDiskLocators.size()),
			});
	}
	{
		ZoneScopedN("MeshManager::PrepareStaticMeshTemplateResourcesAsync::PublishMappedContainers");
		BASIC_TELEMETRY_SCOPE("MeshManager::PrepareStaticMeshTemplateResourcesAsync::PublishMappedContainers");
		std::lock_guard preparedLock(m_preparedCLodContainersMutex);
		for (auto it = m_preparedCLodContainers.begin(); it != m_preparedCLodContainers.end();) {
			if (it->second.asset.expired()) {
				it = m_preparedCLodContainers.erase(it);
			} else {
				++it;
			}
		}
		for (auto& [asset, container] : preparedContainers) {
			m_preparedCLodContainers.insert_or_assign(asset, std::move(container));
		}
	}
	TracyPlot(
		"MeshManager.StaticTemplate.PreparedMappedContainers",
		static_cast<int64_t>(preparedContainers.size()));
}

void CLodGeometryStore::RaiseActiveMaxTraversalDepth(uint32_t meshTraversalDepth) {
	uint32_t cachedDepth = m_clodActiveMaxTraversalDepth.load(std::memory_order_acquire);
	while (meshTraversalDepth > cachedDepth
		&& !m_clodActiveMaxTraversalDepth.compare_exchange_weak(
			cachedDepth,
			meshTraversalDepth,
			std::memory_order_release,
			std::memory_order_acquire)) {
	}
}

std::vector<CLodTemplateRegistration> CLodGeometryStore::CreateStaticTemplates(std::span<const CLodStaticTemplateDesc> descs) {
	std::lock_guard lock(m_authoringMutex);
	std::vector<CLodTemplateRegistration> registrations(descs.size());
	if (descs.empty()) {
		return registrations;
	}

	std::vector<CLodMeshTemplate> templateRows;
	std::vector<MeshInstanceClodOffsets> clodOffsetRows;
	std::vector<std::shared_ptr<CLodSharedStreamingState>> sharedStates;
	templateRows.reserve(descs.size());
	clodOffsetRows.reserve(descs.size());
	sharedStates.reserve(descs.size());
	for (const CLodStaticTemplateDesc& desc : descs) {
		CLodMeshTemplate row = desc.row;
		std::shared_ptr<CLodSharedStreamingState> sharedState = FindSharedState(desc.asset);

		MeshInstanceClodOffsets clodOffsets{};
		clodOffsets.clodMeshMetadataIndex = sharedState ? sharedState->clodMeshMetadataIndex : 0u;
		row.expectedClodMeshMetadataIndex = clodOffsets.clodMeshMetadataIndex;
		row.expectedClodMeshIdentityLo = static_cast<uint32_t>(desc.meshIdentity);
		row.expectedClodMeshIdentityHi = static_cast<uint32_t>(desc.meshIdentity >> 32u);

		templateRows.push_back(row);
		clodOffsetRows.push_back(clodOffsets);
		sharedStates.push_back(std::move(sharedState));
	}

	const auto templateBytes = templateRows.size() * sizeof(CLodMeshTemplate);
	const auto clodOffsetBytes = clodOffsetRows.size() * sizeof(MeshInstanceClodOffsets);
	{
		ZoneScopedN("MeshManager::AddStaticMeshTemplatesBulk::CheckAsyncCapacity");
		const bool capacityReady =
			m_meshTemplates->CanAllocateBytes(templateBytes) &&
			m_perMeshInstanceClodOffsets->CanAllocateBytes(clodOffsetBytes);
		TracyPlot("MeshManager.StaticTemplate.AsyncCapacityReady", capacityReady ? int64_t{ 1 } : int64_t{ 0 });
		if (!capacityReady) {
			m_meshTemplates->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(templateBytes, 256ull * 1024ull));
			m_perMeshInstanceClodOffsets->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(clodOffsetBytes, 256ull * 1024ull));
			for (auto& registration : registrations) {
				registration.pendingResources = true;
			}
			return registrations;
		}
	}

	std::pair<size_t, size_t> templateRange;
	std::pair<size_t, size_t> clodOffsetRange;
	{
		ZoneScopedN("MeshManager::AddStaticMeshTemplatesBulk::UploadInstanceRows");
		templateRange = m_meshTemplates->AddDataRange(
			templateRows.data(),
			templateRows.size(),
			sizeof(CLodMeshTemplate));
	}
	{
		ZoneScopedN("MeshManager::AddStaticMeshTemplatesBulk::UploadClodOffsetRows");
		clodOffsetRange = m_perMeshInstanceClodOffsets->AddDataRange(
			clodOffsetRows.data(),
			clodOffsetRows.size(),
			sizeof(MeshInstanceClodOffsets));
	}

	{
		ZoneScopedN("MeshManager::AddStaticMeshTemplatesBulk::BuildRegistrations");
		for (size_t rowIndex = 0; rowIndex < descs.size(); ++rowIndex) {
			const auto meshTemplateIndex = static_cast<uint32_t>(
				(templateRange.first + rowIndex * sizeof(CLodMeshTemplate)) / sizeof(CLodMeshTemplate));
			const auto clodOffsetIndex = static_cast<uint32_t>(
				(clodOffsetRange.first + rowIndex * sizeof(MeshInstanceClodOffsets)) / sizeof(MeshInstanceClodOffsets));

			registrations[rowIndex].meshTemplateIndex = meshTemplateIndex;
			registrations[rowIndex].clodOffsetIndex = clodOffsetIndex;
			registrations[rowIndex].valid = true;

			auto& sharedState = sharedStates[rowIndex];
			if (sharedState) {
				const bool wasInactive = sharedState->activeInstanceCount == 0u;
				sharedState->activeInstanceCount++;
				if (wasInactive) {
					RaiseActiveMaxTraversalDepth(sharedState->maxTraversalDepth);
				}

				if (sharedState->groupCount > 0u) {
					CLodStreamingInstanceState state{};
					state.meshInstanceIndex = meshTemplateIndex;
					state.groupsBase = sharedState->groupsBase;
					state.groupCount = sharedState->groupCount;
					state.sharedMeshState = sharedState;
					m_clodStreamingStateByInstanceIndex[state.meshInstanceIndex] = std::move(state);
					if (wasInactive) {
						PublishCLodStreamingDomainEventForSharedState(br::render::CLodStreamingDomainEventKind::ActiveRangeAdded, sharedState);
					}
				}
			}
			// A hierarchy root's parts are only ever reached through it: its template keeps them streaming.
			for (const CLodMeshAsset* part : descs[rowIndex].portalParts) {
				const auto partState = part ? FindSharedState(part) : nullptr;
				if (!partState) continue;
				if (partState->activeInstanceCount++ == 0u && partState->groupCount > 0u) {
					PublishCLodStreamingDomainEventForSharedState(br::render::CLodStreamingDomainEventKind::ActiveRangeAdded, partState);
				}
			}
		}
	}

	return registrations;
}

std::unique_ptr<org::BufferView> CLodGeometryStore::AddTemplateRow(const CLodMeshTemplate& row) {
	return m_meshTemplates->AddData(&row, sizeof(CLodMeshTemplate), sizeof(CLodMeshTemplate));
}

void CLodGeometryStore::ReleaseTemplateRow(const org::BufferView* view) {
	if (view != nullptr) {
		m_meshTemplates->Deallocate(view);
	}
}

CLodMeshActivation CLodGeometryStore::ActivateMesh(const CLodMeshAsset* asset) {
	CLodMeshActivation activation{};
	const auto sharedState = FindSharedState(asset);
	if (!sharedState) {
		return activation;
	}
	activation.registered = true;
	activation.wasInactive = sharedState->activeInstanceCount == 0u;
	sharedState->activeInstanceCount++;
	if (activation.wasInactive) {
		RaiseActiveMaxTraversalDepth(sharedState->maxTraversalDepth);
	}
	activation.clodMeshMetadataIndex = sharedState->clodMeshMetadataIndex;
	return activation;
}

std::unique_ptr<org::BufferView> CLodGeometryStore::AddOffsetsRow(uint32_t clodMeshMetadataIndex) {
	MeshInstanceClodOffsets clodOffsets = {};
	clodOffsets.clodMeshMetadataIndex = clodMeshMetadataIndex;
	return m_perMeshInstanceClodOffsets->AddData(&clodOffsets, sizeof(MeshInstanceClodOffsets), sizeof(MeshInstanceClodOffsets)); // Indexable by mesh instance
}

void CLodGeometryStore::ReleaseOffsetsRow(const org::BufferView* view) {
	if (view != nullptr) {
		m_perMeshInstanceClodOffsets->Deallocate(view);
	}
}

bool CLodGeometryStore::TrackInstance(uint32_t meshTemplateIndex, const CLodMeshAsset* asset, bool wasInactive) {
	const auto sharedState = FindSharedState(asset);
	if (sharedState == nullptr || sharedState->groupCount == 0u) {
		return false;
	}
	CLodStreamingInstanceState state{};
	state.meshInstanceIndex = meshTemplateIndex;
	state.groupsBase = sharedState->groupsBase;
	state.groupCount = sharedState->groupCount;
	state.sharedMeshState = sharedState;

	m_clodStreamingStateByInstanceIndex[state.meshInstanceIndex] = std::move(state);
	if (wasInactive) {
		PublishCLodStreamingDomainEventForSharedState(br::render::CLodStreamingDomainEventKind::ActiveRangeAdded, sharedState);
	}
	return true;
}

void CLodGeometryStore::UntrackInstance(uint32_t meshTemplateIndex) {
	auto itState = m_clodStreamingStateByInstanceIndex.find(meshTemplateIndex);
	if (itState == m_clodStreamingStateByInstanceIndex.end()) {
		return;
	}
	auto sharedMeshState = itState->second.sharedMeshState;
	if (sharedMeshState != nullptr && sharedMeshState->activeInstanceCount > 0u) {
		sharedMeshState->activeInstanceCount--;
		if (sharedMeshState->activeInstanceCount == 0u) {
			const uint32_t removedTraversalDepth = sharedMeshState->maxTraversalDepth;
			// Keep shared CLod template/range state alive after the last
			// instance leaves. CLodStreamingSystem owns delayed page
			// residency and page-map clearing for these global group
			// indices; deleting the range here can strand stale streaming
			// state until a later allocation reuses the same indices.
			// TODO: add an explicit streaming-system retire callback if
			// the asset cache starts evicting shared mesh assets.
			PublishCLodStreamingDomainEventForSharedState(br::render::CLodStreamingDomainEventKind::ActiveRangeRemoved, sharedMeshState);
			if (removedTraversalDepth >= m_clodActiveMaxTraversalDepth.load(std::memory_order_acquire)) {
				RecomputeCLodActiveMaxTraversalDepth();
			}
		}
	}
	m_clodStreamingStateByInstanceIndex.erase(itState);
}

void CLodGeometryStore::UpdateTemplateRow(std::unique_ptr<org::BufferView>& view, CLodMeshTemplate& row) {
	if (!view || !view->GetBuffer()) {
		return;
	}
	view->GetBuffer()->UpdateView(view.get(), &row);
}

bool CLodGeometryStore::RegisterMesh(const CLodMeshRegistration& registration) {
	if (!registration.asset) {
		return false;
	}
	CLodMeshAsset& asset = *registration.asset;
	const uint32_t totalPageMapEntries = TotalPageMapEntries(asset);
	const auto& nodeSkinningInfos = asset.NodeSkinningInfos();
	const auto& nodeBoneIndices = asset.NodeBoneIndices();
	const bool requiresNodeSkinningSidecar = registration.skinned;

	// Cluster LOD hierarchy data is shared per mesh; per-instance state stores only indirection/instance IDs.
	auto clusterLODGroupsView = m_clusterLODGroups->AddData(asset.Groups().data(), asset.Groups().size() * sizeof(ClusterLODGroup), sizeof(ClusterLODGroup));
	auto clusterLODSegmentsView = m_clusterLODSegments->AddData(asset.Segments().data(), asset.Segments().size() * sizeof(ClusterLODGroupSegment), sizeof(ClusterLODGroupSegment));
	
	auto clusterLODNodesView = m_clusterLODNodes->AddData(asset.Nodes().data(), asset.Nodes().size() * sizeof(ClusterLODNode), sizeof(ClusterLODNode));
	std::unique_ptr<org::BufferView> clusterLODNodeSkinningInfosView = nullptr;
	std::unique_ptr<org::BufferView> clusterLODNodeBoneIndicesView = nullptr;
	if (requiresNodeSkinningSidecar) {
		clusterLODNodeSkinningInfosView = m_clusterLODNodeSkinningInfos->AddData(
			nodeSkinningInfos.data(),
			nodeSkinningInfos.size() * sizeof(ClusterLODNodeSkinningInfo),
			sizeof(ClusterLODNodeSkinningInfo));
		const uint32_t emptyNodeBoneIndex = 0u;
		const bool hasNodeBoneIndices = !nodeBoneIndices.empty();
		clusterLODNodeBoneIndicesView = m_clusterLODNodeBoneIndices->AddData(
			hasNodeBoneIndices ? nodeBoneIndices.data() : &emptyNodeBoneIndex,
			(hasNodeBoneIndices ? nodeBoneIndices.size() : 1u) * sizeof(uint32_t),
			sizeof(uint32_t));
	}
	std::unique_ptr<org::BufferView> clusterLODAssemblyTransformsView = nullptr;
	if (!asset.AssemblyTransforms().empty()) {
		clusterLODAssemblyTransformsView = m_clusterLODAssemblyTransforms->AddData(
			asset.AssemblyTransforms().data(),
			asset.AssemblyTransforms().size() * sizeof(ClusterLODAssemblyTransform),
			sizeof(ClusterLODAssemblyTransform));
	}
	std::unique_ptr<org::BufferView> clusterLODAssemblyMaterialBasesView = nullptr;
	if (!asset.AssemblyTransforms().empty()) {
		// One per assembly transform: the palette offset of the portal occurrence that transform places.
		std::vector<uint32_t> materialBases = asset.AssemblyTransformMaterialBases();
		materialBases.resize(asset.AssemblyTransforms().size(), 0u);
		clusterLODAssemblyMaterialBasesView = m_clodAssemblyMaterialBases->AddData(
			materialBases.data(), materialBases.size() * sizeof(uint32_t), sizeof(uint32_t));
	}
	std::unique_ptr<org::BufferView> clusterLODAssemblyInstancesView = nullptr;
	if (!asset.AssemblyInstances().empty()) {
		clusterLODAssemblyInstancesView = m_clusterLODAssemblyInstances->AddData(
			asset.AssemblyInstances().data(),
			asset.AssemblyInstances().size() * sizeof(ClusterLODAssemblyInstance),
			sizeof(ClusterLODAssemblyInstance));
	}
	std::unique_ptr<org::BufferView> clusterLODAssemblyBoneRemapIndicesView = nullptr;
	if (!asset.AssemblyBoneRemapIndices().empty()) {
		clusterLODAssemblyBoneRemapIndicesView = m_clusterLODAssemblyBoneRemapIndices->AddData(
			asset.AssemblyBoneRemapIndices().data(),
			asset.AssemblyBoneRemapIndices().size() * sizeof(uint32_t),
			sizeof(uint32_t));
	}
	std::unique_ptr<org::BufferView> clusterLODAssemblyBoneRemapsView = nullptr;
	if (!asset.AssemblyBoneRemaps().empty()) {
		std::vector<ClusterLODAssemblyBoneRemap> gpuBoneRemaps = asset.AssemblyBoneRemaps();
		const uint64_t globalRemapIndexBase = clusterLODAssemblyBoneRemapIndicesView != nullptr
			? clusterLODAssemblyBoneRemapIndicesView->GetOffset() / sizeof(uint32_t)
			: 0u;
		if (globalRemapIndexBase > (std::numeric_limits<uint32_t>::max)()) {
			spdlog::error("CLodGeometryStore::RegisterMesh: CLOD assembly bone-remap index base exceeds uint32_t range for mesh globalID={}", registration.meshIdentity);
			return false;
		}
		for (ClusterLODAssemblyBoneRemap& remap : gpuBoneRemaps) {
			if (remap.remapIndexBase == CLOD_ASSEMBLY_BONE_REMAP_SENTINEL) {
				continue;
			}
			const uint64_t rebasedIndex = globalRemapIndexBase + remap.remapIndexBase;
			if (rebasedIndex > (std::numeric_limits<uint32_t>::max)()) {
				spdlog::error("CLodGeometryStore::RegisterMesh: CLOD assembly bone-remap index exceeds uint32_t range for mesh globalID={}", registration.meshIdentity);
				return false;
			}
			// remapIndexBase is mesh-local in cached/prebuilt CLOD data, but the shader
			// indexes the globally aggregated remap-index buffer. Rebase exactly once at
			// upload so every shader consumer can use the stored index directly.
			remap.remapIndexBase = static_cast<uint32_t>(rebasedIndex);
		}
		clusterLODAssemblyBoneRemapsView = m_clusterLODAssemblyBoneRemaps->AddData(
			gpuBoneRemaps.data(),
			gpuBoneRemaps.size() * sizeof(ClusterLODAssemblyBoneRemap),
			sizeof(ClusterLODAssemblyBoneRemap));
	}
	if (!clusterLODGroupsView || !clusterLODSegmentsView || !clusterLODNodesView ||
		(requiresNodeSkinningSidecar && (!clusterLODNodeSkinningInfosView || !clusterLODNodeBoneIndicesView))) {
		spdlog::error("CLodGeometryStore::RegisterMesh: failed to allocate logical CLOD hierarchy views for mesh globalID={}", registration.meshIdentity);
		return false;
	}
	if ((!asset.AssemblyTransforms().empty() && !clusterLODAssemblyTransformsView) ||
		(!asset.AssemblyInstances().empty() && !clusterLODAssemblyInstancesView) ||
		(!asset.AssemblyBoneRemaps().empty() && !clusterLODAssemblyBoneRemapsView) ||
		(!asset.AssemblyBoneRemapIndices().empty() && !clusterLODAssemblyBoneRemapIndicesView)) {
		spdlog::error("CLodGeometryStore::RegisterMesh: failed to allocate logical CLOD assembly views for mesh globalID={}", registration.meshIdentity);
		return false;
	}

	// Create shared streaming state (once per mesh, before hierarchy CPU data is released)
	{
		ZoneScopedN("CLodGeometryStore::RegisterMesh::BuildSharedStreamingState");
		const uint32_t groupsBase = static_cast<uint32_t>(clusterLODGroupsView->GetOffset() / sizeof(ClusterLODGroup));
		const auto& groupChunkHints = asset.GroupChunkHints();
		std::vector<ClusterLODGroupChunk> baselineGroupChunks(groupChunkHints.size());
		std::vector<ClusterLODGroupChunk> materializedGroupChunks(groupChunkHints.size());
		std::vector<uint8_t> groupResidentFlags(groupChunkHints.size(), 1u);

		for (size_t groupIndex = 0; groupIndex < groupChunkHints.size(); ++groupIndex)
		{
			ClusterLODGroupChunk chunk{};
			const auto& hint = groupChunkHints[groupIndex];
			const ClusterLODGroup* group = groupIndex < asset.Groups().size()
				? &asset.Groups()[groupIndex]
				: nullptr;
			const uint32_t streamablePageCount = group != nullptr ? group->pageCount : hint.pageCount;
			chunk.groupVertexCount = hint.groupVertexCount;
			chunk.meshletCount = hint.meshletCount;
			chunk.meshletTrianglesByteCount = hint.meshletTrianglesByteCount;

			// Fresh chunks with streamable pages start non-resident, so expose zero counts to the GPU.
			bool hasRuntimeChunkData = (streamablePageCount == 0u);
			baselineGroupChunks[groupIndex] = chunk;

			if (!hasRuntimeChunkData) {
				chunk.groupVertexCount = 0;
				chunk.meshletCount = 0;
				chunk.meshletTrianglesByteCount = 0;
				groupResidentFlags[groupIndex] = 0u;
			}

			materializedGroupChunks[groupIndex] = chunk;
		}

		std::unique_ptr<org::BufferView> sharedGroupChunksView = nullptr;
		if (!materializedGroupChunks.empty())
		{
			sharedGroupChunksView = m_clodSharedGroupChunks->AddData(
				materializedGroupChunks.data(),
				materializedGroupChunks.size() * sizeof(ClusterLODGroupChunk),
				sizeof(ClusterLODGroupChunk));
			if (!sharedGroupChunksView) {
				spdlog::error("CLodGeometryStore::RegisterMesh: failed to allocate logical shared group chunks view for mesh globalID={}", registration.meshIdentity);
				return false;
			}
		}

		auto sharedState = std::make_shared<CLodSharedStreamingState>();
		sharedState->maxTraversalDepth = asset.MaxTraversalDepth();
		sharedState->vertexByteSize = registration.vertexByteSize;
		sharedState->cacheSource = asset.CacheSource();
		sharedState->pageDiskLocators = asset.PageDiskLocators();
		{
			ZoneScopedN("CLodGeometryStore::RegisterMesh::AcquirePreparedContainer");
			std::lock_guard preparedLock(m_preparedCLodContainersMutex);
			auto preparedIt = m_preparedCLodContainers.find(&asset);
			if (preparedIt != m_preparedCLodContainers.end()) {
				const auto preparedAsset = preparedIt->second.asset.lock();
				if (preparedAsset.get() == &asset &&
					preparedIt->second.pageCount == sharedState->pageDiskLocators.size()) {
					sharedState->resolvedContainerPath = std::move(preparedIt->second.resolvedPath);
					sharedState->mappedContainerLease = std::move(preparedIt->second.lease);
				}
				m_preparedCLodContainers.erase(preparedIt);
			}
		}
		if (sharedState->resolvedContainerPath.empty() &&
			!sharedState->cacheSource.containerFileName.empty()) {
			ZoneScopedN("CLodGeometryStore::RegisterMesh::ResolveContainerPathFallback");
			sharedState->resolvedContainerPath = CLodCache::ResolveContainerPath(sharedState->cacheSource);
		}
		// Opening every CLod container while static templates are admitted makes
		// thousands of meshes pay filesystem namespace and handle-creation costs
		// even when their pages are never streamed. The disk-streaming worker
		// acquires the mapped lease on first use; warm-state tracking only depends
		// on the locator table and can be initialized eagerly without a mapping.
		if (!sharedState->resolvedContainerPath.empty() &&
			!sharedState->pageDiskLocators.empty()) {
			ZoneScopedN("CLodGeometryStore::RegisterMesh::InitializeMappedPageWarmStates");
			sharedState->mappedPageWarmStateCount =
				static_cast<uint32_t>(
					sharedState->pageDiskLocators.size());
			sharedState->mappedPageWarmStates =
				std::make_unique<std::atomic<uint8_t>[]>(
					sharedState->mappedPageWarmStateCount);
			for (uint32_t pageIndex = 0u;
				pageIndex <
					sharedState->mappedPageWarmStateCount;
				++pageIndex) {
				sharedState->mappedPageWarmStates[pageIndex].store(
					0u, std::memory_order_relaxed);
			}
		}
		sharedState->groupChunkHints = asset.GroupChunkHints();

		// Move hierarchy data into the shared state before the mesh releases its CPU copies.
		{
			ZoneScopedN("CLodGeometryStore::RegisterMesh::CopyStreamingHierarchy");
			sharedState->groups = asset.Groups();
			sharedState->segments = asset.Segments();
			sharedState->groupPageReferences = asset.GroupPageReferences();
			sharedState->groupPageReferenceOffsets = asset.GroupPageReferenceOffsets();
		}

		// Cache parent-child mapping and error values for streaming snapshots.
		{
			ZoneScopedN("CLodGeometryStore::RegisterMesh::BuildParentChildMap");
			const auto& summary = asset.RuntimeSummary();
			sharedState->parentGroupByLocal = summary.parentGroupByLocal;
			sharedState->childrenByLocalParent.resize(sharedState->parentGroupByLocal.size());
			for (uint32_t childLocal = 0; childLocal < static_cast<uint32_t>(sharedState->parentGroupByLocal.size()); ++childLocal) {
				const int32_t parentLocal = sharedState->parentGroupByLocal[childLocal];
				if (parentLocal < 0) {
					continue;
				}
				const uint32_t parentLocalU32 = static_cast<uint32_t>(parentLocal);
				if (parentLocalU32 >= sharedState->childrenByLocalParent.size() || parentLocalU32 == childLocal) {
					continue;
				}
				sharedState->childrenByLocalParent[parentLocalU32].push_back(childLocal);
			}
			sharedState->voxelParentGroupByLocal = summary.voxelParentGroupByLocal;
			sharedState->voxelChildrenByLocalParent.resize(sharedState->voxelParentGroupByLocal.size());
			for (uint32_t childLocal = 0; childLocal < static_cast<uint32_t>(sharedState->voxelParentGroupByLocal.size()); ++childLocal) {
				const int32_t parentLocal = sharedState->voxelParentGroupByLocal[childLocal];
				if (parentLocal < 0 || static_cast<uint32_t>(parentLocal) >= sharedState->voxelChildrenByLocalParent.size() ||
					static_cast<uint32_t>(parentLocal) == childLocal) {
					continue;
				}
				sharedState->voxelChildrenByLocalParent[static_cast<uint32_t>(parentLocal)].push_back(childLocal);
			}
			sharedState->groupErrorByLocal = summary.groupErrorByLocal;
			sharedState->coarsestRanges = summary.coarsestRanges;
		}

		std::unique_ptr<org::BufferView> hierarchyLevelInfoView = nullptr;
		uint32_t hierarchyLevelInfoBase = 0;
		const auto& lodNodeRanges = asset.LodNodeRanges();
		const auto& lodLevelRoots = asset.LodLevelRoots();
		if (!lodLevelRoots.empty()) {
			std::vector<CLodHierarchyLevelInfo> levelInfos(lodLevelRoots.size());
			for (size_t levelIndex = 0; levelIndex < lodLevelRoots.size(); ++levelIndex) {
				const ClusterLODNodeRangeAlloc range = levelIndex < lodNodeRanges.size()
					? lodNodeRanges[levelIndex]
					: ClusterLODNodeRangeAlloc{};
				// Node indices are global on the GPU (see RebaseCLodHierarchyForUpload).
				levelInfos[levelIndex].rootNode = lodLevelRoots[levelIndex] +
					static_cast<uint32_t>(clusterLODNodesView->GetOffset() / sizeof(ClusterLODNode));
				levelInfos[levelIndex].nodeRangeOffset = range.offset +
					static_cast<uint32_t>(clusterLODNodesView->GetOffset() / sizeof(ClusterLODNode));
				levelInfos[levelIndex].nodeRangeCount = range.count;
			}
			hierarchyLevelInfoView = m_clodHierarchyLevelInfos->AddData(
				levelInfos.data(),
				levelInfos.size() * sizeof(CLodHierarchyLevelInfo),
				sizeof(CLodHierarchyLevelInfo));
			if (!hierarchyLevelInfoView) {
				spdlog::error("CLodGeometryStore::RegisterMesh: failed to allocate logical hierarchy level info view for mesh globalID={}", registration.meshIdentity);
				return false;
			}
			if (hierarchyLevelInfoView != nullptr) {
				hierarchyLevelInfoBase = static_cast<uint32_t>(hierarchyLevelInfoView->GetOffset() / sizeof(CLodHierarchyLevelInfo));
			}
		}

		// Allocate a contiguous range in the GroupPageMap buffer.
		std::unique_ptr<org::BufferView> pageMapView = nullptr;
		uint32_t pageMapGlobalBase = 0;
		if (totalPageMapEntries > 0) {
			ZoneScopedN("CLodGeometryStore::RegisterMesh::InitializePageMap");
			std::vector<GroupPageMapEntry> initialPageMapEntries(totalPageMapEntries); // zero-init
			pageMapView = m_clodGroupPageMap->AddData(
				initialPageMapEntries.data(),
				totalPageMapEntries * sizeof(GroupPageMapEntry),
				sizeof(GroupPageMapEntry));
			if (!pageMapView) {
				spdlog::error("CLodGeometryStore::RegisterMesh: failed to allocate logical page-map view for mesh globalID={}", registration.meshIdentity);
				return false;
			}
			if (pageMapView) {
				pageMapGlobalBase = static_cast<uint32_t>(pageMapView->GetOffset() / sizeof(GroupPageMapEntry));
			}
		}

		const uint64_t nodeSkinningInfoBase64 = requiresNodeSkinningSidecar
			? clusterLODNodeSkinningInfosView->GetOffset() / sizeof(ClusterLODNodeSkinningInfo)
			: 0u;
		const uint64_t nodeBoneIndexBase64 = requiresNodeSkinningSidecar
			? clusterLODNodeBoneIndicesView->GetOffset() / sizeof(uint32_t)
			: 0u;
		if (nodeSkinningInfoBase64 > (std::numeric_limits<uint32_t>::max)() ||
			nodeBoneIndexBase64 > (std::numeric_limits<uint32_t>::max)()) {
			spdlog::error("CLodGeometryStore::RegisterMesh: CLOD node skinning global base exceeds uint32_t range for mesh globalID={}", registration.meshIdentity);
			return false;
		}
		std::vector<ClusterLODGroup> gpuGroups; // uploaded once the metadata row (the part) is known
		// The GPU copies of the hierarchy name groups, segments, nodes, page-map slots and assembly instances by
		// global index, so traversal follows them without any per-mesh base. The CPU copies (streaming, ray
		// tracing) stay mesh-local.
		{
			ZoneScopedN("CLodGeometryStore::RegisterMesh::RebaseHierarchyForUpload");
			const uint32_t segmentsBase = static_cast<uint32_t>(clusterLODSegmentsView->GetOffset() / sizeof(ClusterLODGroupSegment));
			const uint32_t nodesBase = static_cast<uint32_t>(clusterLODNodesView->GetOffset() / sizeof(ClusterLODNode));
			const uint32_t assemblyInstanceBase = clusterLODAssemblyInstancesView != nullptr
				? static_cast<uint32_t>(clusterLODAssemblyInstancesView->GetOffset() / sizeof(ClusterLODAssemblyInstance)) : 0u;
			const uint32_t assemblyTransformBase = clusterLODAssemblyTransformsView != nullptr
				? static_cast<uint32_t>(clusterLODAssemblyTransformsView->GetOffset() / sizeof(ClusterLODAssemblyTransform)) : 0u;
			const uint64_t groupEnd = static_cast<uint64_t>(groupsBase) + asset.Groups().size();
			const uint64_t nodeEnd = static_cast<uint64_t>(nodesBase) + asset.Nodes().size();
			if (groupEnd > CLodMaxGlobalGroups || nodeEnd > CLodMaxGlobalNodes ||
				static_cast<uint64_t>(pageMapGlobalBase) + totalPageMapEntries > CLodMaxGlobalPageMapEntries) {
				spdlog::error(
					"CLodGeometryStore::RegisterMesh: global CLOD index space exhausted for mesh globalID={} (groups end {} of {}, nodes end {} of {}, page map end {} of {})",
					registration.meshIdentity, groupEnd, CLodMaxGlobalGroups, nodeEnd, CLodMaxGlobalNodes,
					static_cast<uint64_t>(pageMapGlobalBase) + totalPageMapEntries, CLodMaxGlobalPageMapEntries);
				return false;
			}

			gpuGroups = asset.Groups();
			for (ClusterLODGroup& group : gpuGroups) {
				group.firstSegment += segmentsBase;
				group.pageMapBase += pageMapGlobalBase;
				if (group.parentGroupId >= 0) group.parentGroupId += static_cast<int32_t>(groupsBase);
				if (group.branchGroupId >= 0) group.branchGroupId += static_cast<int32_t>(groupsBase);
			}
			std::vector<ClusterLODGroupSegment> gpuSegments = asset.Segments();
			for (ClusterLODGroupSegment& segment : gpuSegments) {
				if (segment.refinedGroup >= 0) segment.refinedGroup += static_cast<int32_t>(groupsBase);
				segment.pageIndex += pageMapGlobalBase;
			}
			std::vector<ClusterLODNode> gpuNodes = asset.Nodes();
			// Error channels (stage 3, docs/clod-simplification-validation.md). The GPU copy of a group carries its measured
			// geometric and appearance errors where the CPU copy keeps groupVertexCount and terminalSegmentCount, which no shader
			// reads; its nodes carry their subtree's in their own words. A mesh built without them (or one whose boundaries come
			// from voxels, forks, merges or assemblies) gets its stored errors there instead: the geometric channel equals the
			// quadric error and the appearance channel is 0, so every selection rule draws exactly what the quadric error does.
			{
				const auto& groups = asset.Groups();
				bool channels = asset.AssemblyInstances().empty() && registration.portalParts.empty() &&
					std::any_of(gpuNodes.begin(), gpuNodes.end(), [](const ClusterLODNode& node) {
						return (node.traversalMetric.channelFlags & CLOD_NODE_CHANNELS_PRESENT) != 0u;
					});
				for (const ClusterLODGroup& group : groups) {
					if ((group.flags & (CLOD_GROUP_FLAG_IS_VOXEL | CLOD_GROUP_FLAG_IS_ASSEMBLY_PROXY | CLOD_GROUP_FLAG_IS_ASSEMBLY_VOXEL |
							CLOD_GROUP_FLAG_MERGE_CHILD | CLOD_GROUP_BRANCH_FLAGS)) != 0u) {
						channels = false;
					}
				}
				std::vector<float> measured(groups.size()), appearance(groups.size(), 0.0f);
				for (size_t index = 0; index < groups.size(); ++index) measured[index] = groups[index].bounds.error;
				for (ClusterLODNode& node : gpuNodes) {
					ClusterLODTraversalMetric& metric = node.traversalMetric;
					if (!channels || (metric.channelFlags & CLOD_NODE_CHANNELS_PRESENT) == 0u) {
						metric.maxMeasuredGeometricError = metric.maxQuadricError;
						metric.maxAppearanceError = 0.0f;
						metric.channelFlags = 0u;
					}
					else if (node.range.isGroup == CLOD_NODE_SEGMENT_LEAF && node.range.ownerGroupId < groups.size()) {
						measured[node.range.ownerGroupId] = metric.maxMeasuredGeometricError;
						appearance[node.range.ownerGroupId] = metric.maxAppearanceError;
					}
				}
				for (size_t index = 0; index < gpuGroups.size(); ++index) {
					std::memcpy(&gpuGroups[index].groupVertexCount, &measured[index], sizeof(float));
					std::memcpy(&gpuGroups[index].terminalSegmentCount, &appearance[index], sizeof(float));
				}
			}
			for (ClusterLODNode& node : gpuNodes) {
				switch (node.range.isGroup) {
				case CLOD_NODE_INTERNAL:
					node.range.indexOrOffset += nodesBase;
					continue;
				case CLOD_NODE_SEGMENT_LEAF:
					node.range.indexOrOffset += segmentsBase;
					break;
				case CLOD_NODE_INSTANCE_ROOT:
					node.range.indexOrOffset += assemblyInstanceBase;
					break;
				default: // voxel leaf: indexOrOffset is the first section segment within its group
					break;
				}
				node.range.ownerGroupId += groupsBase;
				if (node.range.countMinusOne != 0u) node.range.countMinusOne += groupsBase; // refined group + 1
			}
			m_clusterLODSegments->UpdateView(clusterLODSegmentsView.get(), gpuSegments.data());
			m_clusterLODNodes->UpdateView(clusterLODNodesView.get(), gpuNodes.data());
			if (clusterLODAssemblyInstancesView) {
				std::vector<ClusterLODAssemblyInstance> gpuInstances = asset.AssemblyInstances();
				const auto& portalParts = registration.portalParts;
				for (ClusterLODAssemblyInstance& instance : gpuInstances) {
					if ((instance.flags & CLOD_ASSEMBLY_INSTANCE_FLAG_PART_PORTAL) != 0u) {
						const auto partIt = instance.stackDepth < portalParts.size()
							? m_registeredMeshes.find(portalParts[instance.stackDepth]) : m_registeredMeshes.end();
						const RegisteredMesh* part = partIt != m_registeredMeshes.end() ? &partIt->second : nullptr;
						if (part == nullptr || part->nodesView == nullptr) {
							spdlog::error("CLodGeometryStore::RegisterMesh: hierarchy root globalID={} names part {} before it is registered",
								registration.meshIdentity, instance.stackDepth);
							return false;
						}
						// A portal replaces the traversal's assembly transform instead of composing with it, so a part's own
						// portals would draw in the wrong place: merging embeds merged meshes instead (ClusterLODMergeHierarchy.h).
						if (!part->portalParts.empty()) {
							spdlog::error("CLodGeometryStore::RegisterMesh: hierarchy root globalID={} opens part {}, which has portals of its own",
								registration.meshIdentity, instance.stackDepth);
							return false;
						}
						instance.targetRootNode += static_cast<uint32_t>(part->nodesView->GetOffset() / sizeof(ClusterLODNode));
						instance.stackDepth = 1u;
					} else {
						instance.targetRootNode += nodesBase;
					}
					if (instance.transformIndex != CLOD_ASSEMBLY_TRANSFORM_SENTINEL) instance.transformIndex += assemblyTransformBase;
				}
				m_clusterLODAssemblyInstances->UpdateView(clusterLODAssemblyInstancesView.get(), gpuInstances.data());
			}
		}

		CLodMeshMetadata clodMeshMetadata{};
		clodMeshMetadata.groupsBase = groupsBase;
		clodMeshMetadata.vertexFlags = registration.vertexFlags;
		clodMeshMetadata.vertexByteSize = registration.vertexByteSize;
		clodMeshMetadata.numVertices = registration.numVertices;
		clodMeshMetadata.meshFlags = registration.portalParts.empty() ? 0u : CLOD_MESH_FLAG_PART_PORTAL_ROOT;
		{
			// What it takes to know an instance selects exactly the coarsest level, without traversing it.
			const auto& groups = asset.Groups();
			const auto isCoarsest = [&](const ClusterLODGroup& group) {
				if (group.parentGroupId < 0) return true;
				const ClusterLODGroup& parent = groups[static_cast<size_t>(group.parentGroupId)];
				return parent.parentGroupId < 0 && parent.pageCount == 0u;
			};
			float minimum[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
			float maximum[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
			float refineError = -1.0f;
			float coarsestMinError = FLT_MAX;
			for (const ClusterLODGroup& group : groups) {
				// The ray tracing view takes the triangle branch of a forked DAG.
				if ((ClusterLODGroupBranches(group.flags) & CLOD_BRANCH_TRIANGLE) == 0u) continue;
				for (int axis = 0; axis < 3; ++axis) {
					const float center = group.bounds.center[axis];
					minimum[axis] = (std::min)(minimum[axis], center);
					maximum[axis] = (std::max)(maximum[axis], center);
				}
				if (!isCoarsest(group)) refineError = (std::max)(refineError, group.bounds.error);
				else if (group.pageCount != 0u) coarsestMinError = (std::min)(coarsestMinError, group.bounds.error);
			}
			const float center[3] = { (minimum[0] + maximum[0]) * 0.5f, (minimum[1] + maximum[1]) * 0.5f, (minimum[2] + maximum[2]) * 0.5f };
			float radius = 0.0f;
			for (const ClusterLODGroup& group : groups) {
				if ((ClusterLODGroupBranches(group.flags) & CLOD_BRANCH_TRIANGLE) == 0u) continue;
				const float dx = group.bounds.center[0] - center[0];
				const float dy = group.bounds.center[1] - center[1];
				const float dz = group.bounds.center[2] - center[2];
				radius = (std::max)(radius, std::sqrt(dx * dx + dy * dy + dz * dz) + group.bounds.radius);
			}
			clodMeshMetadata.coarseCutSphere[0] = center[0];
			clodMeshMetadata.coarseCutSphere[1] = center[1];
			clodMeshMetadata.coarseCutSphere[2] = center[2];
			clodMeshMetadata.coarseCutSphere[3] = radius;
			clodMeshMetadata.coarseCutRefineError = refineError;
			clodMeshMetadata.coarseCutMinError = coarsestMinError;
		}
		clodMeshMetadata.segmentsBase = static_cast<uint32_t>(clusterLODSegmentsView->GetOffset() / sizeof(ClusterLODGroupSegment));
		clodMeshMetadata.lodNodesBase = static_cast<uint32_t>(clusterLODNodesView->GetOffset() / sizeof(ClusterLODNode));
		clodMeshMetadata.rootNode = asset.RootNodeIndex() +
			static_cast<uint32_t>(clusterLODNodesView->GetOffset() / sizeof(ClusterLODNode)); // global
		clodMeshMetadata.groupChunkTableBase = (sharedGroupChunksView != nullptr)
			? static_cast<uint32_t>(sharedGroupChunksView->GetOffset() / sizeof(ClusterLODGroupChunk))
			: 0u;
		clodMeshMetadata.groupChunkTableCount = static_cast<uint32_t>(materializedGroupChunks.size());
		clodMeshMetadata.pageMapBase = pageMapGlobalBase;
		clodMeshMetadata.lodLevelInfoBase = hierarchyLevelInfoBase;
		clodMeshMetadata.lodLevelCount = static_cast<uint32_t>(lodLevelRoots.size());
		clodMeshMetadata.maxDepth = asset.MaxDepth();
		clodMeshMetadata.assemblyTransformBase = clusterLODAssemblyTransformsView != nullptr
			? static_cast<uint32_t>(clusterLODAssemblyTransformsView->GetOffset() / sizeof(ClusterLODAssemblyTransform))
			: 0u;
		clodMeshMetadata.assemblyTransformCount = static_cast<uint32_t>(asset.AssemblyTransforms().size());
		clodMeshMetadata.assemblyInstanceBase = clusterLODAssemblyInstancesView != nullptr
			? static_cast<uint32_t>(clusterLODAssemblyInstancesView->GetOffset() / sizeof(ClusterLODAssemblyInstance))
			: 0u;
		clodMeshMetadata.assemblyInstanceCount = static_cast<uint32_t>(asset.AssemblyInstances().size());
		clodMeshMetadata.assemblyBoneRemapBase = clusterLODAssemblyBoneRemapsView != nullptr
			? static_cast<uint32_t>(clusterLODAssemblyBoneRemapsView->GetOffset() / sizeof(ClusterLODAssemblyBoneRemap))
			: 0u;
		clodMeshMetadata.assemblyBoneRemapCount = static_cast<uint32_t>(asset.AssemblyBoneRemaps().size());
		clodMeshMetadata.nodeSkinningInfoBase = static_cast<uint32_t>(nodeSkinningInfoBase64);
		clodMeshMetadata.nodeSkinningInfoCount = requiresNodeSkinningSidecar
			? static_cast<uint32_t>(asset.NodeSkinningInfos().size())
			: 0u;
		clodMeshMetadata.nodeBoneIndexBase = static_cast<uint32_t>(nodeBoneIndexBase64);
		clodMeshMetadata.nodeBoneIndexCount = requiresNodeSkinningSidecar
			? static_cast<uint32_t>(asset.NodeBoneIndices().size())
			: 0u;
		clodMeshMetadata.nodeBoneLimit = requiresNodeSkinningSidecar ? asset.NodeBoneLimit() : 0u;
		const uint64_t meshIdentity = registration.meshIdentity;
		clodMeshMetadata.meshIdentityLo = static_cast<uint32_t>(meshIdentity);
		clodMeshMetadata.meshIdentityHi = static_cast<uint32_t>(meshIdentity >> 32u);
		clodMeshMetadata.materialSlotCount = asset.MaterialSlotCount();
		sharedState->ownedMeshMetadataView = m_clodMeshMetadata->AddData(&clodMeshMetadata, sizeof(CLodMeshMetadata), sizeof(CLodMeshMetadata));
		if (!sharedState->ownedMeshMetadataView) {
			spdlog::error("CLodGeometryStore::RegisterMesh: failed to allocate logical mesh metadata view for mesh globalID={}", registration.meshIdentity);
			return false;
		}
		if (sharedState->ownedMeshMetadataView != nullptr) {
			sharedState->clodMeshMetadataIndex = static_cast<uint32_t>(sharedState->ownedMeshMetadataView->GetOffset() / sizeof(CLodMeshMetadata));
		}
		// The GPU copy of every group names its part (this metadata row) where the CPU copy keeps firstGroupVertex,
		// which no shader reads: whatever reaches a group (a portal, a run record) finds the part's tables from it,
		// so no traversal record has to name a mesh.
		for (ClusterLODGroup& group : gpuGroups) group.firstGroupVertex = sharedState->clodMeshMetadataIndex;
		m_clusterLODGroups->UpdateView(clusterLODGroupsView.get(), gpuGroups.data());
		sharedState->ownedAssemblyMaterialBasesView = std::move(clusterLODAssemblyMaterialBasesView);
		{
			const auto& nodes = asset.Nodes();
			const auto& lodLevelRootsForLog = asset.LodLevelRoots();
			const uint32_t rootNode = asset.RootNodeIndex();
			const ClusterLODNode* root = rootNode < nodes.size() ? &nodes[rootNode] : nullptr;
			spdlog::debug(
				"CLOD mesh upload root: mesh={} groups={} nodes={} rootNode={} rootKind={} rootChildren={} rootError={} rootCullSphere=({},{},{},{}) rootLodSphere=({},{},{},{}) lodLevels={} maxDepth={} maxTraversalDepth={}",
				registration.meshIdentity,
				asset.Groups().size(),
				nodes.size(),
				rootNode,
				root != nullptr ? root->range.isGroup : 0xFFFFFFFFu,
				(root != nullptr && root->range.isGroup == CLOD_NODE_INTERNAL) ? (root->range.countMinusOne + 1u) : 0u,
				root != nullptr ? root->traversalMetric.maxQuadricError : 0.0f,
				root != nullptr ? root->traversalMetric.cullingSphere.x : 0.0f,
				root != nullptr ? root->traversalMetric.cullingSphere.y : 0.0f,
				root != nullptr ? root->traversalMetric.cullingSphere.z : 0.0f,
				root != nullptr ? root->traversalMetric.cullingSphere.w : 0.0f,
				root != nullptr ? root->traversalMetric.lodBoundingSphere.x : 0.0f,
				root != nullptr ? root->traversalMetric.lodBoundingSphere.y : 0.0f,
				root != nullptr ? root->traversalMetric.lodBoundingSphere.z : 0.0f,
				root != nullptr ? root->traversalMetric.lodBoundingSphere.w : 0.0f,
				lodLevelRootsForLog.size(),
				asset.MaxDepth(),
				asset.MaxTraversalDepth());
			for (uint32_t levelIndex = 0u; levelIndex < std::min<uint32_t>(static_cast<uint32_t>(lodLevelRootsForLog.size()), 8u); ++levelIndex)
			{
				const uint32_t levelRootNode = lodLevelRootsForLog[levelIndex];
				const ClusterLODNode* levelRoot = levelRootNode < nodes.size() ? &nodes[levelRootNode] : nullptr;
				spdlog::debug(
					"CLOD mesh upload lod root: mesh={} level={} node={} kind={} children={} error={} lodRadius={}",
					registration.meshIdentity,
					levelIndex,
					levelRootNode,
					levelRoot != nullptr ? levelRoot->range.isGroup : 0xFFFFFFFFu,
					(levelRoot != nullptr && levelRoot->range.isGroup == CLOD_NODE_INTERNAL) ? (levelRoot->range.countMinusOne + 1u) : 0u,
					levelRoot != nullptr ? levelRoot->traversalMetric.maxQuadricError : 0.0f,
					levelRoot != nullptr ? levelRoot->traversalMetric.lodBoundingSphere.w : 0.0f);
			}
		}
		sharedState->groupsBase = groupsBase;
		sharedState->groupCount = static_cast<uint32_t>(materializedGroupChunks.size());
		sharedState->ownedGroupChunksView = std::move(sharedGroupChunksView);
		sharedState->groupChunksView = sharedState->ownedGroupChunksView.get();
		sharedState->baselineGroupChunks = std::move(baselineGroupChunks);
		sharedState->groupResidentFlags = std::move(groupResidentFlags);
		sharedState->ownedPageMapView = std::move(pageMapView);
		sharedState->pageMapGlobalBase = pageMapGlobalBase;
		sharedState->totalPageMapEntries = totalPageMapEntries;
		sharedState->pageMapEntriesCPU.resize(totalPageMapEntries);
		sharedState->residentGroupAllocations.resize(sharedState->groupCount);

		{
			ZoneScopedN("CLodGeometryStore::RegisterMesh::PublishSharedStreamingState");
			auto& registered = m_registeredMeshes[&asset].streaming;
			if (registered != nullptr && registered != sharedState) {
				// Unreachable while CheckMesh refuses assets uploaded before; kept so a state is never left in the index.
				m_clodGroupRangeIndex.Remove(registered->groupsBase, registered->groupsBase + registered->groupCount, registered.get());
			}
			registered = sharedState;
			if (sharedState->groupCount != 0u) {
				m_clodGroupRangeIndex.Insert({ sharedState->groupsBase, sharedState->groupsBase + sharedState->groupCount, sharedState });
			}
			PublishCLodStreamingDomainEventForSharedState(br::render::CLodStreamingDomainEventKind::SharedMeshAdded, sharedState);
		}
	}

	{
		RegisteredMesh& registered = m_registeredMeshes[&asset];
		registered.groupsView = std::move(clusterLODGroupsView);
		registered.segmentsView = std::move(clusterLODSegmentsView);
		registered.nodesView = std::move(clusterLODNodesView);
		registered.nodeSkinningInfosView = std::move(clusterLODNodeSkinningInfosView);
		registered.nodeBoneIndicesView = std::move(clusterLODNodeBoneIndicesView);
		registered.assemblyTransformsView = std::move(clusterLODAssemblyTransformsView);
		registered.assemblyInstancesView = std::move(clusterLODAssemblyInstancesView);
		registered.assemblyBoneRemapsView = std::move(clusterLODAssemblyBoneRemapsView);
		registered.assemblyBoneRemapIndicesView = std::move(clusterLODAssemblyBoneRemapIndicesView);
		registered.portalParts = registration.portalParts;
	}
	{
		ZoneScopedN("MeshManager::AddMesh::ReleaseCpuData");
		asset.ReleaseChunkUploadData();
		asset.ReleaseHierarchyCpuData();
		asset.ReleaseGroupChunkMetadataCpuData();
	}

	return true;
}

void CLodGeometryStore::InvalidateCLodDiskStreamingPipeline() {
	std::lock_guard publicationLock(m_authoringMutex);
	m_clodDiskStreaming->Invalidate();
}

void CLodGeometryStore::RecomputeCLodActiveMaxTraversalDepth()
{
	std::lock_guard publicationLock(m_authoringMutex);
	uint32_t maxTraversalDepth = 0u;
	for (const auto& [_, registered] : m_registeredMeshes) {
		const auto& sharedState = registered.streaming;
		if (sharedState == nullptr || sharedState->activeInstanceCount == 0u) {
			continue;
		}

		maxTraversalDepth = std::max(maxTraversalDepth, sharedState->maxTraversalDepth);
	}

	m_clodActiveMaxTraversalDepth.store(maxTraversalDepth, std::memory_order_release);
}

void CLodGeometryStore::ProcessCLodDiskStreamingIO() {
	m_clodDiskStreaming->ProcessIO();
}



CLodGeometryStore::CLodGroupRangeIndex::~CLodGroupRangeIndex() {
	for (auto& block : m_blocks) {
		delete block.load(std::memory_order_relaxed);
	}
}

CLodGeometryStore::CLodGroupRangeIndex::ChunkSlot* CLodGeometryStore::CLodGroupRangeIndex::WritableSlot(uint32_t chunk) {
	const uint32_t blockIndex = chunk >> kBlockShift;
	if (blockIndex >= kBlockCount) {
		return nullptr;
	}
	Block* block = m_blocks[blockIndex].load(std::memory_order_acquire);
	if (block == nullptr) {
		// Only writers create blocks, and they are serialized.
		block = new Block();
		m_blocks[blockIndex].store(block, std::memory_order_release);
	}
	return &block->chunks[chunk & ((1u << kBlockShift) - 1u)];
}

const CLodGeometryStore::CLodGroupRangeIndex::ChunkSlot* CLodGeometryStore::CLodGroupRangeIndex::ReadableSlot(uint32_t chunk) const {
	const uint32_t blockIndex = chunk >> kBlockShift;
	if (blockIndex >= kBlockCount) {
		return nullptr;
	}
	const Block* block = m_blocks[blockIndex].load(std::memory_order_acquire);
	return block != nullptr ? &block->chunks[chunk & ((1u << kBlockShift) - 1u)] : nullptr;
}

template <typename Edit>
void CLodGeometryStore::CLodGroupRangeIndex::EditChunks(uint32_t begin, uint32_t end, Edit&& edit) {
	if (end <= begin) {
		return;
	}
	for (uint32_t chunk = begin >> kChunkShift; chunk <= ((end - 1u) >> kChunkShift); ++chunk) {
		ChunkSlot* slot = WritableSlot(chunk);
		if (slot == nullptr) {
			spdlog::error("CLod group range index: groups [{}, {}) are past its {} groups", begin, end, uint64_t(kBlockCount) << (kBlockShift + kChunkShift));
			return;
		}
		const std::shared_ptr<const Chunk> current = slot->load(std::memory_order_acquire);
		auto next = current ? std::make_shared<Chunk>(*current) : std::make_shared<Chunk>();
		edit(*next);
		slot->store(std::shared_ptr<const Chunk>(std::move(next)), std::memory_order_release);
	}
}

void CLodGeometryStore::CLodGroupRangeIndex::Insert(const CLodSharedStreamingRange& range) {
	EditChunks(range.begin, range.end, [&](Chunk& chunk) {
		const auto at = std::upper_bound(chunk.begin(), chunk.end(), range.begin, [](uint32_t value, const CLodSharedStreamingRange& entry) {
			return value < entry.begin;
		});
		chunk.insert(at, range);
	});
}

void CLodGeometryStore::CLodGroupRangeIndex::Remove(uint32_t begin, uint32_t end, const CLodSharedStreamingState* state) {
	EditChunks(begin, end, [&](Chunk& chunk) {
		std::erase_if(chunk, [&](const CLodSharedStreamingRange& entry) {
			return entry.begin == begin && entry.end == end && entry.state.get() == state;
		});
	});
}

std::shared_ptr<CLodGeometryStore::CLodSharedStreamingState> CLodGeometryStore::CLodGroupRangeIndex::Find(uint32_t groupGlobalIndex, uint32_t& outGroupLocalIndex) const {
	outGroupLocalIndex = 0u;
	const ChunkSlot* slot = ReadableSlot(groupGlobalIndex >> kChunkShift);
	if (slot == nullptr) {
		return nullptr;
	}
	const std::shared_ptr<const Chunk> chunk = slot->load(std::memory_order_acquire);
	if (!chunk || chunk->empty()) {
		return nullptr;
	}
	auto it = std::upper_bound(chunk->begin(), chunk->end(), groupGlobalIndex, [](uint32_t value, const CLodSharedStreamingRange& entry) {
		return value < entry.begin;
	});
	if (it == chunk->begin()) {
		return nullptr;
	}
	--it;
	if (groupGlobalIndex >= it->end || it->state == nullptr) {
		return nullptr;
	}
	outGroupLocalIndex = groupGlobalIndex - it->begin;
	return it->state;
}

void CLodGeometryStore::PublishCLodStreamingDomainEvent(br::render::CLodStreamingDomainEvent event) {
	if (event.groupCount == 0u && event.kind != br::render::CLodStreamingDomainEventKind::FullReset) {
		return;
	}

	const auto publicationEvent = event;
	{
		std::lock_guard lock(m_clodStreamingDomainEventsMutex);
		m_clodStreamingDomainEvents.push_back(std::move(event));
	}
	m_clodStreamingDomainEventGeneration.fetch_add(1u, std::memory_order_release);
	if (m_domainEventObserver) {
		m_domainEventObserver(publicationEvent);
	}
}

void CLodGeometryStore::PublishCLodStreamingDomainEventForSharedState(
	br::render::CLodStreamingDomainEventKind kind,
	const std::shared_ptr<CLodSharedStreamingState>& sharedState) {
	if (sharedState == nullptr || sharedState->groupCount == 0u) {
		return;
	}

	br::render::CLodStreamingDomainEvent event{};
	event.kind = kind;
	event.groupsBase = sharedState->groupsBase;
	event.groupCount = sharedState->groupCount;
	event.maxTraversalDepth = sharedState->maxTraversalDepth;
	event.coarsestRanges.reserve(sharedState->coarsestRanges.size());
	for (const auto& localRange : sharedState->coarsestRanges) {
		if (localRange.groupCount == 0u || localRange.firstGroup >= sharedState->groupCount) {
			continue;
		}
		const uint32_t clampedCount = std::min<uint32_t>(
			localRange.groupCount,
			sharedState->groupCount - localRange.firstGroup);
		if (clampedCount == 0u) {
			continue;
		}
		br::render::CLodActiveGroupRange range{};
		range.groupsBase = sharedState->groupsBase + localRange.firstGroup;
		range.groupCount = clampedCount;
		range.branches = localRange.branches;
		event.coarsestRanges.push_back(range);
	}
	PublishCLodStreamingDomainEvent(std::move(event));
}

void CLodGeometryStore::DrainCLodStreamingDomainEvents(std::vector<br::render::CLodStreamingDomainEvent>& outEvents, uint64_t& outGeneration) {
	outEvents.clear();
	{
		std::lock_guard lock(m_clodStreamingDomainEventsMutex);
		outEvents.swap(m_clodStreamingDomainEvents);
	}
	outGeneration = m_clodStreamingDomainEventGeneration.load(std::memory_order_acquire);
}

bool CLodGeometryStore::TryGetCLodParentGroup(uint32_t groupGlobalIndex, uint32_t& outParentGlobalIndex) const {
	uint32_t localIndex = 0u;
	auto sharedState = const_cast<CLodGeometryStore*>(this)->FindCLodSharedStreamingStateByGlobalGroup(groupGlobalIndex, localIndex);
	if (sharedState == nullptr || localIndex >= sharedState->parentGroupByLocal.size()) {
		return false;
	}

	const bool voxelParents = (GetCLodActiveBranches() & CLOD_BRANCH_VOXEL) != 0u &&
		localIndex < sharedState->voxelParentGroupByLocal.size();
	const int32_t parentLocal = voxelParents
		? sharedState->voxelParentGroupByLocal[localIndex]
		: sharedState->parentGroupByLocal[localIndex];
	if (parentLocal < 0) {
		return false;
	}

	const uint32_t parentLocalU32 = static_cast<uint32_t>(parentLocal);
	if (parentLocalU32 >= sharedState->groupCount || parentLocalU32 == localIndex) {
		return false;
	}

	outParentGlobalIndex = sharedState->groupsBase + parentLocalU32;
	return true;
}

void CLodGeometryStore::GetCLodChildGroups(uint32_t parentGroupGlobalIndex, std::vector<uint32_t>& outChildGroups) const {
	outChildGroups.clear();

	uint32_t localIndex = 0u;
	auto sharedState = const_cast<CLodGeometryStore*>(this)->FindCLodSharedStreamingStateByGlobalGroup(parentGroupGlobalIndex, localIndex);
	if (sharedState == nullptr || localIndex >= sharedState->childrenByLocalParent.size()) {
		return;
	}

	const bool voxelChildren = (GetCLodActiveBranches() & CLOD_BRANCH_VOXEL) != 0u &&
		localIndex < sharedState->voxelChildrenByLocalParent.size();
	const auto& localChildren = voxelChildren
		? sharedState->voxelChildrenByLocalParent[localIndex]
		: sharedState->childrenByLocalParent[localIndex];
	outChildGroups.reserve(localChildren.size());
	for (uint32_t childLocal : localChildren) {
		if (childLocal < sharedState->groupCount) {
			outChildGroups.push_back(sharedState->groupsBase + childLocal);
		}
	}
}

std::vector<uint32_t> CLodGeometryStore::GetCLodGroupMeshPageIndices(const CLodSharedStreamingState& state, uint32_t groupLocalIndex) const {
	std::vector<uint32_t> meshPageIndices;
	if (groupLocalIndex >= state.groups.size()) {
		return meshPageIndices;
	}

	if (groupLocalIndex + 1u < state.groupPageReferenceOffsets.size()) {
		const uint32_t refBegin = state.groupPageReferenceOffsets[groupLocalIndex];
		const uint32_t refEnd = state.groupPageReferenceOffsets[groupLocalIndex + 1u];
		if (refBegin <= refEnd && refEnd <= state.groupPageReferences.size()) {
			meshPageIndices.assign(state.groupPageReferences.begin() + refBegin, state.groupPageReferences.begin() + refEnd);
		}
	}

	const ClusterLODGroup& group = state.groups[groupLocalIndex];
	if (meshPageIndices.empty() && group.pageCount > 0u) {
		meshPageIndices.reserve(group.pageCount);
		for (uint32_t pageIndex = 0; pageIndex < group.pageCount; ++pageIndex) {
			meshPageIndices.push_back(group.pageMapBase + pageIndex);
		}
	}
	return meshPageIndices;
}

std::vector<uint32_t> CLodGeometryStore::GetCLodGroupPageMapOffsets(const CLodSharedStreamingState& state, uint32_t groupLocalIndex) const {
	std::vector<uint32_t> pageMapOffsets;
	if (groupLocalIndex >= state.groups.size()) {
		return pageMapOffsets;
	}

	const ClusterLODGroup& group = state.groups[groupLocalIndex];
	const std::vector<uint32_t> meshPageIndices = GetCLodGroupMeshPageIndices(state, groupLocalIndex);
	const uint32_t pageCount = !meshPageIndices.empty()
		? static_cast<uint32_t>(meshPageIndices.size())
		: group.pageCount;
	if (pageCount == 0u) {
		return pageMapOffsets;
	}
	if (group.pageCount != pageCount) {
		spdlog::warn(
			"CLod streaming: group {} has page-map count {} but {} streamable mesh pages",
			state.groupsBase + groupLocalIndex,
			group.pageCount,
			pageCount);
	}

	pageMapOffsets.reserve(pageCount);
	for (uint32_t pageOffset = 0u; pageOffset < pageCount; ++pageOffset) {
		pageMapOffsets.push_back(group.pageMapBase + pageOffset);
	}
	return pageMapOffsets;
}

bool CLodGeometryStore::ResolveCLodDiskReadGroup(uint32_t groupGlobalIndex, br::render::CLodDiskReadGroup& out) {
	uint32_t localIndex = 0u;
	auto sharedState = FindCLodSharedStreamingStateByGlobalGroup(groupGlobalIndex, localIndex);
	if (sharedState == nullptr) {
		return false;
	}

	if (localIndex >= sharedState->groupChunkHints.size() ||
		localIndex >= sharedState->residentGroupAllocations.size()) {
		return false;
	}

	const auto& sourceChunk = sharedState->groupChunkHints[localIndex];
	const auto& residentAllocations = sharedState->residentGroupAllocations[localIndex];
	const bool hasRequiredAllocations =
		IsCLodGroupResident(*sharedState, localIndex) &&
		(!residentAllocations.pageAllocations.empty() || sourceChunk.pageCount == 0u);
	if (hasRequiredAllocations || sharedState->cacheSource.containerFileName.empty()) {
		return false;
	}

	const auto& pageDiskLocators = sharedState->pageDiskLocators;
	if (localIndex >= sharedState->groups.size() ||
		pageDiskLocators.empty()) {
		return false;
	}
	const ClusterLODGroup& group = sharedState->groups[localIndex];
	std::vector<uint32_t> meshPageIndices = GetCLodGroupMeshPageIndices(*sharedState, localIndex);
	if (std::any_of(meshPageIndices.begin(), meshPageIndices.end(), [&](uint32_t pageIndex) { return pageIndex >= pageDiskLocators.size(); })) {
		return false;
	}

	out.groupLocalIndex = localIndex;
	out.groupsBase = sharedState->groupsBase;
	out.pageMapBase = group.pageMapBase;
	out.meshPageIndices = std::move(meshPageIndices);
	out.source = std::move(sharedState);
	return true;
}

bool CLodGeometryStore::GetCLodCompletionTarget(uint32_t groupGlobalIndex, br::render::CLodDiskCompletionTarget& out) {
	uint32_t localIndex = 0u;
	auto sharedState = FindCLodSharedStreamingStateByGlobalGroup(groupGlobalIndex, localIndex);
	if (sharedState == nullptr) {
		return false;
	}
	if (localIndex >= sharedState->baselineGroupChunks.size() ||
		localIndex >= sharedState->residentGroupAllocations.size() ||
		localIndex >= sharedState->groups.size()) {
		return false;
	}
	out.groupLocalIndex = localIndex;
	out.groupsBase = sharedState->groupsBase;
	out.baselineChunk = sharedState->baselineGroupChunks[localIndex];
	out.source = std::move(sharedState);
	return true;
}

void CLodGeometryStore::DrainCompletedCLodDiskStreamingGroups(std::vector<br::render::CLodDiskStreamingCompletion>& outCompletions) {
	m_clodDiskStreaming->DrainCompletions(outCompletions);
}

bool CLodGeometryStore::FreeCLodGroupEviction(uint32_t groupGlobalIndex) {
	return EvictCLodGroupResidency(groupGlobalIndex, false);
}

bool CLodGeometryStore::EvictCLodGroupResidency(uint32_t groupGlobalIndex, bool clearPageMapEntries) {
	uint32_t localIndex = 0u;
	auto sharedState = FindCLodSharedStreamingStateByGlobalGroup(groupGlobalIndex, localIndex);
	if (sharedState == nullptr) {
		return false;
	}

	std::lock_guard<std::mutex> residencyLock(m_clodResidencyMutex);
	const bool evicted = ApplyCLodGroupEviction(*sharedState, localIndex, clearPageMapEntries);
	return evicted;
}

bool CLodGeometryStore::CommitCLodGroupResidency(
	uint32_t groupGlobalIndex,
	const ClusterLODGroupChunk& chunk,
	std::span<const uint32_t> meshPageIndices,
	std::span<const GroupPageMapEntry> pageMapEntries,
	std::span<const PagePool::PageAllocation> pageAllocations,
	uint64_t streamedBytes) {
	uint32_t localIndex = 0u;
	auto sharedState = FindCLodSharedStreamingStateByGlobalGroup(groupGlobalIndex, localIndex);
	if (sharedState == nullptr ||
		localIndex >= sharedState->baselineGroupChunks.size() ||
		localIndex >= sharedState->residentGroupAllocations.size() ||
		localIndex >= sharedState->groupResidentFlags.size()) {
		return false;
	}

	const auto expectedMeshPageIndices = GetCLodGroupMeshPageIndices(*sharedState, localIndex);
	const auto expectedPageMapOffsets = GetCLodGroupPageMapOffsets(*sharedState, localIndex);
	if (meshPageIndices.size() != expectedMeshPageIndices.size() ||
		pageMapEntries.size() != expectedMeshPageIndices.size() ||
		pageAllocations.size() != expectedMeshPageIndices.size() ||
		expectedPageMapOffsets.size() != expectedMeshPageIndices.size()) {
		spdlog::warn(
			"CLod streaming: refusing to commit group {} residency because payload page counts do not match expected group pages (meshPages={}, pageMapEntries={}, allocations={}, pageMapOffsets={}, expected={})",
			groupGlobalIndex,
			meshPageIndices.size(),
			pageMapEntries.size(),
			pageAllocations.size(),
			expectedPageMapOffsets.size(),
			expectedMeshPageIndices.size());
		return false;
	}
	if (!expectedMeshPageIndices.empty() && sharedState->ownedPageMapView == nullptr) {
		spdlog::warn(
			"CLod streaming: refusing to commit group {} residency because the mesh page-map view is missing",
			groupGlobalIndex);
		return false;
	}

	for (size_t i = 0; i < expectedMeshPageIndices.size(); ++i) {
		if (meshPageIndices[i] != expectedMeshPageIndices[i] ||
			expectedPageMapOffsets[i] >= sharedState->pageMapEntriesCPU.size() ||
			!pageAllocations[i].IsValid() ||
			pageMapEntries[i].slabDescriptorIndex == 0u) {
			spdlog::warn(
				"CLod streaming: refusing to commit group {} residency because page {} is not fully renderable",
				groupGlobalIndex,
				i);
			return false;
		}
		if (m_clodPagePool != nullptr) {
			const uint32_t expectedSlabDescriptor = m_clodPagePool->GetSlabDescriptorIndex(pageAllocations[i]);
			const uint32_t expectedSlabByteOffset =
				static_cast<uint32_t>(m_clodPagePool->PageToSlabByteOffset(pageAllocations[i].firstPageID));
			if (pageMapEntries[i].slabDescriptorIndex != expectedSlabDescriptor ||
				pageMapEntries[i].slabByteOffset != expectedSlabByteOffset) {
				spdlog::warn(
					"CLod streaming: refusing to commit group {} residency because page {} map entry points at descriptor/offset {}:{} but allocation page {} resolves to {}:{}",
					groupGlobalIndex,
					i,
					pageMapEntries[i].slabDescriptorIndex,
					pageMapEntries[i].slabByteOffset,
					pageAllocations[i].firstPageID,
					expectedSlabDescriptor,
					expectedSlabByteOffset);
				return false;
			}
		}
	}

	std::lock_guard<std::mutex> residencyLock(m_clodResidencyMutex);

	auto& residentAllocations = sharedState->residentGroupAllocations[localIndex];
	const bool wasResident = IsCLodGroupResident(*sharedState, localIndex);
	const uint32_t previousAllocationCount = static_cast<uint32_t>(residentAllocations.pageAllocations.size());
	uint64_t previousAllocationBytes = 0u;
	if (m_clodPagePool != nullptr) {
		for (const PagePool::PageAllocation& allocation : residentAllocations.pageAllocations) {
			previousAllocationBytes += m_clodPagePool->GetPageSize(allocation.firstPageID);
		}
	}

	residentAllocations.Reset();
	residentAllocations.pageAllocations.assign(pageAllocations.begin(), pageAllocations.end());

	if (sharedState->ownedPageMapView) {
		for (size_t i = 0; i < meshPageIndices.size(); ++i) {
			const uint32_t pageMapOffset = expectedPageMapOffsets[i];
			if (pageMapOffset < sharedState->pageMapEntriesCPU.size()) {
				auto ownedEntry = pageMapEntries[i];
				ownedEntry.ownerMeshMetadataIndex = sharedState->clodMeshMetadataIndex;
				ownedEntry.ownerPageMapBase = sharedState->pageMapGlobalBase;
				sharedState->pageMapEntriesCPU[pageMapOffset] = ownedEntry;
			}
		}
		for (size_t i = 0; i < expectedPageMapOffsets.size(); ++i) {
			const auto pageMapOffset = expectedPageMapOffsets[i];
			if (pageMapOffset < sharedState->pageMapEntriesCPU.size()) {
				UploadCLodGroupPageMapRange(*sharedState, pageMapOffset,
					std::span<const GroupPageMapEntry>(
						&sharedState->pageMapEntriesCPU[pageMapOffset], 1));
			}
		}
	}

	sharedState->baselineGroupChunks[localIndex] = chunk;
	sharedState->groupResidentFlags[localIndex] = 1u;

	if (!wasResident) {
		m_debugResidentGroups.fetch_add(1u, std::memory_order_relaxed);
	}
	if (streamedBytes != 0u) {
		m_debugTotalStreamedBytes.fetch_add(streamedBytes, std::memory_order_relaxed);
	}
	const uint32_t newAllocationCount = static_cast<uint32_t>(residentAllocations.pageAllocations.size());
	uint64_t newAllocationBytes = 0u;
	if (m_clodPagePool != nullptr) {
		for (const PagePool::PageAllocation& allocation : residentAllocations.pageAllocations) {
			newAllocationBytes += m_clodPagePool->GetPageSize(allocation.firstPageID);
		}
	}
	if (newAllocationBytes >= previousAllocationBytes) {
		m_debugResidentAllocationBytes.fetch_add(
			newAllocationBytes - previousAllocationBytes,
			std::memory_order_relaxed);
	} else {
		const uint64_t difference = previousAllocationBytes - newAllocationBytes;
		const uint64_t previous =
			m_debugResidentAllocationBytes.load(std::memory_order_relaxed);
		m_debugResidentAllocationBytes.store(
			previous >= difference ? previous - difference : 0u,
			std::memory_order_relaxed);
	}
	if (newAllocationCount >= previousAllocationCount) {
		m_debugResidentAllocations.fetch_add(newAllocationCount - previousAllocationCount, std::memory_order_relaxed);
	} else {
		const uint32_t diff = previousAllocationCount - newAllocationCount;
		const uint32_t prev = m_debugResidentAllocations.load(std::memory_order_relaxed);
		m_debugResidentAllocations.store(prev >= diff ? prev - diff : 0u, std::memory_order_relaxed);
	}
	UploadCLodGroupChunk(*sharedState, localIndex);
	return true;
}

bool CLodGeometryStore::IsCLodGroupDiskIOQueued(uint32_t groupGlobalIndex) const {
	return m_clodDiskStreaming->IsGroupQueued(groupGlobalIndex);
}

bool CLodGeometryStore::HasPendingCLodDirectStorageLaunches() const {
	return m_clodDiskStreaming->HasPendingGpuReadLaunches();
}

bool CLodGeometryStore::HasPendingCLodDirectStorageUploads() const {
	return m_clodDiskStreaming->HasPendingGpuReadUploads();
}

std::pair<std::size_t, std::size_t> CLodGeometryStore::GetPendingCLodDirectStorageCounts() const {
	return m_clodDiskStreaming->GetPendingGpuReadCounts();
}

void CLodGeometryStore::SetCLodStreamingUploadFunction(PagePool::UploadFn fn) {
	m_clodStreamingUploadFn = std::move(fn);
	if (m_clodPagePool != nullptr) {
		m_clodPagePool->SetUploadFunction(m_clodStreamingUploadFn);
	}
}

void CLodGeometryStore::SetCLodStreamingWakeFunction(std::function<void()> fn) {
	m_clodDiskStreaming->SetWakeFunction(std::move(fn));
}

bool CLodGeometryStore::LaunchPendingCLodDirectStorageUploads(rhi::Timeline waitTimeline, uint64_t waitValue) {
	return m_clodDiskStreaming->LaunchPendingGpuReads(waitTimeline, waitValue);
}

bool CLodGeometryStore::QueueCLodGroupDiskIO(uint32_t groupGlobalIndex, const std::vector<bool>& segmentNeedsFetch, const std::vector<uint32_t>& preAllocatedPages, uint32_t priority, const CLodCache::GroupPayloadLayoutMetadata* prefetchedLayout) {
	return m_clodDiskStreaming->Queue(groupGlobalIndex, segmentNeedsFetch, preAllocatedPages, priority, prefetchedLayout);
}

uint32_t CLodGeometryStore::QueueCLodGroupDiskIOBatch(const std::vector<br::render::CLodGroupDiskIOBatchRequest>& requests, std::vector<bool>* outQueuedByRequest) {
	return m_clodDiskStreaming->QueueBatch(requests, outQueuedByRequest);
}

bool CLodGeometryStore::TryGetCLodGroupPayloadLayout(uint32_t groupGlobalIndex, CLodCache::GroupPayloadLayoutMetadata& outLayout, std::string* outMessage) {
	outLayout.Clear();
	if (outMessage) {
		outMessage->clear();
	}

	uint32_t groupLocalIndex = 0u;
	auto sharedState = FindCLodSharedStreamingStateByGlobalGroup(groupGlobalIndex, groupLocalIndex);
	if (sharedState == nullptr) {
		if (outMessage) {
			*outMessage = "streaming state not found for group";
		}
		return false;
	}

	if (sharedState->cacheSource.containerFileName.empty()) {
		if (outMessage) {
			*outMessage = "mesh has no CLod disk streaming source";
		}
		return false;
	}

	const auto& pageDiskLocators = sharedState->pageDiskLocators;
	if (groupLocalIndex >= sharedState->groups.size() ||
		pageDiskLocators.empty()) {
		if (outMessage) {
			*outMessage = "mesh page disk locator missing";
		}
		return false;
	}
	std::vector<uint32_t> meshPageIndices = GetCLodGroupMeshPageIndices(*sharedState, groupLocalIndex);
	if (std::any_of(meshPageIndices.begin(), meshPageIndices.end(), [&](uint32_t pageIndex) { return pageIndex >= pageDiskLocators.size(); })) {
		if (outMessage) {
			*outMessage = "mesh page disk locator missing";
		}
		return false;
	}

	uint32_t pageCount = 0u;
	if (!CLodCache::ReadContainerPageCount(sharedState->cacheSource, pageCount)) {
		if (outMessage) {
			*outMessage = "failed to open CLod container";
		}
		return false;
	}

	if (pageCount != pageDiskLocators.size()) {
		if (outMessage) {
			*outMessage = "mesh page locator count does not match CLod container";
		}
		return false;
	}

	if (!CLodCache::GetMeshPagePayloadLayout(
		std::span<const ClusterLODGroupDiskLocator>(pageDiskLocators.data(), pageDiskLocators.size()),
		std::span<const uint32_t>(meshPageIndices.data(), meshPageIndices.size()),
		outLayout)) {
		if (outMessage) {
			*outMessage = "failed to read CLod mesh page payload layout";
		}
		return false;
	}
	outLayout.groupChunkMetadata = groupLocalIndex < sharedState->baselineGroupChunks.size()
		? std::optional<ClusterLODGroupChunk>(sharedState->baselineGroupChunks[groupLocalIndex])
		: std::nullopt;

	if (outMessage) {
		*outMessage = "read CLod group payload layout";
	}
	return true;
}

br::render::CLodGroupStreamingInfo CLodGeometryStore::GetCLodGroupStreamingInfo(uint32_t groupGlobalIndex) const {
	br::render::CLodGroupStreamingInfo info{};

	uint32_t localIndex = 0u;
	auto sharedState = const_cast<CLodGeometryStore*>(this)->FindCLodSharedStreamingStateByGlobalGroup(groupGlobalIndex, localIndex);
	if (sharedState == nullptr) {
		return info;
	}

	if (localIndex >= sharedState->groupChunkHints.size()) {
		return info;
	}

	info.hint = sharedState->groupChunkHints[localIndex];
	info.groupsBase = sharedState->groupsBase;
	if (localIndex < sharedState->groups.size()) {
		const ClusterLODGroup& group = sharedState->groups[localIndex];
		info.group = group;
		info.pageMapBase = group.pageMapBase;
		info.meshPageIndices = GetCLodGroupMeshPageIndices(*sharedState, localIndex);
		info.meshPageBlobSizes.reserve(info.meshPageIndices.size());
		for (uint32_t meshPageIndex : info.meshPageIndices) {
			info.meshPageBlobSizes.push_back(
				meshPageIndex < sharedState->pageDiskLocators.size()
					? sharedState->pageDiskLocators[meshPageIndex].blobSizeBytes
					: 0u);
		}
		info.pageCount = static_cast<uint32_t>(info.meshPageIndices.size());
		const uint32_t firstSegment = group.firstSegment;
		const uint32_t segmentCount = group.segmentCount;
		if (firstSegment < sharedState->segments.size()) {
			const uint32_t clampedSegmentCount = std::min<uint32_t>(
				segmentCount,
				static_cast<uint32_t>(sharedState->segments.size() - firstSegment));
			info.segments.assign(
				sharedState->segments.begin() + firstSegment,
				sharedState->segments.begin() + firstSegment + clampedSegmentCount);
			info.referencedPageSegments.reserve(info.segments.size());
			for (uint32_t segmentOffset = 0u; segmentOffset < static_cast<uint32_t>(info.segments.size()); ++segmentOffset) {
				const ClusterLODGroupSegment& segment = info.segments[segmentOffset];
				if (segment.meshletCount == 0u || segment.pageIndex < group.pageMapBase) {
					continue;
				}
				const uint32_t localPageIndex = segment.pageIndex - group.pageMapBase;
				if (localPageIndex >= static_cast<uint32_t>(info.meshPageIndices.size())) {
					continue;
				}

				br::render::CLodGroupStreamingInfo::ReferencedPageSegment referenced{};
				referenced.meshPageIndex = info.meshPageIndices[localPageIndex];
				referenced.sourceGroupLocalIndex = localIndex;
				referenced.sourceGroupGlobalIndex = sharedState->groupsBase + localIndex;
				referenced.segmentGlobalIndex = firstSegment + segmentOffset;
				referenced.segment = segment;
				info.referencedPageSegments.push_back(referenced);
			}
		}
	}
	info.vertexByteSize = sharedState->vertexByteSize;
	info.valid = true;
	return info;
}

void CLodGeometryStore::ZeroCLodGroupChunkCounts(ClusterLODGroupChunk& chunk) {
	chunk.groupVertexCount = 0;
	chunk.meshletCount = 0;
	chunk.meshletTrianglesByteCount = 0;
}

bool CLodGeometryStore::IsCLodGroupResident(const CLodSharedStreamingState& state, uint32_t groupLocalIndex) const {
	if (groupLocalIndex >= state.groupResidentFlags.size()) {
		return false;
	}
	if (groupLocalIndex < state.groups.size() &&
		state.groups[groupLocalIndex].pageCount != 0u &&
		(groupLocalIndex >= state.residentGroupAllocations.size() ||
			state.residentGroupAllocations[groupLocalIndex].pageAllocations.empty())) {
		return false;
	}
	return state.groupResidentFlags[groupLocalIndex] != 0u;
}

bool CLodGeometryStore::IsCLodMeshPageReferencedByResidentGroup(const CLodSharedStreamingState& state, uint32_t meshPageIndex) const {
	const size_t groupCount = std::min(state.groups.size(), state.groupResidentFlags.size());
	for (size_t groupLocalIndex = 0; groupLocalIndex < groupCount; ++groupLocalIndex) {
		if (state.groupResidentFlags[groupLocalIndex] == 0u) {
			continue;
		}

		const std::vector<uint32_t> meshPageIndices = GetCLodGroupMeshPageIndices(
			state,
			static_cast<uint32_t>(groupLocalIndex));
		if (std::find(meshPageIndices.begin(), meshPageIndices.end(), meshPageIndex) != meshPageIndices.end()) {
			return true;
		}
	}
	return false;
}

void CLodGeometryStore::DeallocateCLodGroupChunkAllocations(CLodSharedStreamingState& state, uint32_t groupLocalIndex) {
	if (groupLocalIndex >= state.residentGroupAllocations.size()) {
		return;
	}

	auto& residentAllocations = state.residentGroupAllocations[groupLocalIndex];

	// Page ownership is managed by CLodStreamingSystem's page LRU.
	// We only clear metadata here, the pages themselves are returned to the
	// LRU by the streaming system when it evicts the group.

	// Clear page-pool fields in the baseline chunk so the shader sees zeros.
	if (groupLocalIndex < state.baselineGroupChunks.size()) {
		auto& chunk = state.baselineGroupChunks[groupLocalIndex];
		ZeroCLodGroupChunkCounts(chunk);
	}

	residentAllocations.Reset();
}

void CLodGeometryStore::ReleaseAllCLodGroupChunkAllocations(CLodSharedStreamingState& state) {
	for (uint32_t groupLocalIndex = 0u; groupLocalIndex < state.groupCount; ++groupLocalIndex) {
		DeallocateCLodGroupChunkAllocations(state, groupLocalIndex);
	}
}

void CLodGeometryStore::UploadCLodGroupChunkTable(const CLodSharedStreamingState& state) {
	if (state.groupChunksView == nullptr || state.baselineGroupChunks.empty()) {
		return;
	}

	std::vector<ClusterLODGroupChunk> materializedGroupChunks = state.baselineGroupChunks;
	const size_t groupCount = std::min(materializedGroupChunks.size(), state.groupResidentFlags.size());
	for (size_t i = 0; i < groupCount; ++i) {
		if (state.groupResidentFlags[i] == 0u) {
			ZeroCLodGroupChunkCounts(materializedGroupChunks[i]);
		}
	}

	if (m_clodStreamingUploadFn) {
		m_clodSharedGroupChunks->RetainExternalUpload(
			materializedGroupChunks.data(),
			materializedGroupChunks.size() * sizeof(ClusterLODGroupChunk),
			state.groupChunksView->GetOffset());
		m_clodStreamingUploadFn(
			materializedGroupChunks.data(),
			materializedGroupChunks.size() * sizeof(ClusterLODGroupChunk),
			org::runtime::UploadTarget::FromShared(m_clodSharedGroupChunks),
			state.groupChunksView->GetOffset());
		return;
	}

	m_clodSharedGroupChunks->UpdateView(state.groupChunksView, materializedGroupChunks.data());
}

void CLodGeometryStore::UploadCLodGroupChunk(const CLodSharedStreamingState& state, uint32_t groupLocalIndex) {
	if (state.groupChunksView == nullptr
		|| groupLocalIndex >= state.baselineGroupChunks.size()
		|| groupLocalIndex >= state.groupResidentFlags.size()) {
		return;
	}

	ClusterLODGroupChunk materializedGroupChunk = state.baselineGroupChunks[groupLocalIndex];
	if (state.groupResidentFlags[groupLocalIndex] == 0u) {
		ZeroCLodGroupChunkCounts(materializedGroupChunk);
	}

	const size_t byteOffset =
		state.groupChunksView->GetOffset() + static_cast<size_t>(groupLocalIndex) * sizeof(ClusterLODGroupChunk);
	const size_t byteSize = sizeof(ClusterLODGroupChunk);
	if (m_clodStreamingUploadFn) {
		m_clodSharedGroupChunks->RetainExternalUpload(
			&materializedGroupChunk, byteSize, byteOffset);
		m_clodStreamingUploadFn(
			&materializedGroupChunk,
			byteSize,
			org::runtime::UploadTarget::FromShared(m_clodSharedGroupChunks),
			byteOffset);
		return;
	}

	auto bulkWrite = m_clodSharedGroupChunks->BeginBulkWrite();
	if (bulkWrite.data != nullptr && byteOffset + byteSize <= bulkWrite.capacity) {
		std::memcpy(bulkWrite.data + byteOffset, &materializedGroupChunk, byteSize);
		m_clodSharedGroupChunks->EndBulkWrite(byteOffset, byteSize);
		return;
	}

	UploadCLodGroupChunkTable(state);
}

void CLodGeometryStore::UploadCLodGroupPageMapRange(
	CLodSharedStreamingState& state,
	uint32_t pageMapOffset,
	std::span<const GroupPageMapEntry> pageMapEntries) {
	if (state.ownedPageMapView == nullptr || pageMapEntries.empty()) {
		return;
	}

	const size_t byteOffset =
		state.ownedPageMapView->GetOffset() + static_cast<size_t>(pageMapOffset) * sizeof(GroupPageMapEntry);
	const size_t byteSize = pageMapEntries.size_bytes();
	if (m_clodStreamingUploadFn) {
		m_clodGroupPageMap->RetainExternalUpload(
			pageMapEntries.data(), byteSize, byteOffset);
		m_clodStreamingUploadFn(
			pageMapEntries.data(),
			byteSize,
			org::runtime::UploadTarget::FromShared(m_clodGroupPageMap),
			byteOffset);
		return;
	}

	auto bulkWrite = m_clodGroupPageMap->BeginBulkWrite();
	if (bulkWrite.data != nullptr && byteOffset + byteSize <= bulkWrite.capacity) {
		std::memcpy(bulkWrite.data + byteOffset, pageMapEntries.data(), byteSize);
		m_clodGroupPageMap->EndBulkWrite(byteOffset, byteSize);
		return;
	}

	if (m_clodStreamingUploadFn) {
		m_clodGroupPageMap->RetainExternalUpload(
			state.pageMapEntriesCPU.data(),
			state.pageMapEntriesCPU.size() * sizeof(GroupPageMapEntry),
			state.ownedPageMapView->GetOffset());
		m_clodStreamingUploadFn(
			state.pageMapEntriesCPU.data(),
			state.pageMapEntriesCPU.size() * sizeof(GroupPageMapEntry),
			org::runtime::UploadTarget::FromShared(m_clodGroupPageMap),
			state.ownedPageMapView->GetOffset());
	} else {
		m_clodGroupPageMap->UpdateView(state.ownedPageMapView.get(), state.pageMapEntriesCPU.data());
	}
}

bool CLodGeometryStore::ApplyCLodGroupEviction(CLodSharedStreamingState& state, uint32_t groupLocalIndex, bool clearPageMapEntries) {
	if (state.groupChunksView == nullptr || groupLocalIndex >= state.groupCount || groupLocalIndex >= state.baselineGroupChunks.size()) {
		return false;
	}

	if (groupLocalIndex >= state.groupResidentFlags.size()) {
		return false;
	}

	std::vector<uint32_t> pageMapOffsets;
	if (clearPageMapEntries) {
		pageMapOffsets = GetCLodGroupPageMapOffsets(state, groupLocalIndex);
	}

	auto clearUnreferencedPageMapEntries = [&]() {
		if (!clearPageMapEntries || state.ownedPageMapView == nullptr) {
			return;
		}

		const GroupPageMapEntry zeroEntry{};
		for (uint32_t pageOffset = 0u; pageOffset < static_cast<uint32_t>(pageMapOffsets.size()); ++pageOffset) {
			const uint32_t pageMapOffset = pageMapOffsets[pageOffset];
			if (pageMapOffset >= state.pageMapEntriesCPU.size()) {
				continue;
			}
			state.pageMapEntriesCPU[pageMapOffset] = zeroEntry;
			UploadCLodGroupPageMapRange(state, pageMapOffset, std::span<const GroupPageMapEntry>(&zeroEntry, 1));
		}
	};

	if (!IsCLodGroupResident(state, groupLocalIndex)) {
		UploadCLodGroupChunk(state, groupLocalIndex);
		clearUnreferencedPageMapEntries();
		return true; // Already non-resident.
	}

	state.groupResidentFlags[groupLocalIndex] = 0u;
	{
		uint32_t prev = m_debugResidentGroups.load(std::memory_order_relaxed);
		if (prev > 0u) m_debugResidentGroups.store(prev - 1u, std::memory_order_relaxed);
	}
	// Subtract allocation stats before deallocation zeroes the views.
	if (groupLocalIndex < state.residentGroupAllocations.size()) {
		auto& allocs = state.residentGroupAllocations[groupLocalIndex];
		const uint32_t ac = static_cast<uint32_t>(allocs.pageAllocations.size());
		uint64_t allocationBytes = 0u;
		if (m_clodPagePool != nullptr) {
			for (const PagePool::PageAllocation& allocation : allocs.pageAllocations) {
				allocationBytes += m_clodPagePool->GetPageSize(allocation.firstPageID);
			}
		}
		{
			uint32_t prevAllocs = m_debugResidentAllocations.load(std::memory_order_relaxed);
			m_debugResidentAllocations.store((prevAllocs >= ac) ? (prevAllocs - ac) : 0u, std::memory_order_relaxed);
		}
		const uint64_t previousBytes =
			m_debugResidentAllocationBytes.load(std::memory_order_relaxed);
		m_debugResidentAllocationBytes.store(
			previousBytes >= allocationBytes ? previousBytes - allocationBytes : 0u,
			std::memory_order_relaxed);
	}
	DeallocateCLodGroupChunkAllocations(state, groupLocalIndex);
	UploadCLodGroupChunk(state, groupLocalIndex);
	clearUnreferencedPageMapEntries();
	return true;
}

void CLodGeometryStore::GetCLodActiveUniqueAssetGroupRanges(std::vector<br::render::CLodActiveGroupRange>& outRanges, uint32_t& outMaxGroupIndex) const {
	std::lock_guard publicationLock(m_authoringMutex);
	outRanges.clear();
	outMaxGroupIndex = 0u;

	std::unordered_set<uint64_t> seenRanges;
	seenRanges.reserve(m_clodStreamingStateByInstanceIndex.size());

	for (const auto& [_, state] : m_clodStreamingStateByInstanceIndex) {
		if (state.groupCount == 0u) {
			continue;
		}

		const uint64_t key = (static_cast<uint64_t>(state.groupsBase) << 32ull) | static_cast<uint64_t>(state.groupCount);
		if (!seenRanges.insert(key).second) {
			continue;
		}

		br::render::CLodActiveGroupRange range{};
		range.groupsBase = state.groupsBase;
		range.groupCount = state.groupCount;
		outRanges.push_back(range);

		const uint32_t rangeEnd = state.groupsBase + state.groupCount;
		outMaxGroupIndex = std::max(outMaxGroupIndex, rangeEnd);
	}
}

void CLodGeometryStore::GetCLodCoarsestUniqueAssetGroupRanges(std::vector<br::render::CLodActiveGroupRange>& outRanges) const {
	std::lock_guard publicationLock(m_authoringMutex);
	outRanges.clear();

	std::unordered_set<uint64_t> seenRanges;
	seenRanges.reserve(m_clodStreamingStateByInstanceIndex.size());

	for (const auto& [_, state] : m_clodStreamingStateByInstanceIndex) {
		if (state.groupCount == 0u || state.sharedMeshState == nullptr) {
			continue;
		}

		const uint64_t key = (static_cast<uint64_t>(state.groupsBase) << 32ull) | static_cast<uint64_t>(state.groupCount);
		if (!seenRanges.insert(key).second) {
			continue;
		}

		const auto& coarsestRanges = state.sharedMeshState->coarsestRanges;
		if (coarsestRanges.empty()) {
			continue;
		}

		for (const auto& localRange : coarsestRanges) {
			if (localRange.groupCount == 0u || localRange.firstGroup >= state.groupCount) {
				continue;
			}

			const uint32_t clampedCount = std::min<uint32_t>(
				localRange.groupCount,
				state.groupCount - localRange.firstGroup);
			if (clampedCount == 0u) {
				continue;
			}

			br::render::CLodActiveGroupRange range{};
			range.groupsBase = state.groupsBase + localRange.firstGroup;
			range.groupCount = clampedCount;
			range.branches = localRange.branches;
			outRanges.push_back(range);
		}
	}
}

void CLodGeometryStore::GetCLodStreamingDomainSnapshot(br::render::CLodStreamingDomainSnapshot& outSnapshot) const {
	std::lock_guard publicationLock(m_authoringMutex);
	outSnapshot.activeRanges.clear();
	outSnapshot.coarsestRanges.clear();
	outSnapshot.maxGroupIndex = 0;

	std::unordered_set<uint64_t> seenRanges;
	seenRanges.reserve(m_clodStreamingStateByInstanceIndex.size());

	for (const auto& [_, state] : m_clodStreamingStateByInstanceIndex) {
		if (state.groupCount == 0u) {
			continue;
		}

		const uint64_t key = (static_cast<uint64_t>(state.groupsBase) << 32ull) | static_cast<uint64_t>(state.groupCount);
		if (!seenRanges.insert(key).second) {
			continue;
		}

		// Active range (same as GetCLodActiveUniqueAssetGroupRanges)
		br::render::CLodActiveGroupRange activeRange{};
		activeRange.groupsBase = state.groupsBase;
		activeRange.groupCount = state.groupCount;
		outSnapshot.activeRanges.push_back(activeRange);

		const uint32_t rangeEnd = state.groupsBase + state.groupCount;
		outSnapshot.maxGroupIndex = std::max(outSnapshot.maxGroupIndex, rangeEnd);

		if (state.sharedMeshState == nullptr) {
			continue;
		}

		// Coarsest ranges (same as GetCLodCoarsestUniqueAssetGroupRanges)
		for (const auto& localRange : state.sharedMeshState->coarsestRanges) {
			if (localRange.groupCount == 0u || localRange.firstGroup >= state.groupCount) {
				continue;
			}
			const uint32_t clampedCount = std::min<uint32_t>(
				localRange.groupCount,
				state.groupCount - localRange.firstGroup);
			if (clampedCount == 0u) {
				continue;
			}
			br::render::CLodActiveGroupRange coarsest{};
			coarsest.groupsBase = state.groupsBase + localRange.firstGroup;
			coarsest.groupCount = clampedCount;
			coarsest.branches = localRange.branches;
			outSnapshot.coarsestRanges.push_back(coarsest);
		}
	}
}

void CLodGeometryStore::PatchCLodGroupError(uint32_t groupGlobalIndex, float error) {
	// bounds.error is at byte offset 16 within ClusterLODGroup:
	// clodBounds { float center[3]; float radius; float error; }, so error is at offset 16
	constexpr size_t errorFieldOffset = 16;
	const size_t byteOffset = static_cast<size_t>(groupGlobalIndex) * sizeof(ClusterLODGroup) + errorFieldOffset;
	auto handle = m_clusterLODGroups->BeginBulkWrite();
	if (handle.data && byteOffset + sizeof(float) <= handle.capacity) {
		std::memcpy(handle.data + byteOffset, &error, sizeof(float));
		m_clusterLODGroups->EndBulkWrite(byteOffset, sizeof(float));
	}
}

br::render::CLodStreamingDebugStats CLodGeometryStore::GetCLodStreamingDebugStats() const {
	br::render::CLodStreamingDebugStats stats{};
	stats.residentGroups = m_debugResidentGroups.load(std::memory_order_relaxed);
	stats.residentAllocations = m_debugResidentAllocations.load(std::memory_order_relaxed);
	stats.residentAllocationBytes =
		m_debugResidentAllocationBytes.load(std::memory_order_relaxed);
	stats.totalStreamedBytes = m_debugTotalStreamedBytes.load(std::memory_order_relaxed);
	m_clodDiskStreaming->FillDebugStats(stats);

	return stats;
}

bool CLodGeometryStore::GetCLodRayTracingGroup(uint32_t groupGlobalIndex, br::render::CLodRayTracingGroupLookup& out) const {
	uint32_t localGroupIndex = 0u;
	const auto state = FindCLodSharedStreamingStateByGlobalGroup(groupGlobalIndex, localGroupIndex);
	if (state == nullptr) {
		return false;
	}

	std::lock_guard<std::mutex> residencyLock(m_clodResidencyMutex);
	if (localGroupIndex >= state->groups.size()
		|| localGroupIndex >= state->residentGroupAllocations.size()
		|| localGroupIndex >= state->baselineGroupChunks.size()
		|| !IsCLodGroupResident(*state, localGroupIndex)) {
		return false;
	}
	const ClusterLODGroup& group = state->groups[localGroupIndex];
	out.pagePool = m_clodPagePool;
	out.owner = state;
	out.containerPath = state->resolvedContainerPath;
	out.group.groupGlobalIndex = groupGlobalIndex;
	out.group.groupLocalIndex = localGroupIndex;
	out.group.group = group;
	out.group.chunk = state->baselineGroupChunks[localGroupIndex];
	out.group.pageAllocations = state->residentGroupAllocations[localGroupIndex].pageAllocations;
	out.group.segments.clear();
	if (group.firstSegment < state->segments.size()) {
		const uint32_t segmentCount = std::min<uint32_t>(group.segmentCount, static_cast<uint32_t>(state->segments.size() - group.firstSegment));
		out.group.segments.assign(state->segments.begin() + group.firstSegment, state->segments.begin() + group.firstSegment + segmentCount);
	}
	return true;
}

} // namespace clod
