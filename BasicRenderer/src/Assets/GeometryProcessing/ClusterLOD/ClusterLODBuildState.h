#pragma once

#include <CLod/ClusterLODUtilities.h>
#include <meshoptimizer.h>
#include <vector>
#include "../../../../shaders/Include/clod/clodPageFormat.h"

namespace clod_detail {
	constexpr uint32_t CLOD_STREAMING_PAGE_SIZE_BYTES = 256u * 1024u;
	constexpr uint32_t CLOD_VOXEL_ATTRIBUTE_SAMPLES_COMPACT = 0u;
	constexpr uint32_t CLOD_NATIVE_POSITION_FORMAT = CLOD_POSITION_FORMAT_FLOAT3;
	constexpr uint32_t CLOD_NATIVE_POSITION_STRIDE_BYTES = CLOD_POSITION_FORMAT_FLOAT3_STRIDE_BYTES;

	inline void AppendBits(std::vector<uint32_t>& words, uint64_t& bitCursor, uint32_t value, uint32_t bitCount)
	{
		if (bitCount == 0)
		{
			return;
		}

		const uint64_t requiredBits = bitCursor + bitCount;
		const size_t requiredWords = static_cast<size_t>((requiredBits + 31ull) / 32ull);
		if (words.size() < requiredWords)
		{
			words.resize(requiredWords, 0u);
		}

		const uint64_t bitOffset = bitCursor & 31ull;
		const uint64_t wordIndex = bitCursor >> 5ull;
		const uint64_t mask = (bitCount >= 32u) ? 0xffffffffull : ((1ull << bitCount) - 1ull);
		const uint64_t clampedValue = static_cast<uint64_t>(value) & mask;
		words[static_cast<size_t>(wordIndex)] |= static_cast<uint32_t>(clampedValue << bitOffset);

		const uint32_t spillBits = static_cast<uint32_t>(bitOffset) + bitCount;
		if (spillBits > 32u)
		{
			if (words.size() <= static_cast<size_t>(wordIndex + 1ull))
			{
				words.resize(static_cast<size_t>(wordIndex + 2ull), 0u);
			}
			words[static_cast<size_t>(wordIndex + 1ull)] |= static_cast<uint32_t>(clampedValue >> (32u - static_cast<uint32_t>(bitOffset)));
		}

		bitCursor += bitCount;
	}

	inline size_t ComputePageBlobSize(
		uint32_t attributeMask,
		uint32_t meshletCount,
		uint32_t pageUvSetCount,
		uint32_t totalPositionBytes,
		const std::vector<uint64_t>& totalUvBitsPerSet,
		uint32_t totalVertexCount,
		uint32_t totalNormalWords,
		uint32_t totalTangentFrameWords,
		uint32_t totalColorWords,
		uint32_t totalBoneIndexCount,
		uint32_t totalTriangleBytes)
	{
		auto align4 = [](size_t v) -> size_t { return (v + 3u) & ~size_t(3); };

		size_t size = CLOD_PAGE_HEADER_SIZE; // 64
		size = align4(size) + align4(static_cast<size_t>(meshletCount) * sizeof(CLodMeshletDescriptor));
		if ((attributeMask & CLOD_PAGE_ATTRIBUTE_HOST_WORDS) != 0u)
		{
			size = align4(size) + align4(static_cast<size_t>(meshletCount) * sizeof(uint32_t));
		}
		if (pageUvSetCount > 0u)
		{
			size = align4(size) + align4(static_cast<size_t>(meshletCount) * static_cast<size_t>(pageUvSetCount) * sizeof(CLodMeshletUvDescriptor));
		}
		size = align4(size) + align4(static_cast<size_t>(totalPositionBytes));
		if ((attributeMask & CLOD_PAGE_ATTRIBUTE_NORMAL) != 0u)
		{
			size = align4(size) + align4(static_cast<size_t>(totalNormalWords) * sizeof(uint32_t));
		}
		if ((attributeMask & CLOD_PAGE_ATTRIBUTE_TANGENT_FRAME) != 0u)
		{
			size = align4(size) + align4(static_cast<size_t>(totalTangentFrameWords) * sizeof(uint32_t));
		}
		if ((attributeMask & CLOD_PAGE_ATTRIBUTE_COLOR) != 0u)
		{
			size = align4(size) + align4(static_cast<size_t>(totalColorWords) * sizeof(uint32_t));
		}
		if ((attributeMask & CLOD_PAGE_ATTRIBUTE_JOINTS) != 0u)
		{
			size = align4(size) + align4(static_cast<size_t>(totalVertexCount) * sizeof(DirectX::XMUINT4) * 2u);
		}
		if ((attributeMask & CLOD_PAGE_ATTRIBUTE_WEIGHTS) != 0u)
		{
			size = align4(size) + align4(static_cast<size_t>(totalVertexCount) * sizeof(DirectX::XMFLOAT4) * 2u);
		}
		if (pageUvSetCount > 0u)
		{
			size = align4(size) + align4(static_cast<size_t>(pageUvSetCount) * sizeof(uint32_t));
			for (uint32_t uvSetIndex = 0; uvSetIndex < pageUvSetCount; ++uvSetIndex)
			{
				const uint64_t totalUvBits = uvSetIndex < totalUvBitsPerSet.size() ? totalUvBitsPerSet[uvSetIndex] : 0ull;
				size = align4(size) + align4(static_cast<size_t>((totalUvBits + 31ull) / 32ull) * sizeof(uint32_t));
			}
		}
		size = align4(size) + align4(static_cast<size_t>(totalBoneIndexCount) * sizeof(uint32_t));
		size = align4(size) + align4(static_cast<size_t>(totalTriangleBytes));
		return align4(size);
	}

