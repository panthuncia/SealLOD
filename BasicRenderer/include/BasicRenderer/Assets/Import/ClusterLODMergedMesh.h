#pragma once

// Merged meshes (docs/merge_hierarchies.md in SARP) on BasicRenderer's meshes. The merge itself is CLod's
// (ORGClusterLOD/ClusterLODMergedMesh.h, ORGClusterLOD/ClusterLODMergeHierarchy.h); these overloads read a Mesh's CLod asset, resolve its portal
// parts from Mesh::GetPortalParts, and build the merged Mesh with its parts' materials.

#include <functional>
#include <memory>
#include <span>
#include <string>

#include <BasicRenderer/Assets/ClusterLODTypes.h>
#include <ORGClusterLOD/ClusterLODMergedMesh.h>

class Material;
class Mesh;
class Skeleton;

// A cut of a part (its CLOD_BRANCH_* branch and largest error), from wherever the caller keeps it (null for none).
using ClusterLODPartCutResolver = std::function<std::shared_ptr<const org::clod::ClusterLODMergeCut>(const Mesh& part, uint32_t branch, float maxError)>;

[[nodiscard]] org::clod::ClusterLODMergePartInfo DescribeClusterLODMergePart(const Mesh& mesh);

// CLod's ExtractClusterLODMergeCut on the mesh's asset. The cuts of what a merged mesh's portals open come from its portal parts
// (they must be set), through resolvePart when given, else extracted here.
[[nodiscard]] org::clod::ClusterLODMergeCut ExtractClusterLODMergeCut(const Mesh& mesh, uint32_t branch, float maxError, const ClusterLODPartCutResolver& resolvePart = {});

[[nodiscard]] org::clod::ClusterLODExternalPart DescribeClusterLODExternalPart(const Mesh& part);

[[nodiscard]] std::string ClusterLODExternalPartMismatch(const org::clod::ClusterLODExternalPart& expected, const Mesh& part);

// The merged mesh from its cache data, drawing with `palette`: the material of each of its paletteParts. CLod loads the parts that its
// portals open by their names in the cache. `baseSkin` poses the placements that have bones. Null, with the reason, when the palette does not fit.
[[nodiscard]] std::shared_ptr<Mesh> CreateClusterLODMergedMesh(
	org::clod::ClusterLODPrebuiltData prebuiltData,
	std::vector<std::shared_ptr<Material>> palette,
	std::string* outReason = nullptr,
	std::shared_ptr<Skeleton> baseSkin = nullptr);

// The same with the parts' meshes, for a tool that also reads their geometry (ExtractClusterLODMergeCut): `parts` in externalParts order,
// which must match the table; their materials make the palette.
[[nodiscard]] std::shared_ptr<Mesh> CreateClusterLODMergedMesh(
	org::clod::ClusterLODPrebuiltData prebuiltData,
	std::span<const std::shared_ptr<Mesh>> parts,
	std::string* outReason = nullptr);
