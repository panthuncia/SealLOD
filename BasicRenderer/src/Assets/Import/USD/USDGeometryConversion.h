#pragma once

#include "Assets/Import/USD/USDImportState.h"
#include <BasicRenderer/Assets/Import/CLodCacheLoader.h>
#include <pxr/usd/usdSkel/cache.h>

namespace USDLoader {

bool IsUnsupportedBrNiflySkinnedMesh(const pxr::UsdGeomMesh& mesh);
bool IsBrNiflyCollisionMesh(const pxr::UsdGeomMesh& mesh);
bool IsBrNiflyObjectRootPrim(const pxr::UsdPrim& prim);
bool IsBrNiflyLODRenderMesh(const pxr::UsdGeomMesh& mesh);
std::shared_ptr<Material> ResolveMaterialForMesh(
    const pxr::UsdShadeMaterial& material, const std::vector<MeshUvSetData>& uvSets,
    bool forceDoubleSided = false, const pxr::UsdPrim& meshPrim = pxr::UsdPrim(),
    const MeshPreprocessResult* preprocessResult = nullptr,
    std::string_view staticTextureOverrideSourceName = {});
USDGeometryExtractor::ExtractOptions BuildGeometryExtractOptions(
    const pxr::UsdGeomMesh& mesh, const pxr::UsdShadeMaterial& material,
    const InMemoryStageOptions& stageOptions);
// What the mesh's voxels leave out of the material's surface. Nothing for a surface that is not alpha tested, for one whose test cannot be
// followed on the CPU (logged once a material), and for one that does not read its texture at the mesh's coordinates. The material
// must have been processed (ProcessMaterial).
std::optional<br::import::CutOutTexture> FindCutOutTexture(
    const pxr::UsdGeomMesh& mesh, const pxr::UsdShadeMaterial& material,
    const USDGeometryExtractor::ExtractOptions& extractOptions, const ImportSettings& importSettings);
bool ShouldTemporarilyBlockBrniflyVertexAlphaOverlay(
    const USDGeometryExtractor::ExtractOptions& options);

void PreprocessAllMeshes(
    const pxr::UsdStageRefPtr& stage, double metersPerUnit, const std::string& directory,
    bool isUSDZ, const ImportSettings& importSettings, const InMemoryStageOptions& stageOptions,
    const std::string& sourceIdentifierOverride = {}, bool assemblyParts = false);
std::vector<std::shared_ptr<Mesh>> ProcessMesh(
    const pxr::UsdGeomMesh& mesh, const pxr::UsdStageRefPtr& stage, double metersPerUnit,
    pxr::GfRotation upRot, const std::string& directory, bool isUSDZ,
    const pxr::UsdSkelCache& skelCache, pxr::VtTokenArray& skelJointOrderRaw,
    pxr::VtTokenArray& skelJointOrderMapped);

}