	// One group's error channels (stage 3, docs/clod-simplification-validation.md), mesh units: what the group's simplified output
	// (the clusters of the segments that refine into it) deviates from the original surface, made monotone through the DAG.
	struct ClusterLODGroupErrorChannels
	{
		float geometric = 0.0f;  // two-sided sampled deviation; FLT_MAX for a terminal group
		float appearance = 0.0f; // sqrt of the integrated squared shading-normal chord (sqrt Q_N)
	};

	struct ClusterLODBuildState
	{
		std::vector<ClusterLODGroup> groups;
		std::vector<ClusterLODGroupSegment> segments;
		std::vector<BoundingSphere> segmentBounds;
		std::vector<ClusterLODGroupChunk> groupChunks;
		std::vector<std::vector<std::vector<std::byte>>> groupPageBlobs;

		// Raw per-group streams kept for voxel fallback candidate construction.
		std::vector<std::vector<std::byte>> groupVertexChunks;
		std::vector<std::vector<std::byte>> groupSkinningChunks;
		std::vector<std::vector<uint32_t>> groupMeshletVertexChunks;
		std::vector<std::vector<meshopt_Meshlet>> groupMeshletChunks;
		std::vector<std::vector<uint8_t>> groupMeshletTriangleChunks;
		std::vector<std::vector<int32_t>> groupMeshletRefinedGroupChunks;
		// Stage 6 texture channel only (lodErrorChannelsTexture): each group vertex's build vertex id, to read its UV set and chart.
		std::vector<std::vector<uint32_t>> groupVertexGlobalIdChunks;

		std::vector<ClusterLODNode> nodes;
		std::vector<ClusterLODNodeRangeAlloc> lodNodeRanges;
		std::vector<uint32_t> lodLevelRoots;
		std::vector<uint8_t> traversalGroupMask;
		uint32_t topRootNode = 0;
		uint32_t maxDepth = 0;
		uint32_t maxTraversalDepth = 0;
		VoxelGroupMapping voxelGroupMapping;
		std::vector<VoxelGroupPayload> voxelCarryPayloads;

		// A forked DAG (CLOD_GROUP_FLAG_BRANCH_*): the voxel-branch bounds of shared groups whose boundary differs there.
		// BuildClusterLODTraversalHierarchy turns them, and any parent that differs per branch, into shadow records.
		std::vector<clodBounds> forkVoxelBounds;
		std::vector<uint8_t> forkHasVoxelBounds;
		// Per group when ClusterLODBuilderSettings::lodErrorChannels measured them; empty otherwise. The traversal hierarchy
		// writes them into its nodes.
		std::vector<ClusterLODGroupErrorChannels> errorChannels;

