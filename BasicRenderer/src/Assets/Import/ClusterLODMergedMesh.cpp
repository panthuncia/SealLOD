#include <BasicRenderer/Assets/Import/ClusterLODMergedMesh.h>

#include <vector>

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Assets/Geometry/VertexLayout.h>
#include <BasicRenderer/Scene/VertexFlags.h>

namespace
{
	constexpr unsigned int kMergedMeshVertexFlags = VertexFlags::VERTEX_NORMALS | VertexFlags::VERTEX_TEXCOORDS | VertexFlags::VERTEX_COLORS;
}

ClusterLODMergePartGeometry ExtractClusterLODMergePartGeometry(const Mesh& mesh, const ClusterLODPartGeometryResolver& resolvePart)
{
	const auto& parts = mesh.GetPortalParts();
	const ClusterLODPortalPartGeometry portalPart = [&](uint32_t portal) -> std::shared_ptr<const ClusterLODMergePartGeometry> {
		const Mesh* part = portal < parts.size() ? parts[portal].get() : nullptr;
		if (!part) return nullptr;
		return resolvePart ? resolvePart(*part) : std::make_shared<const ClusterLODMergePartGeometry>(ExtractClusterLODMergePartGeometry(*part));
	};
	return ExtractClusterLODMergePartGeometry(*mesh.GetCLodAsset(), mesh.HasBaseSkin(), portalPart);
}

ClusterLODExternalPart DescribeClusterLODExternalPart(const Mesh& part)
{
	return DescribeClusterLODExternalPart(*part.GetCLodAsset());
}

std::string ClusterLODExternalPartMismatch(const ClusterLODExternalPart& expected, const Mesh& part)
{
	return ClusterLODExternalPartMismatch(expected, *part.GetCLodAsset());
}

std::shared_ptr<Mesh> CreateClusterLODMergedMesh(
	ClusterLODPrebuiltData prebuiltData,
	std::span<const std::shared_ptr<Mesh>> parts,
	std::string* outReason)
{
	std::vector<const clod::CLodMeshAsset*> assets;
	assets.reserve(parts.size());
	for (const auto& part : parts) assets.push_back(part ? part->GetCLodAsset().get() : nullptr);
	const auto hasMaterial = [&](std::size_t part) { return part < parts.size() && parts[part] && parts[part]->material != nullptr; };
	if (std::string reason = ValidateClusterLODMergedMeshParts(prebuiltData, assets, hasMaterial); !reason.empty()) {
		if (outReason) *outReason = std::move(reason);
		return nullptr;
	}
	std::vector<std::shared_ptr<Material>> palette;
	palette.reserve(prebuiltData.paletteParts.size());
	for (const uint32_t part : prebuiltData.paletteParts) palette.push_back(parts[part]->material);
	MeshIngestBuilder builder(MeshVertexLayout::VertexSize(kMergedMeshVertexFlags), 0u, kMergedMeshVertexFlags);
	auto mesh = builder.Build(palette.front(), std::move(prebuiltData));
	if (!mesh) {
		if (outReason) *outReason = "the mesh could not be built from its cache";
		return nullptr;
	}
	mesh->SetPortalParts(std::vector<std::shared_ptr<Mesh>>(parts.begin(), parts.end()));
	mesh->SetMaterialPalette(std::move(palette));
	return mesh;
}
