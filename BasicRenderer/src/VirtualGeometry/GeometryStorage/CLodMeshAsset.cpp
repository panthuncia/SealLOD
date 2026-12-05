#include "BasicRenderer/Extensions/VirtualGeometry/CLodMeshAsset.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <span>

#include <spdlog/spdlog.h>

namespace clod {

namespace
{
	uint32_t ComputeCLodTraversalDepth(const std::vector<ClusterLODNode>& nodes, uint32_t rootNodeIndex)
	{
		if (rootNodeIndex >= nodes.size()) {
			return 0u;
		}

		std::function<uint32_t(uint32_t)> computeNodeDepth = [&](uint32_t nodeIndex) -> uint32_t {
			if (nodeIndex >= nodes.size()) {
				return 0u;
			}

			const ClusterLODNode& node = nodes[nodeIndex];
			if (node.range.isGroup != 0u) {
				return 1u;
			}

			const uint32_t childCount = node.range.countMinusOne + 1u;
			uint32_t maxChildDepth = 0u;
			for (uint32_t childIndex = 0; childIndex < childCount; ++childIndex) {
				maxChildDepth = std::max(maxChildDepth, computeNodeDepth(node.range.indexOrOffset + childIndex));
			}

			return 1u + maxChildDepth;
		};

		return computeNodeDepth(rootNodeIndex);
	}

	BoundingSphere BuildObjectBoundingSphereFromRootNode(const std::vector<ClusterLODNode>& nodes, uint32_t rootNodeIndex)
	{
		BoundingSphere sphere{};
		if (rootNodeIndex >= nodes.size()) {
			return sphere;
		}

		const ClusterLODTraversalMetric& metric = nodes[rootNodeIndex].traversalMetric;
		sphere.sphere = metric.cullingSphere;
		return sphere;
	}

