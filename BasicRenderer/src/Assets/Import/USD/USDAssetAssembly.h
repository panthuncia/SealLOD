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

	// How a mesh of the asset goes into the assemblies.
	struct AssetAssemblyMesh
	{
		bool skinned = false;
		std::uint64_t skinDomain = 0u; // AssetAssemblies::skeletons
	};

	// One mesh to draw, with all placements and material slots that can share a mesh. What cannot are blended and other materials: the
	// culling passes choose whole meshes for the one or the other.
	struct AssetAssemblyInfo
	{
		bool blended = false;
		UsdGeomMesh firstMesh;
		std::vector<std::uint32_t> palette; // by material slot: AssetAssemblies::materials
		// The first slot of a mesh, by the paths of its materials in this assembly, in their order.
		std::map<std::vector<std::string>, std::uint32_t> slotsByMaterials;
	};

	struct AssetAssemblies
	{
		std::vector<AssetAssemblyInfo> assemblies;
		std::vector<AssetAssemblyMaterial> materials;
		std::unordered_map<std::string, std::uint32_t> materialByPath;
		std::unordered_map<std::string, AssetAssemblyMesh> meshes; // by path; the others are left out
		std::unordered_map<std::uint64_t, std::shared_ptr<Skeleton>> skeletons;
	};

std::optional<org::clod::CLodCacheLoader::MeshCacheIdentity> BuildAssetAssemblyIdentity(
    const UsdStageRefPtr& stage, const std::string& sourceIdentifier,
    UsdTimeCode geomTimeCode, const AssetAssemblyInfo& assembly);
// The assembly's mesh with its skeleton, if it has one. Null when that is missing or the palette does not fit.
std::shared_ptr<Mesh> BuildMeshFromAssetAssemblyPrebuilt(
    std::optional<org::clod::ClusterLODPrebuiltData>&& prebuilt,
    std::vector<std::shared_ptr<Material>> palette);

// The asset's meshes and materials, sorted into as few assemblies as can draw them. None, and the reason, when a mesh cannot be in one.
AssetAssemblies DiscoverAssetAssemblies(
    const UsdStageRefPtr& stage, UsdSkelCache& skelCache, const StageImportContext& stageContext,
    UsdTimeCode geomTimeCode, const InMemoryStageOptions& stageOptions,
    const ImportSettings& importSettings, std::string* fallbackReason = nullptr);
bool TryLoadAssetAssemblyMeshes(
    const UsdStageRefPtr& stage, const std::string& sourceIdentifier, UsdTimeCode geomTimeCode,
    const AssetAssemblies& assemblies, std::vector<std::shared_ptr<Mesh>>& meshes);
bool BuildAssetAssemblyMeshesFromPreprocessedData(
    const UsdStageRefPtr& stage, const StageImportContext& stageContext,
    const std::string& sourceIdentifier, UsdTimeCode geomTimeCode,
    const AssetAssemblies& assemblies,
    std::vector<std::shared_ptr<Mesh>>& meshes, std::string* outFailureReason = nullptr);

}
