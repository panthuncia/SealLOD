#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <BasicRenderer/Assets/CLodCacheIdentity.h>
#include <BasicRenderer/Assets/CLodCacheStore.h>

#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdGeom/mesh.h>

#include <BasicRenderer/Assets/ClusterLODTypes.h>

namespace org::clod::CLodCacheLoader {

// A layer file as it was on disk. Its size and write time stand for its contents, which are never read for this.
struct SourceFile {
	std::string path;
	std::uint64_t size = 0;
	std::int64_t writeTime = 0;

	bool operator==(const SourceFile&) const = default;
};

// The files of the stage's layers and the others that a build read, sorted and once each. Layers in memory have none (a converted NIF: its host keys the source).
std::vector<SourceFile> StageSourceFiles(const pxr::UsdStageRefPtr& stage, std::span<const std::string> otherFiles = {});
// Whether each file still has the size and write time it was recorded with.
bool AreSourceFilesCurrent(std::span<const SourceFile> files);
// What the identity of a mesh made from the whole stage ends in, so that an edited layer gives another entry. Empty without files.
std::string StageRevisionSuffix(const pxr::UsdStageRefPtr& stage);

// The source identifier ends in the revision of the layer files that author the mesh, its subsets and its skeleton.
MeshCacheIdentity BuildIdentity(
	const pxr::UsdGeomMesh& mesh,
	const pxr::UsdStageRefPtr& stage,
	const std::string& subsetName,
	pxr::UsdTimeCode geomTimeCode = pxr::UsdTimeCode::Default());

MeshCacheIdentity BuildIdentity(
	const pxr::UsdGeomMesh& mesh,
	const pxr::UsdStageRefPtr& stage,
	const std::string& subsetName,
	pxr::UsdTimeCode geomTimeCode,
	const std::string& sourceIdentifierOverride);

}