	ClusterLODRuntimeSummary BuildRuntimeSummary(
		const std::vector<ClusterLODGroup>& groups,
		const std::vector<ClusterLODGroupSegment>& segments,
		const std::vector<ClusterLODGroupChunk>& groupChunks,
		std::span<const ClusterLODPartRecord> partRecords,
		uint32_t rootPartIndex)
	{
		ClusterLODRuntimeSummary summary{};
		summary.groupChunkHints.resize(groups.size());
		summary.parentGroupByLocal.assign(groups.size(), -1);
		summary.groupErrorByLocal.resize(groups.size(), 0.0f);
		summary.firstGroupVertexByLocal.resize(groups.size(), 0u);

		if (groups.empty()) {
			return summary;
		}

		for (size_t groupIndex = 0; groupIndex < groups.size(); ++groupIndex) {
			const auto& group = groups[groupIndex];
			summary.firstGroupVertexByLocal[groupIndex] = group.firstGroupVertex;
			summary.groupErrorByLocal[groupIndex] = group.bounds.error;
			if (groupIndex < groupChunks.size()) {
				const auto& chunk = groupChunks[groupIndex];
				auto& hint = summary.groupChunkHints[groupIndex];
				hint.groupVertexCount = chunk.groupVertexCount;
				hint.meshletCount = chunk.meshletCount;
				hint.meshletTrianglesByteCount = chunk.meshletTrianglesByteCount;
				hint.segmentCount = group.segmentCount;
				hint.pageCount = group.pageCount;
			}
			else {
				auto& hint = summary.groupChunkHints[groupIndex];
				hint.groupVertexCount = group.groupVertexCount;
				hint.meshletCount = group.meshletCount;
				hint.segmentCount = group.segmentCount;
				hint.pageCount = group.pageCount;
			}
		}

		const uint32_t localGroupCount = static_cast<uint32_t>(groups.size());
		// A forked DAG has a parent per branch (CLOD_GROUP_FLAG_BRANCH_*): an edge counts in the branches both ends are in.
		const bool forked = std::any_of(groups.begin(), groups.end(), [](const ClusterLODGroup& group) {
			return (group.flags & CLOD_GROUP_BRANCH_FLAGS) != 0u;
		});
		if (forked) {
			summary.voxelParentGroupByLocal.assign(groups.size(), -1);
		}
		for (uint32_t groupLocalIndex = 0u; groupLocalIndex < localGroupCount; ++groupLocalIndex) {
			const auto& group = groups[groupLocalIndex];
			const uint32_t parentBranches = ClusterLODGroupBranches(group.flags);
			const uint32_t segBegin = group.firstSegment;
			const uint32_t segEnd = std::min<uint32_t>(segBegin + group.segmentCount, static_cast<uint32_t>(segments.size()));
			for (uint32_t segIndex = segBegin; segIndex < segEnd; ++segIndex) {
				const int32_t refinedGroupLocal = segments[segIndex].refinedGroup;
				if (refinedGroupLocal < 0) {
					continue;
				}

				const uint32_t refinedGroupLocalU32 = static_cast<uint32_t>(refinedGroupLocal);
				if (refinedGroupLocalU32 >= localGroupCount) {
					continue;
				}

				if (!forked) {
					summary.parentGroupByLocal[refinedGroupLocalU32] = static_cast<int32_t>(groupLocalIndex);
					continue;
				}
				const uint32_t edgeBranches = parentBranches & ClusterLODGroupBranches(groups[refinedGroupLocalU32].flags);
				if ((edgeBranches & CLOD_BRANCH_TRIANGLE) != 0u) {
					summary.parentGroupByLocal[refinedGroupLocalU32] = static_cast<int32_t>(groupLocalIndex);
				}
				if ((edgeBranches & CLOD_BRANCH_VOXEL) != 0u) {
					summary.voxelParentGroupByLocal[refinedGroupLocalU32] = static_cast<int32_t>(groupLocalIndex);
				}
			}
		}

		// Merge-hierarchy children are reached through a page-less children group, not a segment: their streaming
		// parent is the parent node's own group.
		for (uint32_t groupLocalIndex = 0u; groupLocalIndex < localGroupCount; ++groupLocalIndex) {
			const auto& group = groups[groupLocalIndex];
			if ((group.flags & CLOD_GROUP_FLAG_MERGE_CHILD) == 0u) continue;
			if (group.parentGroupId < 0 || static_cast<uint32_t>(group.parentGroupId) >= localGroupCount ||
				static_cast<uint32_t>(group.parentGroupId) == groupLocalIndex) continue;
			const uint32_t branches = ClusterLODGroupBranches(group.flags);
			if ((branches & CLOD_BRANCH_TRIANGLE) != 0u && summary.parentGroupByLocal[groupLocalIndex] < 0) {
				summary.parentGroupByLocal[groupLocalIndex] = group.parentGroupId;
			}
			if (forked && (branches & CLOD_BRANCH_VOXEL) != 0u && summary.voxelParentGroupByLocal[groupLocalIndex] < 0) {
				summary.voxelParentGroupByLocal[groupLocalIndex] = group.parentGroupId;
			}
		}

		// The coarsest groups of each branch: the groups in it with no parent in it. Shadow records are in no branch.
		std::vector<uint32_t> rootBranches(localGroupCount, 0u);
		for (uint32_t groupLocalIndex = 0u; groupLocalIndex < localGroupCount; ++groupLocalIndex) {
			if (!forked) {
				rootBranches[groupLocalIndex] = summary.parentGroupByLocal[groupLocalIndex] < 0 ? CLOD_BRANCH_ALL : 0u;
				continue;
			}
			const uint32_t branches = ClusterLODGroupBranches(groups[groupLocalIndex].flags);
			if ((branches & CLOD_BRANCH_TRIANGLE) != 0u && summary.parentGroupByLocal[groupLocalIndex] < 0) {
				rootBranches[groupLocalIndex] |= CLOD_BRANCH_TRIANGLE;
			}
			if ((branches & CLOD_BRANCH_VOXEL) != 0u && summary.voxelParentGroupByLocal[groupLocalIndex] < 0) {
				rootBranches[groupLocalIndex] |= CLOD_BRANCH_VOXEL;
			}
		}
		if (forked) {
			// Each map answers for every group: a group in one branch only has the same parent in both.
			for (uint32_t groupLocalIndex = 0u; groupLocalIndex < localGroupCount; ++groupLocalIndex) {
				const uint32_t branches = ClusterLODGroupBranches(groups[groupLocalIndex].flags);
				if (branches == CLOD_BRANCH_VOXEL) {
					summary.parentGroupByLocal[groupLocalIndex] = summary.voxelParentGroupByLocal[groupLocalIndex];
				} else if (branches == CLOD_BRANCH_TRIANGLE) {
					summary.voxelParentGroupByLocal[groupLocalIndex] = summary.parentGroupByLocal[groupLocalIndex];
				}
			}
		}

		uint32_t rootGroupBegin = 0u;
		uint32_t rootGroupEnd = localGroupCount;
		if (!partRecords.empty() && rootPartIndex < partRecords.size()) {
			const ClusterLODPartRecord& rootPart = partRecords[rootPartIndex];
			rootGroupBegin = std::min(rootPart.groupBase, localGroupCount);
			const uint32_t availableGroups = localGroupCount - rootGroupBegin;
			rootGroupEnd = rootGroupBegin + std::min(rootPart.groupCount, availableGroups);
			if (rootGroupBegin == rootGroupEnd) {
				rootGroupBegin = 0u;
				rootGroupEnd = localGroupCount;
			}
		}

		uint32_t runStart = std::numeric_limits<uint32_t>::max();
		uint32_t runBranches = 0u;
		for (uint32_t groupLocalIndex = rootGroupBegin; groupLocalIndex < rootGroupEnd; ++groupLocalIndex) {
			const uint32_t branches = rootBranches[groupLocalIndex];
			if (runStart != std::numeric_limits<uint32_t>::max() && branches != runBranches) {
				summary.coarsestRanges.push_back({ runStart, groupLocalIndex - runStart, runBranches });
				runStart = std::numeric_limits<uint32_t>::max();
			}
			if (branches != 0u && runStart == std::numeric_limits<uint32_t>::max()) {
				runStart = groupLocalIndex;
				runBranches = branches;
			}
		}

		if (runStart != std::numeric_limits<uint32_t>::max()) {
			summary.coarsestRanges.push_back({
				runStart,
				rootGroupEnd - runStart,
				runBranches });
		}

		return summary;
	}

