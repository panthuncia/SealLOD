#pragma once

#include "Assets/Import/USD/USDImportState.h"
#include <BasicRenderer/Assets/Import/CLodCacheLoader.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/usd/usdSkel/cache.h>
#include <map>

namespace USDLoader {
using namespace pxr;

	struct StageImportContext {
		double metersPerUnit = 1.0;
		GfRotation upRot;
		std::string directory;
		bool isUSDZ = false;
	};

	// A material of the asset, as its assemblies' palettes name it.
	struct AssetAssemblyMaterial
	{
		UsdShadeMaterial material;
		UsdGeomMesh firstMesh; // the first that draws with it
		std::string staticTextureOverrideSourceName;
		bool forceDoubleSided = false;
		std::shared_ptr<Material> resolved;
	};

	// How a mesh of the asset goes into the assembly.
	struct AssetAssemblyMesh
	{
		bool skinned = false;
		std::uint64_t skinDomain = 0u; // AssetAssembly::skeletons
	};

	// The one mesh that draws the asset, with all its placements and material slots. Its blended materials have slots like the others: the
	// culling passes give each cluster the route of its material (MaterialRoutes, MeshDrawWorkload.h).
	struct AssetAssembly
	{
		UsdGeomMesh firstMesh;
		std::vector<std::uint32_t> palette; // by material slot: an index into `materials`. Empty: there is no assembly
		// The first slot of a part, by the paths of its materials in their order.
		std::map<std::vector<std::string>, std::uint32_t> slotsByMaterials;
		std::vector<AssetAssemblyMaterial> materials;
		std::unordered_map<std::string, std::uint32_t> materialByPath;
		std::unordered_map<std::string, AssetAssemblyMesh> meshes; // by path; the others are left out
		std::unordered_map<std::uint64_t, std::shared_ptr<Skeleton>> skeletons;
		// What the materials let through, by material slot; empty when none does, or no part can have voxels. In the mesh's identity.
		std::vector<org::clod::VoxelCoverageMaterial> slotCoverage;
		std::vector<std::string> cutOutFiles; // the texture files that says so from

		bool Empty() const { return palette.empty(); }
	};

std::optional<org::clod::CLodCacheLoader::MeshCacheIdentity> BuildAssetAssemblyIdentity(
    const UsdStageRefPtr& stage, const std::string& sourceIdentifier,
    UsdTimeCode geomTimeCode, const AssetAssembly& assembly);
// The assembly's mesh with its skeleton, if it has one. Null when that is missing or the palette does not fit.
std::shared_ptr<Mesh> BuildMeshFromAssetAssemblyPrebuilt(
    std::optional<org::clod::ClusterLODPrebuiltData>&& prebuilt,
    std::vector<std::shared_ptr<Material>> palette);

// The asset's meshes and materials as one assembly. An empty one, and the reason, when a mesh cannot be in it.
AssetAssembly DiscoverAssetAssembly(
    const UsdStageRefPtr& stage, UsdSkelCache& skelCache, const StageImportContext& stageContext,
    UsdTimeCode geomTimeCode, const InMemoryStageOptions& stageOptions,
    const ImportSettings& importSettings, std::string* fallbackReason = nullptr);
std::shared_ptr<Mesh> TryLoadAssetAssemblyMesh(
    const UsdStageRefPtr& stage, const std::string& sourceIdentifier, UsdTimeCode geomTimeCode, const AssetAssembly& assembly);
std::shared_ptr<Mesh> BuildAssetAssemblyMeshFromPreprocessedData(
    const UsdStageRefPtr& stage, const StageImportContext& stageContext,
    const std::string& sourceIdentifier, UsdTimeCode geomTimeCode,
    const AssetAssembly& assembly, std::string* outFailureReason = nullptr);

}
