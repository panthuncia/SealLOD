#include <BasicRenderer/Assets/Import/ClusterLODMergedMesh.h>

#include <algorithm>
#include <format>
#include <vector>

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Assets/Geometry/VertexLayout.h>
#include <BasicRenderer/Scene/VertexFlags.h>
#include "Assets/Cache/Skeleton/SkeletonArtifactCache.h"

namespace
{
	constexpr unsigned int kMergedMeshVertexFlags = VertexFlags::VERTEX_NORMALS | VertexFlags::VERTEX_TEXCOORDS | VertexFlags::VERTEX_COLORS;
}

org::clod::ClusterLODMergePartInfo DescribeClusterLODMergePart(const Mesh& mesh)
{
	return org::clod::DescribeClusterLODMergePart(*mesh.GetCLodAsset(), mesh.HasBaseSkin());
}

org::clod::ClusterLODMergeCut ExtractClusterLODMergeCut(const Mesh& mesh, uint32_t branch, float maxError, const ClusterLODPartCutResolver& resolvePart)
{
	const auto& parts = mesh.GetPortalParts();
	const org::clod::ClusterLODPortalPartCut portalPart = [&](uint32_t portal, uint32_t partBranch, float partMaxError) -> std::shared_ptr<const org::clod::ClusterLODMergeCut> {
		const Mesh* part = portal < parts.size() ? parts[portal].get() : nullptr;
		if (!part) return nullptr;
		return resolvePart ? resolvePart(*part, partBranch, partMaxError)
						   : std::make_shared<const org::clod::ClusterLODMergeCut>(ExtractClusterLODMergeCut(*part, partBranch, partMaxError));
	};
	return org::clod::ExtractClusterLODMergeCut(*mesh.GetCLodAsset(), branch, maxError, portalPart);
}

org::clod::ClusterLODExternalPart DescribeClusterLODExternalPart(const Mesh& part)
{
	return org::clod::DescribeClusterLODExternalPart(*part.GetCLodAsset());
}

std::string ClusterLODExternalPartMismatch(const org::clod::ClusterLODExternalPart& expected, const Mesh& part)
{
	return org::clod::ClusterLODExternalPartMismatch(expected, *part.GetCLodAsset());
}

std::shared_ptr<Mesh> CreateClusterLODMergedMesh(org::clod::ClusterLODPrebuiltData prebuiltData, std::vector<std::shared_ptr<Material>> palette, std::string* outReason)
{
	const auto fail = [&](std::string reason) {
		if (outReason) *outReason = std::move(reason);
		return nullptr;
	};
	if (palette.empty() || palette.size() != (std::max)(prebuiltData.materialSlotCount, 1u)) {
		return fail(std::format("the palette has {} slots, the clusters {}", palette.size(), prebuiltData.materialSlotCount));
	}
	for (std::size_t slot = 0; slot < palette.size(); ++slot) {
		if (!palette[slot]) return fail(std::format("palette slot {} has no material", slot));
	}
	std::vector<MeshSkeletonSlot> skeletonSlots;
	for (const org::clod::ClusterLODSkeletonSlot& slot : prebuiltData.skeletonSlots) {
		std::string error;
		auto skeleton = SkeletonArtifactCache::ResolveSkeleton(slot.skeleton, &error);
		if (!skeleton) return fail(std::format("the skeleton artifact {} could not be resolved: {}", slot.skeleton.id.ToString(), error));
		skeletonSlots.push_back({ .skeleton = std::move(skeleton), .toRoot = slot.toRoot, .sphere = { slot.sphere } });
	}
	const unsigned int vertexFlags = kMergedMeshVertexFlags | (!skeletonSlots.empty() ? VertexFlags::VERTEX_SKINNED : 0u);
	MeshIngestBuilder builder(MeshVertexLayout::VertexSize(kMergedMeshVertexFlags), 0u, vertexFlags);
	auto mesh = builder.Build(palette.front(), std::move(prebuiltData));
	if (!mesh) return fail("the mesh could not be built from its cache");
	mesh->SetMaterialPalette(std::move(palette));
	mesh->SetSkeletonSlots(std::move(skeletonSlots));
	return mesh;
}

std::shared_ptr<Mesh> CreateClusterLODMergedMesh(
	org::clod::ClusterLODPrebuiltData prebuiltData,
	std::span<const std::shared_ptr<Mesh>> parts,
	std::string* outReason)
{
	std::vector<const org::clod::CLodMeshAsset*> assets;
	assets.reserve(parts.size());
	for (const auto& part : parts) assets.push_back(part ? part->GetCLodAsset().get() : nullptr);
	const auto hasMaterial = [&](std::size_t part) { return part < parts.size() && parts[part] && parts[part]->material != nullptr; };
	if (std::string reason = org::clod::ValidateClusterLODMergedMeshParts(prebuiltData, assets, hasMaterial); !reason.empty()) {
		if (outReason) *outReason = std::move(reason);
		return nullptr;
	}
	std::vector<std::shared_ptr<Material>> palette;
	palette.reserve(prebuiltData.paletteParts.size());
	for (const uint32_t part : prebuiltData.paletteParts) palette.push_back(parts[part]->material);
	auto mesh = CreateClusterLODMergedMesh(std::move(prebuiltData), std::move(palette), outReason);
	if (mesh) mesh->SetPortalParts(std::vector<std::shared_ptr<Mesh>>(parts.begin(), parts.end()));
	return mesh;
}