	void EnsureRootPartRecord(
		std::vector<ClusterLODPartRecord>& partRecords,
		uint32_t& rootPartIndex,
		uint32_t groupCount,
		uint32_t nodeCount,
		uint32_t transformCount,
		uint32_t instanceCount,
		uint32_t rootNode)
	{
		if (partRecords.empty()) {
			ClusterLODPartRecord rootPart{};
			rootPart.groupBase = 0u;
			rootPart.groupCount = groupCount;
			rootPart.nodeBase = 0u;
			rootPart.nodeCount = nodeCount;
			rootPart.transformBase = 0u;
			rootPart.transformCount = transformCount;
			rootPart.instanceBase = 0u;
			rootPart.instanceCount = instanceCount;
			rootPart.rootNode = rootNode;
			rootPart.flags = CLOD_PART_RECORD_FLAG_ROOT;
			partRecords.push_back(rootPart);
			rootPartIndex = 0u;
			return;
		}

		if (rootPartIndex >= partRecords.size()) {
			rootPartIndex = 0u;
		}
		partRecords[rootPartIndex].flags |= CLOD_PART_RECORD_FLAG_ROOT;
	}
}

CLodMeshAsset::CLodMeshAsset(std::optional<ClusterLODPrebuiltData>&& prebuilt)
	: m_prebuilt(std::move(prebuilt))
{
	if (m_prebuilt.has_value()) {
		ApplyPrebuiltData(*m_prebuilt);
	}
}

void CLodMeshAsset::EnsureApplied()
{
	if (m_prebuilt.has_value() && (m_groups.empty() || m_segments.empty() || m_nodes.empty())) {
		ApplyPrebuiltData(m_prebuilt.value());
	}
}

void CLodMeshAsset::ReleasePrebuiltCopyUnlessDiskBacked()
{
	if (!m_prebuilt.has_value()) {
		return;
	}
	const auto& prebuilt = *m_prebuilt;
	const bool needsCloneableDiskMetadata =
		!prebuilt.pageDiskLocators.empty() &&
		!prebuilt.cacheSource.containerFileName.empty();
	if (!needsCloneableDiskMetadata) {
		m_prebuilt.reset();
	}
}

void CLodMeshAsset::ClearCacheBuildChunkData(bool shrinkToFit)
{
	auto clearChunkStorage = [shrinkToFit](auto& chunks) {
		chunks.clear();
		if (shrinkToFit) {
			chunks.shrink_to_fit();
		}
	};

	clearChunkStorage(m_cacheBuildChunkData.groupPageBlobs);
	clearChunkStorage(m_cacheBuildChunkData.meshPageBlobs);
}

void CLodMeshAsset::ReleaseChunkUploadData()
{
	ClearCacheBuildChunkData(true);
}

void CLodMeshAsset::ReleaseHierarchyCpuData()
{
	m_groups.clear();
	m_groups.shrink_to_fit();
	m_segments.clear();
	m_segments.shrink_to_fit();
	m_nodes.clear();
	m_nodes.shrink_to_fit();
	m_nodeSkinningInfos.clear();
	m_nodeSkinningInfos.shrink_to_fit();
	m_nodeBoneIndices.clear();
	m_nodeBoneIndices.shrink_to_fit();
	m_assemblyTransforms.clear();
	m_assemblyTransforms.shrink_to_fit();
	m_assemblyTransformMaterialBases.clear();
	m_assemblyTransformMaterialBases.shrink_to_fit();
	m_assemblyInstances.clear();
	m_assemblyInstances.shrink_to_fit();
	m_assemblyBoneRemaps.clear();
	m_assemblyBoneRemaps.shrink_to_fit();
	m_assemblyBoneRemapIndices.clear();
	m_assemblyBoneRemapIndices.shrink_to_fit();
}

void CLodMeshAsset::ReleaseGroupChunkMetadataCpuData()
{
	m_groupChunks.clear();
	m_groupChunks.shrink_to_fit();
}

void CLodMeshAsset::ApplyPrebuiltData(const ClusterLODPrebuiltData& data)
{
	const bool hasDiskBackedStreamingSource = !data.pageDiskLocators.empty() && !data.cacheSource.containerFileName.empty();

	m_groups = data.groups;
	m_segments = data.segments;
	m_groupChunks = data.groupChunks;
	if (hasDiskBackedStreamingSource && m_groupChunks.size() != m_groups.size()) {
		m_groupChunks.assign(m_groups.size(), {});
		for (size_t groupIndex = 0; groupIndex < m_groups.size(); ++groupIndex) {
			m_groupChunks[groupIndex].groupVertexCount = m_groups[groupIndex].groupVertexCount;
			m_groupChunks[groupIndex].meshletCount = m_groups[groupIndex].meshletCount;
		}
	}
	ClearCacheBuildChunkData(false);
	m_groupDiskLocators = data.groupDiskLocators;
	m_pageDiskLocators = data.pageDiskLocators;
	m_groupPageReferences = data.groupPageReferences;
	m_groupPageReferenceOffsets = data.groupPageReferenceOffsets;
	m_trianglePageCount = data.trianglePageCount;
	m_voxelPageBase = data.voxelPageBase;
	m_voxelPageCount = data.voxelPageCount;
	m_cacheSource = data.cacheSource;
	m_nodes = data.nodes;
	m_nodeSkinningInfos = data.nodeSkinningInfos;
	m_nodeBoneIndices = data.nodeBoneIndices;
	m_nodeBoneLimit = data.nodeBoneLimit;
	m_lodNodeRanges = data.lodNodeRanges;
	m_lodLevelRoots = data.lodLevelRoots;
	m_assemblyTransforms = data.assemblyTransforms;
	m_assemblyTransformMaterialBases = data.assemblyTransformMaterialBases;
	m_materialSlotCount = (std::max)(data.materialSlotCount, 1u);
	m_externalParts = data.externalParts;
	m_paletteParts = data.paletteParts;
	m_assemblyInstances = data.assemblyInstances;
	m_assemblyBoneRemaps = data.assemblyBoneRemaps;
	m_assemblyBoneRemapIndices = data.assemblyBoneRemapIndices;
	m_partRecords = data.partRecords;
	m_rootPartIndex = data.rootPartIndex;
	m_topRootNode = 0;
	EnsureRootPartRecord(
		m_partRecords,
		m_rootPartIndex,
		static_cast<uint32_t>(m_groups.size()),
		static_cast<uint32_t>(m_nodes.size()),
		static_cast<uint32_t>(m_assemblyTransforms.size()),
		static_cast<uint32_t>(m_assemblyInstances.size()),
		m_topRootNode);
	m_runtimeSummary = BuildRuntimeSummary(
		m_groups,
		m_segments,
		m_groupChunks,
		m_partRecords,
		m_rootPartIndex);
	if (m_prebuilt.has_value()) {
		m_prebuilt->partRecords = m_partRecords;
		m_prebuilt->rootPartIndex = m_rootPartIndex;
	}
	m_objectBounds = data.objectBoundingSphere;
	{
		uint32_t voxelGroupCount = 0;
		for (const ClusterLODGroup& group : m_groups) {
			if ((group.flags & CLOD_GROUP_FLAG_IS_VOXEL) != 0u) {
				voxelGroupCount++;
			}
		}
		if (voxelGroupCount != 0u) {
			spdlog::debug(
				"ClusterLOD runtime adoption: groups={} voxel_groups={} nodes={} cache_hash=0x{:016X}",
				m_groups.size(),
				voxelGroupCount,
				m_nodes.size(),
				data.cacheSource.buildConfigHash);
		}
	}

	m_maxDepth = data.maxDepth;
	m_maxTraversalDepth = data.maxTraversalDepth;
	if (m_lodLevelRoots.empty()) {
		m_maxDepth = 0;
		for (const auto& group : m_groups) {
			m_maxDepth = std::max<uint32_t>(m_maxDepth, static_cast<uint32_t>(std::max(group.depth, 0)));
		}
		m_lodLevelRoots.resize(m_maxDepth + 1);
		for (uint32_t depth = 0; depth <= m_maxDepth; ++depth) {
			m_lodLevelRoots[depth] = 1u + depth;
		}
	}
	if (m_lodNodeRanges.empty()) {
		m_lodNodeRanges.resize(m_lodLevelRoots.size());
	}
	if (m_maxTraversalDepth == 0u && !m_nodes.empty()) {
		m_maxTraversalDepth = ComputeCLodTraversalDepth(m_nodes, m_topRootNode);
	}

	
	if (m_objectBounds.sphere.w <= 0.0f && !m_nodes.empty())
	{
		m_objectBounds = BuildObjectBoundingSphereFromRootNode(m_nodes, m_topRootNode);
	}
}

void CLodMeshAsset::AdoptDiskStreamingMetadata(const ClusterLODPrebuiltData& data)
{
	if (data.pageDiskLocators.empty() || data.cacheSource.containerFileName.empty()) {
		return;
	}

	m_groupDiskLocators = data.groupDiskLocators;
	m_pageDiskLocators = data.pageDiskLocators;
	m_groupPageReferences = data.groupPageReferences;
	m_groupPageReferenceOffsets = data.groupPageReferenceOffsets;
	m_trianglePageCount = data.trianglePageCount;
	m_voxelPageBase = data.voxelPageBase;
	m_voxelPageCount = data.voxelPageCount;
	m_cacheSource = data.cacheSource;
	m_partRecords = data.partRecords;
	m_rootPartIndex = data.rootPartIndex;
	EnsureRootPartRecord(
		m_partRecords,
		m_rootPartIndex,
		static_cast<uint32_t>(m_groups.size()),
		static_cast<uint32_t>(m_nodes.size()),
		static_cast<uint32_t>(m_assemblyTransforms.size()),
		static_cast<uint32_t>(m_assemblyInstances.size()),
		m_topRootNode);
	if (m_prebuilt.has_value()) {
		m_prebuilt->groupDiskLocators = data.groupDiskLocators;
		m_prebuilt->pageDiskLocators = data.pageDiskLocators;
		m_prebuilt->groupPageReferences = data.groupPageReferences;
		m_prebuilt->groupPageReferenceOffsets = data.groupPageReferenceOffsets;
		m_prebuilt->trianglePageCount = data.trianglePageCount;
		m_prebuilt->voxelPageBase = data.voxelPageBase;
		m_prebuilt->voxelPageCount = data.voxelPageCount;
		m_prebuilt->cacheSource = data.cacheSource;
		m_prebuilt->partRecords = m_partRecords;
		m_prebuilt->rootPartIndex = m_rootPartIndex;
	}

	if (m_groupChunks.size() != m_groups.size()) {
		m_groupChunks.assign(m_groups.size(), {});
		for (size_t groupIndex = 0; groupIndex < m_groups.size(); ++groupIndex) {
			m_groupChunks[groupIndex].groupVertexCount = m_groups[groupIndex].groupVertexCount;
			m_groupChunks[groupIndex].meshletCount = m_groups[groupIndex].meshletCount;
		}
	}

	m_runtimeSummary = BuildRuntimeSummary(
		m_groups,
		m_segments,
		m_groupChunks,
		m_partRecords,
		m_rootPartIndex);

	ClearCacheBuildChunkData(false);
}

ClusterLODPrebuiltData CLodMeshAsset::GetPrebuiltData() const
{
	ClusterLODPrebuiltData out = m_prebuilt.value_or(ClusterLODPrebuiltData{});
	if (!m_groups.empty()) {
		out.groups = m_groups;
	}
	if (!m_segments.empty()) {
		out.segments = m_segments;
	}
	out.objectBoundingSphere = m_objectBounds;
	if (!m_groupChunks.empty()) {
		out.groupChunks = m_groupChunks;
	}
	out.groupDiskLocators = m_groupDiskLocators;
	out.pageDiskLocators = m_pageDiskLocators;
	out.groupPageReferences = m_groupPageReferences;
	out.groupPageReferenceOffsets = m_groupPageReferenceOffsets;
	out.trianglePageCount = m_trianglePageCount;
	out.voxelPageBase = m_voxelPageBase;
	out.voxelPageCount = m_voxelPageCount;
	out.cacheSource = m_cacheSource;
	if (!m_nodes.empty()) {
		out.nodes = m_nodes;
	}
	if (!m_nodeSkinningInfos.empty()) out.nodeSkinningInfos = m_nodeSkinningInfos;
	if (!m_nodeBoneIndices.empty()) out.nodeBoneIndices = m_nodeBoneIndices;
	out.nodeBoneLimit = m_nodeBoneLimit;
	if (!m_lodNodeRanges.empty()) {
		out.lodNodeRanges = m_lodNodeRanges;
	}
	if (!m_lodLevelRoots.empty()) {
		out.lodLevelRoots = m_lodLevelRoots;
	}
	if (!m_assemblyTransforms.empty()) {
		out.assemblyTransforms = m_assemblyTransforms;
	}
	out.assemblyTransformMaterialBases = m_assemblyTransformMaterialBases;
	out.materialSlotCount = m_materialSlotCount;
	out.externalParts = m_externalParts;
	out.paletteParts = m_paletteParts;
	if (!m_assemblyInstances.empty()) {
		out.assemblyInstances = m_assemblyInstances;
	}
	if (!m_assemblyBoneRemaps.empty()) {
		out.assemblyBoneRemaps = m_assemblyBoneRemaps;
	}
	if (!m_assemblyBoneRemapIndices.empty()) {
		out.assemblyBoneRemapIndices = m_assemblyBoneRemapIndices;
	}
	if (!m_partRecords.empty()) {
		out.partRecords = m_partRecords;
	}
	out.rootPartIndex = m_rootPartIndex;
	out.maxDepth = m_maxDepth;
	out.maxTraversalDepth = m_maxTraversalDepth;
	return out;
}

ClusterLODCacheBuildPayload CLodMeshAsset::GetCacheBuildPayload() const
{
	ClusterLODCacheBuildPayload payload{};
	payload.groupPageBlobs = &m_cacheBuildChunkData.groupPageBlobs;
	payload.meshPageBlobs = &m_cacheBuildChunkData.meshPageBlobs;
	return payload;
}

ClusterLODCacheBuildOwnedData CLodMeshAsset::GetCacheBuildOwnedData() const
{
	ClusterLODCacheBuildOwnedData owned{};
	owned.groupPageBlobs = m_cacheBuildChunkData.groupPageBlobs;
	owned.meshPageBlobs = m_cacheBuildChunkData.meshPageBlobs;
	return owned;
}

} // namespace clod
