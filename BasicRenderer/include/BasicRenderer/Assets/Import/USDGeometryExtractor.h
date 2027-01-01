#pragma once

#include <memory>
#include <optional>
#include <cstdint>
#include <string>
#include <vector>

#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/subset.h>
#include <pxr/usd/usdSkel/skinningQuery.h>
#include <pxr/usd/usdSkel/cache.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/gf/matrix4d.h>

#include <BasicRenderer/Assets/Import/MeshPreprocessData.h>
#include "BasicRenderer/Assets/MaterialDescription.h"


namespace USDGeometryExtractor {

struct AssemblyMeshInstance {
	pxr::UsdGeomMesh mesh;
	pxr::GfMatrix4d localToStage{ 1.0 };
	// Authored Nanite assembly joint for this PointInstancer element. Empty for
	// ordinary meshes and assets which do not provide assembly binding metadata.
	std::string assemblyBindJoint;
	// The path of the prim that places the mesh: its PointInstancer, else the mesh.
	std::string placedBy;
};

// Enumerate drawn (visible, of a drawn purpose) root meshes and expanded PointInstancer
// prototype meshes in one canonical order and transform space. Both offline and runtime assembly
// builders consume this to avoid drifting USD traversal/composition behavior.
std::vector<AssemblyMeshInstance> EnumerateAssemblyMeshInstances(
	const pxr::UsdStageRefPtr& stage,
	pxr::UsdTimeCode geomTimeCode);

// The place in parts of the name of a part's cache entry, added if it is new. The part has an entry (MeshPreprocessResult::HasPartEntry).
std::uint32_t AddAssemblyPart(std::vector<org::clod::ClusterLODExternalPart>& parts, const org::clod::ClusterLODPrebuiltData& part);

org::clod::ClusterLODAssemblyTransform AssemblyTransformFromUsdMatrix(
	const pxr::GfMatrix4d& matrix,
	double metersPerUnit);

struct BenchmarkStats {
	std::uint64_t submeshes = 0;
	std::uint64_t clodCacheHits = 0;
	std::uint64_t clodCacheMisses = 0;
	std::uint64_t loadGeomMs = 0;
	std::uint64_t clodBuildMs = 0;
	std::uint64_t clodSaveMs = 0;
	std::uint64_t clodReloadMs = 0;
};

struct ExtractOptions {
	std::optional<float> vertexAlphaCutoff;
	bool brniflyVertexAlpha = false;
	bool brniflyZBufferWrite = true;
	bool brniflyDecal = false;
	bool brniflyDynamicDecal = false;
	bool brniflyModelSpaceNormals = false;
	bool geometricDisplacementOptIn = false;
	ObjectSurfaceSamplingMode objectSurfaceSamplingMode = ObjectSurfaceSamplingMode::None;
	bool objectSurfaceUseTriplanarProjection = false;
	bool objectSurfaceUseTripleTapStochastic = false;
	std::string objectSurfaceSamplingConfigHash;
	bool skipCachedClusterLODMeshBuilds = false;
	// A part of an assembly: its cache entry is named by what it is built from (the extracted geometry and the builder's settings), so that
	// all scenes with the same part share one entry. The scene's path and the material are not in the name. Reads the geometry on a hit too.
	bool nameByContent = false;
	// Extract and name the part, but neither look its entry up nor build it: LoadOrBuildPart does, with the mesh's other materials.
	bool deferClusterLODBuild = false;
	bool importSkinningAsRigidBindPose = false;
	bool enableDoubleSidedNameHeuristic = true;
	// Extract the faces that no materialBind subset of the mesh holds; they keep the mesh's own material. Goes with no subsets.
	bool unassignedFacesOnly = false;
	// Of an alpha tested material: which texels are drawn (Assets/Import/AlphaCoverage.h). Voxels are made from those alone, and the
	// entry's name states them. Null: every texel is drawn.
	std::shared_ptr<const org::clod::VoxelCoverageMaterial> coverageMaterial;
};

void ResetBenchmarkStats();
BenchmarkStats GetBenchmarkStats();

// Extract geometry for a single mesh (or mesh+subset), populate
// MeshIngestBuilder, and build/load CLod cache.
MeshPreprocessResult ExtractSubMesh(
	const pxr::UsdGeomMesh& mesh,
	const std::optional<pxr::UsdGeomSubset>& subset,
	const pxr::UsdStageRefPtr& stage,
	pxr::UsdTimeCode geomTimeCode,
	double metersPerUnit,
	const std::vector<std::string>& requiredUvSetNames,
	const std::optional<pxr::UsdSkelSkinningQuery>& skinQ,
	const pxr::VtTokenArray& skelJointOrderRaw,
	const pxr::VtTokenArray& skelJointOrderMapped,
	bool doubleSidedVoxelSourceNormals = false,
	const std::string& sourceIdentifierOverride = {},
	std::uint32_t tessellationFactor = 1,
	const ExtractOptions& options = {});

MeshPreprocessResult ExtractSubMeshGroup(
	const pxr::UsdGeomMesh& mesh,
	const std::vector<pxr::UsdGeomSubset>& subsets,
	const pxr::UsdStageRefPtr& stage,
	pxr::UsdTimeCode geomTimeCode,
	double metersPerUnit,
	const std::vector<std::string>& requiredUvSetNames,
	const std::optional<pxr::UsdSkelSkinningQuery>& skinQ,
	const pxr::VtTokenArray& skelJointOrderRaw,
	const pxr::VtTokenArray& skelJointOrderMapped,
	bool doubleSidedVoxelSourceNormals = false,
	const std::string& sourceIdentifierOverride = {},
	std::uint32_t tessellationFactor = 1,
	const ExtractOptions& options = {});

// The cache entry of an assembly's part, loaded or built: one mesh's materials, each extracted with ExtractOptions::nameByContent and
// deferClusterLODBuild, become its material slots in the order given. A single one is an ordinary mesh. Nothing, and the reason, when it
// cannot be built or the materials are too much for one mesh. Throws std::bad_alloc when memory runs out.
std::optional<org::clod::ClusterLODPrebuiltData> LoadOrBuildPart(std::span<const MeshPreprocessResult* const> materials, std::string& outReason);

// Whether a mesh prim is drawn by its computed purpose: default and render are, proxies (stand-ins for viewports) and guides
// are not. A prim's purpose says nothing about its children, which may state their own.
bool IsDrawnPurpose(const pxr::UsdPrim& prim);

// Whether a mesh has points at the time. One without (an override of a missing reference, say) has nothing to draw.
bool HasReadablePoints(const pxr::UsdGeomMesh& mesh, pxr::UsdTimeCode geomTimeCode);

// Whether a mesh with materialBind subsets has drawn faces in none of them (ExtractOptions::unassignedFacesOnly).
bool HasUnassignedFaces(
	const pxr::UsdGeomMesh& mesh,
	const std::vector<pxr::UsdGeomSubset>& materialSubsets,
	pxr::UsdTimeCode geomTimeCode);

// The prim whose local-to-world transform places a mesh's extracted vertices: the skeleton of a skinned mesh, whose vertices are
// extracted in skeleton space (UsdSkel: geomBindTransform applied, the mesh's own transform ignored), else the mesh.
pxr::UsdPrim GetPlacementPrim(const pxr::UsdGeomMesh& mesh);

// Build a UsdSkelSkinningQuery for a mesh bound to a skeleton, its own or an inherited one, by joint influences.
std::optional<pxr::UsdSkelSkinningQuery> GetSkinningQuery(
	const pxr::UsdGeomMesh& mesh,
	const pxr::UsdSkelCache& skelCache);

// Results from ExtractAll (CLI stage-wide extraction).
struct StageExtractionResult {
	size_t meshesProcessed = 0;
	size_t submeshesProcessed = 0;
	size_t cachesBuilt = 0;
	std::vector<MeshPreprocessResult> submeshes;
};

// Open a USD stage and extract geometry + build CLod caches for every mesh.
StageExtractionResult ExtractAll(const std::string& filePath);
StageExtractionResult ExtractAllFromStage(
	const pxr::UsdStageRefPtr& stage,
	const std::string& sourceIdentifier = {},
	std::uint32_t tessellationFactor = 1,
	const ExtractOptions& options = {});

std::optional<org::clod::CLodCacheLoader::MeshCacheIdentity> BuildWholeAssetAssemblyIdentity(
	const pxr::UsdStageRefPtr& stage,
	const std::string& sourceIdentifier,
	pxr::UsdTimeCode geomTimeCode,
	const pxr::UsdGeomMesh& identityMesh);

} // namespace USDGeometryExtractor