		// Stage 6 step 2 (ClusterLODBuilderSettings::lodErrorChannelsTextureRemap): per group, per meshlet of its raw meshlet chunk
		// (the order of its page blobs), the cluster's UV remap block (ClusterLODUvRemap.h), empty for most and when the setting is
		// off. FinalizeMeshWidePagePacking appends them to their clusters' pages and counts what it wrote.
		std::vector<std::vector<std::vector<std::byte>>> meshletUvRemaps;
		uint32_t uvRemapClustersWritten = 0;
		uint64_t uvRemapBytesWritten = 0;
		// Stage 6 step 3 (ClusterLODBuilderSettings::lodNormalSpread): per group, per meshlet of its raw meshlet chunk, the cluster's
		// normal spread block (ClusterLODNormalSpread.h), empty for leaves, flat clusters and when the setting is off.
		// FinalizeMeshWidePagePacking appends them to their clusters' pages after any remap block and counts what it wrote.
		std::vector<std::vector<std::vector<std::byte>>> meshletNormalSpreads;
		uint32_t normalSpreadClustersWritten = 0;
		uint64_t normalSpreadBytesWritten = 0;
	};

	// One group's clusters to pages, for builders that form their own groups (merge hierarchies).
	struct MergeCapturedCluster
	{
		int32_t refinedGroup = -1;
		clodBounds bounds{};
		uint32_t indicesOffset = 0;
		uint32_t indexCount = 0;
		uint32_t vertexCount = 0;
		uint32_t materialSlot = 0;
	};
	struct MergeCapturedGroup
	{
		int depth = 0;
		clodBounds simplified{};
		std::vector<unsigned int> flattenedIndices; // global vertex indices, cluster after cluster
		std::vector<MergeCapturedCluster> clusters;
		bool writeMaterialSlots = false;
	};
	struct MergeGroupOutput
	{
		ClusterLODGroup group{};
		std::vector<ClusterLODGroupSegment> segments;
		std::vector<BoundingSphere> segmentBounds;
		std::vector<std::vector<std::byte>> pageBlobs;
		ClusterLODGroupChunk groupChunk{};
	};
	MergeGroupOutput BuildMergeGroupOutput(
		const MergeCapturedGroup& group,
		uint32_t sourceGroupLocalIndex,
		const std::vector<std::byte>& vertices,
		unsigned int vertexFlags,
		size_t vertexStrideBytes);

	// A merge node's voxel children voxelized together (ClusterLODMergeHierarchy.cpp), before it is accepted.
	struct MergeVoxelization
	{
		VoxelGroupPayload payload;
		uint32_t cubes = 0;
	};
	// Voxelizes triangles (clod::VertexLayout: position, normal, then UV set 0) at voxelWidth. False when nothing is
	// covered or the grid would be too large.
	bool VoxelizeMergeTriangles(
		const std::vector<std::byte>& vertices,
		size_t vertexStrideBytes,
		const std::vector<uint32_t>& indices,
		float voxelWidth,
		uint32_t raysPerCell,
		MergeVoxelization& out);
	// An accepted voxelization as group `groupIndex`, every cell refining into refinedGroup: its packed records go into
	// state's voxel mapping, and the group (CLOD_GROUP_FLAG_IS_VOXEL; bounds, depth and firstSegment are the caller's)
	// with its segments and pages is returned.
	MergeGroupOutput AppendMergeVoxelGroup(ClusterLODBuildState& state, const MergeVoxelization& voxels, uint32_t groupIndex, int32_t refinedGroup);

	void FinalizeMeshWidePagePacking(
		ClusterLODBuildState& state,
		std::vector<std::vector<std::byte>>& outMeshPageBlobs,
		std::vector<uint32_t>& outGroupPageReferences,
		std::vector<uint32_t>& outGroupPageReferenceOffsets,
		uint32_t& outTrianglePageCount,
		uint32_t& outVoxelPageBase,
		uint32_t& outVoxelPageCount);
}
