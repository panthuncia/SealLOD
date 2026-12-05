// clod::MeshIngest's builds. The zone names keep the MeshIngestBuilder names they had before the type moved into CLod.

#include <CLod/CLodMeshIngest.h>
#include <CLod/ClusterLODUtilities.h>
#include <CLod/VoxelGroupBuilder.h>

#include <tracy/Tracy.hpp>

namespace clod {

ClusterLODPrebuildArtifacts MeshIngest::BuildClusterLODArtifacts(
	const VoxelCoverageMaterialSampler* coverageMaterialSampler) const {
	ZoneScopedN("MeshIngestBuilder::BuildClusterLODArtifacts");
	TracyPlot("CLOD.Ingest.Vertices", static_cast<int64_t>(m_vertexSize != 0u ? m_vertices.size() / m_vertexSize : 0u));
	TracyPlot("CLOD.Ingest.Triangles", static_cast<int64_t>(m_indices.size() / 3u));
	const std::vector<std::byte>* skinningVertices = m_skinningVertices.empty() ? nullptr : &m_skinningVertices;
	return BuildClusterLODArtifactsFromGeometry(
		m_vertices,
		m_vertexSize,
		skinningVertices,
		m_skinningVertexSize,
		m_indices,
		m_uvSets,
		m_flags,
		m_clusterLODBuilderSettings,
		coverageMaterialSampler,
		m_materialAppearance.get());
}

ClusterLODPrebuildArtifacts MeshIngest::BuildVoxelOnlyClusterLODArtifacts(uint32_t maxCubesPerCluster) const {
	ZoneScopedN("MeshIngestBuilder::BuildVoxelOnlyClusterLODArtifacts");
	return BuildVoxelOnlyClusterLODArtifactsFromGeometry(
		m_vertices,
		m_vertexSize,
		m_indices,
		m_clusterLODBuilderSettings,
		maxCubesPerCluster);
}

ClusterLODPrebuildArtifacts MeshIngest::BuildVoxelOnlyClusterLODArtifacts(
	const ClusterLODVoxelGridOverride& grid,
	uint32_t maxCubesPerCluster) const {
	ZoneScopedN("MeshIngestBuilder::BuildVoxelOnlyClusterLODArtifacts::Grid");
	return BuildVoxelOnlyClusterLODArtifactsFromGeometry(
		m_vertices,
		m_vertexSize,
		m_indices,
		m_clusterLODBuilderSettings,
		grid,
		maxCubesPerCluster);
}

VoxelGroupPayload MeshIngest::BuildVoxelOnlyPayload(const ClusterLODVoxelGridOverride& grid) const {
	return BuildVoxelOnlyPayload(grid, nullptr);
}

VoxelGroupPayload MeshIngest::BuildVoxelOnlyPayload(
	const ClusterLODVoxelGridOverride& grid,
	const VoxelCoverageMaterialSampler* coverageMaterialSampler) const {
	ZoneScopedN("MeshIngestBuilder::BuildVoxelOnlyPayload");
	VoxelSourceTriangleBVH coverageSourceTriangles;
	{
		ZoneScopedN("MeshIngestBuilder::BuildVoxelOnlyPayload::BuildCoverageBVH");
		coverageSourceTriangles.Build(
			&m_vertices,
			m_vertexSize,
			&m_indices,
			nullptr,
			0u,
			nullptr,
			m_clusterLODBuilderSettings.doubleSidedVoxelSourceNormals);
	}

	VoxelizeTrianglesInput voxelInput{};
	voxelInput.vertices = &m_vertices;
	voxelInput.vertexStrideBytes = m_vertexSize;
	voxelInput.triangleIndices = &m_indices;
	voxelInput.doubleSidedTriangles = m_clusterLODBuilderSettings.doubleSidedVoxelSourceNormals;
	voxelInput.coverageSourceTriangles = coverageSourceTriangles.IsValid() ? &coverageSourceTriangles : nullptr;
	voxelInput.coverageMaterialSampler = coverageMaterialSampler;
	voxelInput.aabbMin = grid.aabbMin;
	voxelInput.aabbMax = grid.aabbMax;
	voxelInput.voxelWidth = grid.voxelWidth;
	voxelInput.resolution = grid.resolution;
	voxelInput.raysPerCell = m_clusterLODBuilderSettings.voxelRaysPerCell;
	voxelInput.emitSourcePayload = false;
	return VoxelizeTrianglesDetailed(voxelInput).renderPayload;
}

ClusterLODPrebuildArtifacts MeshIngest::BuildVoxelOnlyClusterLODArtifactsFromPayload(
	const VoxelGroupPayload& payload,
	const ClusterLODBuilderSettings& settings,
	uint32_t maxCubesPerCluster) {
	ZoneScopedN("MeshIngestBuilder::BuildVoxelOnlyClusterLODArtifactsFromPayload");
	return ::BuildVoxelOnlyClusterLODArtifactsFromPayload(payload, settings, maxCubesPerCluster);
}

} // namespace clod
