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

class Mesh;

// A part's geometry, from wherever the caller keeps it (null for none).
using ClusterLODPartGeometryResolver = std::function<std::shared_ptr<const org::clod::ClusterLODMergePartGeometry>(const Mesh&)>;

// CLod's ExtractClusterLODMergePartGeometry on the mesh's asset. A merged mesh's portal parts come from its portal parts
// (they must be set), through resolvePart when given, else extracted here.
[[nodiscard]] org::clod::ClusterLODMergePartGeometry ExtractClusterLODMergePartGeometry(const Mesh& mesh, const ClusterLODPartGeometryResolver& resolvePart = {});

[[nodiscard]] org::clod::ClusterLODExternalPart DescribeClusterLODExternalPart(const Mesh& part);

[[nodiscard]] std::string ClusterLODExternalPartMismatch(const org::clod::ClusterLODExternalPart& expected, const Mesh& part);

// The merged mesh from its cache data, opening `parts` (in externalParts order) and drawing with the palette their
// materials make. Null, with the reason, when the parts do not match the table.
[[nodiscard]] std::shared_ptr<Mesh> CreateClusterLODMergedMesh(
	org::clod::ClusterLODPrebuiltData prebuiltData,
	std::span<const std::shared_ptr<Mesh>> parts,
	std::string* outReason = nullptr);
