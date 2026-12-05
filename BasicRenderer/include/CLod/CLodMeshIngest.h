#pragma once

// The mesh-ingest interface: what an importer hands CLod's builder for one mesh. An importer appends interleaved vertices
// (clod::VertexLayout for its flags), optional skinning vertices and triangle indices, sets the UV sets and the material's
// appearance, and asks for the build. CLod never knows the importer. BasicRenderer's importers fill a MeshIngestBuilder
// (BasicRenderer/Assets/ClusterLODTypes.h), which is a MeshIngest that can also make the renderer's Mesh.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include <DirectXMath.h>

#include <CLod/CLodSourceTypes.h>
#include <CLod/ClusterLODBuildTypes.h>

namespace clod {

class MeshIngest {
public:
	MeshIngest(
		unsigned int vertexSize,
		unsigned int skinningVertexSize,
		unsigned int flags,
		ClusterLODBuilderSettings clusterLODBuilderSettings = {})
		: m_vertexSize(vertexSize),
		  m_skinningVertexSize(skinningVertexSize),
		  m_flags(flags),
		  m_clusterLODBuilderSettings(ApplyClusterLODBuilderEnvironmentOverrides(std::move(clusterLODBuilderSettings))) {}

	void ReserveVertices(size_t vertexCount) {
		m_vertices.reserve(vertexCount * static_cast<size_t>(m_vertexSize));
	}

	void ReserveIndices(size_t indexCount) {
		m_indices.reserve(indexCount);
	}

	void AppendVertexBytes(const std::byte* data, size_t byteCount) {
		if (byteCount != m_vertexSize) {
			throw std::runtime_error("MeshIngestBuilder vertex byte size mismatch");
		}
		m_vertices.insert(m_vertices.end(), data, data + byteCount);
	}

	// Skinning vertices: position and normal (float3 each), then eight joint indices (uint32) and eight weights (float).
	void AppendSkinningVertexBytes(const std::byte* data, size_t byteCount) {
		if (m_skinningVertexSize == 0) {
			throw std::runtime_error("MeshIngestBuilder has no skinning vertex format");
		}
		if (byteCount != m_skinningVertexSize) {
			throw std::runtime_error("MeshIngestBuilder skinning vertex byte size mismatch");
		}
		constexpr size_t kMaxDebugVertices = 4u;
		constexpr size_t kMaxSkinInfluences = 8u;
		if (m_skinningDebugPositions.size() / 3u < kMaxDebugVertices) {
			const size_t jointsOffset = sizeof(DirectX::XMFLOAT3) + sizeof(DirectX::XMFLOAT3);
			const size_t weightsOffset = jointsOffset + sizeof(uint32_t) * kMaxSkinInfluences;
			if (byteCount >= weightsOffset + sizeof(float) * kMaxSkinInfluences) {
				const auto oldJointCount = m_skinningDebugJoints.size();
				const auto oldPositionCount = m_skinningDebugPositions.size();
				m_skinningDebugJoints.resize(oldJointCount + kMaxSkinInfluences);
				m_skinningDebugWeights.resize(oldJointCount + kMaxSkinInfluences);
				m_skinningDebugPositions.resize(oldPositionCount + 3u);
				m_skinningDebugNormals.resize(oldPositionCount + 3u);
				std::memcpy(m_skinningDebugPositions.data() + oldPositionCount, data, sizeof(float) * 3u);
				std::memcpy(m_skinningDebugNormals.data() + oldPositionCount, data + sizeof(DirectX::XMFLOAT3), sizeof(float) * 3u);
				std::memcpy(m_skinningDebugJoints.data() + oldJointCount, data + jointsOffset, sizeof(uint32_t) * kMaxSkinInfluences);
				std::memcpy(m_skinningDebugWeights.data() + oldJointCount, data + weightsOffset, sizeof(float) * kMaxSkinInfluences);
			}
		}
		m_skinningVertices.insert(m_skinningVertices.end(), data, data + byteCount);
	}

	void AppendIndex(uint32_t index) {
		m_indices.push_back(index);
	}

	void AppendIndices(const uint32_t* data, size_t count) {
		m_indices.insert(m_indices.end(), data, data + count);
	}

