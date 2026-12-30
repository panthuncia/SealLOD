#pragma once

#include <BasicRenderer/Assets/USD/USDLoader.h>
#include <BasicRenderer/Assets/Import/USDGeometryExtractor.h>
#include <BasicRenderer/Assets/Import/MeshPreprocessData.h>
#include <BasicRenderer/Scene/Animation/Animation.h>
#include <BasicRenderer/Scene/Animation/DynamicWindMetadata.h>
#include <BasicRenderer/Assets/Texture.h>
#include <BasicRenderer/Assets/TexturePipeline.h>
#include <BasicRenderer/Assets/Material.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/subset.h>
#include <pxr/usd/usdSkel/skinningQuery.h>
#include <pxr/usd/usdShade/material.h>
#include <array>
#include <unordered_set>

namespace USDLoader {
    using namespace pxr;
    struct MaterialTemplateRecord {
        MaterialDescription desc;
        std::vector<std::string> referencedUvSetNames;
        // Whether the import loads textures: a mesh's own metadata can name more (ResolveMaterialForMesh).
        bool loadTextures = false;
        // A network or document source (OP9.6, USDMaterialNetwork.h; its textures loaded, its row set per mesh): the material's
        // program is built from it (Material::CreateFromGraphSource). Null for a description-path material.
        std::shared_ptr<const MaterialGraphSource> graphSource;
        // The geometric properties the network reads that are not texture coordinate sets (W93's USD half): the mesh's primvars
        // of those names are read as named streams, after the UV sets.
        std::vector<std::string> referencedStreamNames;
    };

	struct PreprocessedMeshSubset {
		UsdShadeMaterial material;
		std::string staticTextureOverrideSourceName;
		MeshPreprocessResult result;
		bool inferredDoubleSided = false;

		PreprocessedMeshSubset(UsdShadeMaterial m, MeshPreprocessResult&& r, bool inferred)
			: material(std::move(m)), result(std::move(r)), inferredDoubleSided(inferred) {}

		PreprocessedMeshSubset(UsdShadeMaterial m, MeshPreprocessResult&& r, bool inferred, std::string sourceName)
			: material(std::move(m))
			, staticTextureOverrideSourceName(std::move(sourceName))
			, result(std::move(r))
			, inferredDoubleSided(inferred) {}

	};

	struct PreprocessedMeshRecord {
		bool authoredDoubleSided = false;
		std::vector<PreprocessedMeshSubset> subsets;
	};

	// The texture an alpha tested material tests, and how it reads it (Assets/Import/AlphaCoverage.h).
	struct CutOutTexture {
		std::shared_ptr<const br::textures::TextureSource> texture;
		std::uint8_t reference = 0;
		std::uint8_t textureClampMode = 3;
		std::array<float, 2> uvScale{ 1.0f, 1.0f };
		std::array<float, 2> uvOffset{ 0.0f, 0.0f };
	};

	struct MeshPreprocessWorkItem {
		std::string meshPath;
		UsdGeomMesh mesh;
		std::vector<UsdGeomSubset> subsets;
		UsdShadeMaterial material;
		std::vector<std::string> requiredUvSetNames;
		std::optional<UsdSkelSkinningQuery> skinQ;
		VtTokenArray skelJointOrderRaw;
		VtTokenArray skelJointOrderMapped;
		USDGeometryExtractor::ExtractOptions extractOptions;
		std::optional<CutOutTexture> cutOut;
		bool authoredDoubleSided = false;
		bool inferredDoubleSided = false;
	};

	struct ObjectReyesAtlasBakedSubsetResult {
		std::size_t sourceWorkIndex = 0;
		MeshPreprocessResult result;
	};

	struct PayloadSkeletonBuildMetadata
	{
		std::string skeletonPath;
		std::vector<std::string> boneNames;
		std::vector<int32_t> parentIndices;
		std::vector<GfMatrix4d> bindXforms;
		std::vector<uint32_t> windSimulationGroupIndices;
		std::string windProfileIdentity;
		DynamicWindMetadata dynamicWindMetadata;
		double metersPerUnit = 1.0;
	};

	struct AssemblySkeletonTopologyHints
	{
		bool scanned = false;
		std::size_t naniteBindJointPairCount = 0u;
		std::unordered_set<std::string> naniteBindEdgeKeys;
	};

	struct LoadingCaches {
		std::unordered_map<std::string, MaterialTemplateRecord> materialTemplateCache;
        std::unordered_map<std::string, std::shared_ptr<Material>> resolvedMaterialCache;
		std::unordered_map<std::string, std::vector<std::shared_ptr<Mesh>>> meshCache;
		std::unordered_map<std::string, PreprocessedMeshRecord> preprocessedMeshCache;
		std::unordered_map<std::string, std::string> skippedPreprocessedMeshReasons;
		std::unordered_map<std::string, std::shared_ptr<TextureAsset>> textureCache;
		std::unordered_set<std::string> unresolvedTextureCache;
		std::vector<std::string> textureSearchRoots;
		std::function<std::optional<std::string>(std::string_view)> resolveResourcePath;
		//std::unordered_map<std::string, std::shared_ptr<UsdSkelSkeleton>> unprocessedSkeletons;
		std::unordered_map<std::string, std::shared_ptr<Skeleton>> skeletonMap;
		std::unordered_map<const Skeleton*, PayloadSkeletonBuildMetadata> payloadSkeletonMetadata;
		std::unordered_map<std::string, AssemblySkeletonTopologyHints> assemblySkeletonTopologyHintsByStage;

		void Clear() {
			materialTemplateCache.clear();
			resolvedMaterialCache.clear();
			meshCache.clear();
			preprocessedMeshCache.clear();
			skippedPreprocessedMeshReasons.clear();
			textureCache.clear();
			unresolvedTextureCache.clear();
			textureSearchRoots.clear();
			resolveResourcePath = {};
			skeletonMap.clear();
			payloadSkeletonMetadata.clear();
			assemblySkeletonTopologyHintsByStage.clear();
		}
	};

    extern thread_local LoadingCaches loadingCache;
}