	void SetUvSets(std::vector<UvSetData> uvSets) {
		m_uvSets = std::move(uvSets);
	}

	// Stage 6: the material's base colour, for the colour-weighted texture term (only read when it is enabled).
	void SetMaterialAppearance(std::shared_ptr<const ClusterLODMaterialAppearance> appearance) {
		m_materialAppearance = std::move(appearance);
	}

	const std::shared_ptr<const ClusterLODMaterialAppearance>& GetMaterialAppearance() const {
		return m_materialAppearance;
	}

	const std::vector<UvSetData>& GetUvSets() const {
		return m_uvSets;
	}

	const std::vector<std::byte>& GetVertices() const {
		return m_vertices;
	}

	const std::vector<std::byte>& GetSkinningVertices() const {
		return m_skinningVertices;
	}

	const std::vector<uint32_t>& GetIndices() const {
		return m_indices;
	}

	unsigned int GetVertexSize() const {
		return m_vertexSize;
	}

	unsigned int GetSkinningVertexSize() const {
		return m_skinningVertexSize;
	}

	unsigned int GetFlags() const {
		return m_flags;
	}

	// Runs the full ClusterLOD build pipeline (CPU-only).
	ClusterLODPrebuildArtifacts BuildClusterLODArtifacts(
		const VoxelCoverageMaterialSampler* coverageMaterialSampler = nullptr) const;
	ClusterLODPrebuildArtifacts BuildVoxelOnlyClusterLODArtifacts(
		uint32_t maxCubesPerCluster = CLOD_VOXEL_MAX_CUBES_PER_CLUSTER) const;
	ClusterLODPrebuildArtifacts BuildVoxelOnlyClusterLODArtifacts(
		const ClusterLODVoxelGridOverride& grid,
		uint32_t maxCubesPerCluster = CLOD_VOXEL_MAX_CUBES_PER_CLUSTER) const;
	VoxelGroupPayload BuildVoxelOnlyPayload(const ClusterLODVoxelGridOverride& grid) const;
	VoxelGroupPayload BuildVoxelOnlyPayload(
		const ClusterLODVoxelGridOverride& grid,
		const VoxelCoverageMaterialSampler* coverageMaterialSampler) const;
	static ClusterLODPrebuildArtifacts BuildVoxelOnlyClusterLODArtifactsFromPayload(
		const VoxelGroupPayload& payload,
		const ClusterLODBuilderSettings& settings,
		uint32_t maxCubesPerCluster = CLOD_VOXEL_MAX_CUBES_PER_CLUSTER);

	void SetClusterLODBuilderSettings(const ClusterLODBuilderSettings& settings) {
		m_clusterLODBuilderSettings = settings;
	}

	// Drops the appended source geometry: an importer that read it only for something else (its cluster LOD data came from the
	// cache) builds the mesh as a cache hit does, from no source vertices.
	void ReleaseSourceGeometry() {
		m_vertices = {};
		m_skinningVertices = {};
		m_skinningDebugJoints = {};
		m_skinningDebugWeights = {};
		m_skinningDebugPositions = {};
		m_skinningDebugNormals = {};
		m_indices = {};
	}

	const ClusterLODBuilderSettings& GetClusterLODBuilderSettings() const {
		return m_clusterLODBuilderSettings;
	}

protected:
	// Protected for the host's ingest (BasicRenderer's MeshIngestBuilder::Build moves them into its Mesh).
	unsigned int m_vertexSize = 0;
	unsigned int m_skinningVertexSize = 0;
	unsigned int m_flags = 0;
	std::vector<std::byte> m_vertices;
	std::vector<std::byte> m_skinningVertices;
	// The first few skinning vertices' influences, kept for the host's skinning debug view.
	std::vector<uint32_t> m_skinningDebugJoints;
	std::vector<float> m_skinningDebugWeights;
	std::vector<float> m_skinningDebugPositions;
	std::vector<float> m_skinningDebugNormals;
	std::vector<uint32_t> m_indices;
	std::vector<UvSetData> m_uvSets;
	std::shared_ptr<const ClusterLODMaterialAppearance> m_materialAppearance;
	ClusterLODBuilderSettings m_clusterLODBuilderSettings{};
};

} // namespace clod
