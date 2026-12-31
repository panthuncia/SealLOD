#include <spdlog/spdlog.h>
#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <filesystem>
#include <functional>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>
#include <cstring>
#include <cctype>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>
#include <cmath>
#include <chrono>
#include <queue>
#include <set>
#include <limits>

#include <nlohmann/json.hpp>
#include <tracy/Tracy.hpp>

#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/ar/defaultResolver.h>
#include <pxr/usd/ar/resolverContextBinder.h>
#include <pxr/usd/ar/packageUtils.h>
//#include <pxr/usd/ar/packageResolver.h>

#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/primFlags.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdShade/connectableAPI.h>
#include <pxr/usd/usdShade/tokens.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/utils.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/gprim.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/primvar.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/xformCache.h>
#include <pxr/usd/usdSkel/skeleton.h>
#include <pxr/usd/usdSkel/animation.h>
#include <pxr/usd/usdSkel/bindingAPI.h>
#include <pxr/usd/usdSkel/skeletonQuery.h>
#include <pxr/usd/usdSkel/cache.h>
#include <pxr/usd/usdSkel/root.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/transform.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/plug/registry.h>


#include "BasicRenderer/Assets/Material.h"
#include "Utilities/Utilities.h"
#include <BasicRenderer/Assets/MaterialFlags.h>
#include <BasicRenderer/Pipeline/PSOFlags.h>
#include "BasicRenderer/Assets/Texture.h"
#include "Resources/Sampler.h"
#include "BasicRenderer/Assets/Import/Filetypes.h"
#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include <BasicRenderer/Assets/Import/ClusterLODMergedMesh.h>
#include "BasicRenderer/Scene/Animation/Skeleton.h"
#include "Assets/Cache/Skeleton/SkeletonArtifactCache.h"
#include "BasicRenderer/Scene/Components.h"
#include "Runtime/Settings/SettingsManager.h"
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include "Assets/Textures/Processing/TextureProcessingManager.h"

#include "BasicRenderer/Assets/USD/USDLoader.h"
#include "Assets/Import/USD/USDImportState.h"
#include "Assets/Import/USD/USDMaterialConversion.h"
#include "Assets/Import/USD/USDSkeletonConversion.h"
#include "Assets/Import/USD/USDGeometryConversion.h"
#include "Assets/Import/USD/USDStageHelpers.h"
#include <BasicRenderer/Assets/Import/USDMaterialCache.h>
#include <BasicRenderer/Assets/Import/CLodCacheLoader.h>
#include "Assets/GeometryProcessing/Reyes/ObjectReyesAtlasBaker.h"
#include <BasicRenderer/Assets/Import/USDGeometryExtractor.h>
#include <BasicRenderer/Assets/DefaultCLodSettings.h>
#include "BasicRenderer/Assets/Geometry/VertexLayout.h"
#include "BasicRenderer/Assets/Geometry/VertexLayout.h"

#include "Assets/Import/USD/USDAssetAssembly.h"
#include "Assets/Import/USD/USDGeometryConversion.h"
#include "Assets/Import/USD/USDSkeletonConversion.h"
#include "Assets/Import/USD/USDStageHelpers.h"

namespace USDLoader {
	using namespace pxr;
	using json = nlohmann::json;

	static void StoreMatrix4x4(DirectX::XMFLOAT4X4& out, DirectX::XMMATRIX matrix)
	{
		DirectX::XMStoreFloat4x4(&out, matrix);
	}

	static Components::Transform ComponentsTransformFromDirectXMatrix(DirectX::XMMATRIX matrix)
	{
		DirectX::XMVECTOR scale = DirectX::XMVectorSet(1.0f, 1.0f, 1.0f, 0.0f);
		DirectX::XMVECTOR rotation = DirectX::XMQuaternionIdentity();
		DirectX::XMVECTOR translation = DirectX::XMVectorZero();
		if (!DirectX::XMMatrixDecompose(&scale, &rotation, &translation, matrix)) {
			scale = DirectX::XMVectorSet(1.0f, 1.0f, 1.0f, 0.0f);
			rotation = DirectX::XMQuaternionIdentity();
			translation = DirectX::XMVectorZero();
		}
		return Components::Transform(
			Components::Position(translation),
			Components::Rotation(rotation),
			Components::Scale(scale));
	}

	static DirectX::XMFLOAT3 ExtractDirectXMatrixTranslation(DirectX::XMMATRIX matrix)
	{
		DirectX::XMFLOAT3 translation{};
		DirectX::XMStoreFloat3(
			&translation,
			DirectX::XMVector3TransformCoord(DirectX::XMVectorZero(), matrix));
		return translation;
	}

	static float Distance(const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b)
	{
		const float x = a.x - b.x;
		const float y = a.y - b.y;
		const float z = a.z - b.z;
		return std::sqrt(x * x + y * y + z * z);
	}

	static void LogAssemblySkeletonTopologyDiagnostics(
		const ClusterLODAssemblySkeletonData& data,
		std::string_view context)
	{
		if (data.Empty()) {
			return;
		}

		const size_t jointCount = data.jointNames.size();
		std::vector<DirectX::XMFLOAT3> bindPositions;
		bindPositions.reserve(jointCount);
		for (size_t jointIndex = 0; jointIndex < jointCount; ++jointIndex) {
			if (jointIndex < data.bindGlobalMatrices.size()) {
				bindPositions.push_back(ExtractDirectXMatrixTranslation(DirectX::XMLoadFloat4x4(&data.bindGlobalMatrices[jointIndex])));
			}
			else if (jointIndex < data.restLocalMatrices.size()) {
				bindPositions.push_back(ExtractDirectXMatrixTranslation(DirectX::XMLoadFloat4x4(&data.restLocalMatrices[jointIndex])));
			}
			else {
				bindPositions.push_back(DirectX::XMFLOAT3{ 0.0f, 0.0f, 0.0f });
			}
		}

		struct ParentEdgeDiagnostic
		{
			size_t child = 0;
			size_t parent = 0;
			float distance = 0.0f;
		};

		auto leafName = [](const std::string& name) {
			const std::string_view view(name);
			const size_t slash = view.find_last_of('/');
			return slash == std::string_view::npos ? view : view.substr(slash + 1u);
		};
		auto skeletonInstancePrefix = [](const std::string& name) {
			const std::string_view view(name);
			const size_t bracket = view.find(']');
			return bracket == std::string_view::npos ? view : view.substr(0u, bracket + 1u);
		};

		size_t rootCount = 0;
		size_t parentLineCount = 0;
		size_t invalidParentCount = 0;
		size_t edgesToJointZero = 0;
		size_t longEdgesFromRootRegionCount = 0;
		size_t crossSkeletonInstanceEdgeCount = 0;
		size_t longCrossSkeletonInstanceEdgeCount = 0;
		std::vector<ParentEdgeDiagnostic> longEdges;
		std::vector<ParentEdgeDiagnostic> jointZeroEdges;
		std::vector<ParentEdgeDiagnostic> longEdgesFromRootRegion;
		std::vector<ParentEdgeDiagnostic> longCrossSkeletonInstanceEdges;
		const DirectX::XMFLOAT3 assemblyRootPosition = bindPositions.empty()
			? DirectX::XMFLOAT3{ 0.0f, 0.0f, 0.0f }
			: bindPositions[0];
		constexpr float kRootRegionRadius = 2.0f;
		constexpr float kLongRootEdgeDistance = 4.0f;
		for (size_t jointIndex = 0; jointIndex < jointCount; ++jointIndex) {
			const int32_t parent = jointIndex < data.parentIndices.size()
				? data.parentIndices[jointIndex]
				: -1;
			if (parent < 0) {
				++rootCount;
				continue;
			}
			if (static_cast<size_t>(parent) >= jointCount) {
				++invalidParentCount;
				continue;
			}

			++parentLineCount;
			const float distance = Distance(bindPositions[jointIndex], bindPositions[static_cast<size_t>(parent)]);
			longEdges.push_back(ParentEdgeDiagnostic{
				.child = jointIndex,
				.parent = static_cast<size_t>(parent),
				.distance = distance,
			});
			if (parent == 0 && jointIndex != 0u) {
				++edgesToJointZero;
				jointZeroEdges.push_back(ParentEdgeDiagnostic{
					.child = jointIndex,
					.parent = 0u,
					.distance = distance,
				});
			}
			const float parentDistanceToRoot = Distance(bindPositions[static_cast<size_t>(parent)], assemblyRootPosition);
			if (parentDistanceToRoot <= kRootRegionRadius && distance >= kLongRootEdgeDistance) {
				++longEdgesFromRootRegionCount;
				longEdgesFromRootRegion.push_back(ParentEdgeDiagnostic{
					.child = jointIndex,
					.parent = static_cast<size_t>(parent),
					.distance = distance,
				});
			}
			if (skeletonInstancePrefix(data.jointNames[jointIndex]) !=
				skeletonInstancePrefix(data.jointNames[static_cast<size_t>(parent)])) {
				++crossSkeletonInstanceEdgeCount;
				if (distance >= kLongRootEdgeDistance) {
					++longCrossSkeletonInstanceEdgeCount;
					longCrossSkeletonInstanceEdges.push_back(ParentEdgeDiagnostic{
						.child = jointIndex,
						.parent = static_cast<size_t>(parent),
						.distance = distance,
					});
				}
			}
		}

		std::sort(longEdges.begin(), longEdges.end(), [](const auto& lhs, const auto& rhs) {
			return lhs.distance > rhs.distance;
		});
		std::sort(jointZeroEdges.begin(), jointZeroEdges.end(), [](const auto& lhs, const auto& rhs) {
			return lhs.distance > rhs.distance;
		});
		std::sort(longEdgesFromRootRegion.begin(), longEdgesFromRootRegion.end(), [](const auto& lhs, const auto& rhs) {
			return lhs.distance > rhs.distance;
		});
		std::sort(longCrossSkeletonInstanceEdges.begin(), longCrossSkeletonInstanceEdges.end(), [](const auto& lhs, const auto& rhs) {
			return lhs.distance > rhs.distance;
		});

		spdlog::info(
			"USD CLod assembly skeleton topology [{}]: joints={} roots={} parentLines={} edgesToJoint0={} longRootRegionEdges={} crossInstanceEdges={} longCrossInstanceEdges={} invalidParents={} rootParentGlobalLinesExpected=0",
			context,
			jointCount,
			rootCount,
			parentLineCount,
			edgesToJointZero,
			longEdgesFromRootRegionCount,
			crossSkeletonInstanceEdgeCount,
			longCrossSkeletonInstanceEdgeCount,
			invalidParentCount);

		const size_t jointZeroDetailCount = (std::min<size_t>)(jointZeroEdges.size(), 16u);
		for (size_t i = 0; i < jointZeroDetailCount; ++i) {
			const ParentEdgeDiagnostic& edge = jointZeroEdges[i];
			spdlog::info(
				"  assembly skeleton edge-to-joint0 [{}]: child={} '{}' parent=0 '{}' distance={:.4f}",
				context,
				edge.child,
				leafName(data.jointNames[edge.child]),
				leafName(data.jointNames[0]),
				edge.distance);
		}
		if (jointZeroEdges.size() > jointZeroDetailCount) {
			spdlog::info(
				"  assembly skeleton edge-to-joint0 [{}]: {} additional edges omitted",
				context,
				jointZeroEdges.size() - jointZeroDetailCount);
		}

		const size_t longEdgeDetailCount = (std::min<size_t>)(longEdges.size(), 12u);
		for (size_t i = 0; i < longEdgeDetailCount; ++i) {
			const ParentEdgeDiagnostic& edge = longEdges[i];
			spdlog::info(
				"  assembly skeleton longest edge [{}]: child={} '{}' parent={} '{}' distance={:.4f}",
				context,
				edge.child,
				leafName(data.jointNames[edge.child]),
				edge.parent,
				leafName(data.jointNames[edge.parent]),
				edge.distance);
		}

		const size_t rootRegionDetailCount = (std::min<size_t>)(longEdgesFromRootRegion.size(), 24u);
		for (size_t i = 0; i < rootRegionDetailCount; ++i) {
			const ParentEdgeDiagnostic& edge = longEdgesFromRootRegion[i];
			spdlog::info(
				"  assembly skeleton long edge from root-region [{}]: child={} '{}' parent={} '{}' distance={:.4f}",
				context,
				edge.child,
				leafName(data.jointNames[edge.child]),
				edge.parent,
				leafName(data.jointNames[edge.parent]),
				edge.distance);
		}
		if (longEdgesFromRootRegion.size() > rootRegionDetailCount) {
			spdlog::info(
				"  assembly skeleton long edge from root-region [{}]: {} additional edges omitted",
				context,
				longEdgesFromRootRegion.size() - rootRegionDetailCount);
		}

		const size_t crossInstanceDetailCount = (std::min<size_t>)(longCrossSkeletonInstanceEdges.size(), 24u);
		for (size_t i = 0; i < crossInstanceDetailCount; ++i) {
			const ParentEdgeDiagnostic& edge = longCrossSkeletonInstanceEdges[i];
			spdlog::info(
				"  assembly skeleton long cross-instance edge [{}]: child={} '{}' parent={} '{}' distance={:.4f}",
				context,
				edge.child,
				leafName(data.jointNames[edge.child]),
				edge.parent,
				leafName(data.jointNames[edge.parent]),
				edge.distance);
		}
		if (longCrossSkeletonInstanceEdges.size() > crossInstanceDetailCount) {
			spdlog::info(
				"  assembly skeleton long cross-instance edge [{}]: {} additional edges omitted",
				context,
				longCrossSkeletonInstanceEdges.size() - crossInstanceDetailCount);
		}
	}

	static std::uint64_t StableHashString64(const std::string& value)
	{
		std::uint64_t hash = 1469598103934665603ull;
		for (const unsigned char c : value) {
			hash ^= static_cast<std::uint64_t>(c);
			hash *= 1099511628211ull;
		}
		return hash;
	}

	static void StableHashCombine64(std::uint64_t& seed, std::uint64_t value)
	{
		seed ^= value + 0x9E3779B97F4A7C15ull + (seed << 6u) + (seed >> 2u);
	}

	static std::uint64_t StableHashDouble64(double value)
	{
		std::uint64_t bits = 0u;
		static_assert(sizeof(bits) == sizeof(value));
		std::memcpy(&bits, &value, sizeof(bits));
		return bits;
	}

	static void StableHashMatrix64(std::uint64_t& seed, const GfMatrix4d& matrix)
	{
		for (int row = 0; row < 4; ++row) {
			for (int column = 0; column < 4; ++column) {
				StableHashCombine64(seed, StableHashDouble64(matrix[row][column]));
			}
		}
	}

	static std::string AssetAssemblyMaterialDomainPath(const UsdShadeMaterial& material)
	{
		return material ? material.GetPrim().GetPath().GetString() : std::string("<unbound>");
	}

	static bool AssetAssemblyMaterialIsBlended(const AssetAssembly& assembly, const std::string& path)
	{
		return assembly.materials[assembly.materialByPath.at(path)].resolved->Technique().alphaBlend;
	}

	// Of a mesh's materials, the blended or the other ones, in their order. A mesh gives a part for each kind, so neither's triangles are
	// simplified by what the other's allow.
	static std::vector<std::string> AssetAssemblyMaterialPaths(const AssetAssembly& assembly, const std::vector<std::string>& paths, bool blended)
	{
		std::vector<std::string> drawn;
		std::ranges::copy_if(paths, std::back_inserter(drawn), [&](const std::string& path) { return AssetAssemblyMaterialIsBlended(assembly, path) == blended; });
		return drawn;
	}

	static std::vector<org::clod::ClusterLODMergeJoint> AssemblyMergeJoints(const ClusterLODAssemblySkeletonData& skeleton)
	{
		std::vector<org::clod::ClusterLODMergeJoint> joints(skeleton.jointNames.size());
		for (std::size_t j = 0; j < joints.size(); ++j) {
			const DirectX::XMFLOAT4X4& bind = skeleton.bindGlobalMatrices[j];
			if (skeleton.parentIndices[j] >= 0) joints[j].parent = static_cast<std::uint32_t>(skeleton.parentIndices[j]);
			joints[j].pivot = { bind._41, bind._42, bind._43 };
		}
		return joints;
	}

	static bool MeshHasUsdSkinningPrimvars(const UsdGeomMesh& mesh)
	{
		if (!mesh) {
			return false;
		}

		UsdSkelBindingAPI bindAPI(mesh.GetPrim());
		return bindAPI.GetJointIndicesPrimvar() || bindAPI.GetJointWeightsPrimvar();
	}

	static std::uint64_t ComputeUsdSkeletonDomainHash(
		const UsdSkelSkeleton& skel,
		const VtTokenArray& jointOrder,
		const UsdSkelSkeletonQuery& skelQuery)
	{
		std::uint64_t hash = StableHashString64(skel.GetPrim().GetPath().GetString());
		const auto& topology = skelQuery.GetTopology();

		VtArray<GfMatrix4d> bindTransforms;
		skel.GetBindTransformsAttr().Get(&bindTransforms);

		StableHashCombine64(hash, static_cast<std::uint64_t>(jointOrder.size()));
		for (size_t jointIndex = 0; jointIndex < jointOrder.size(); ++jointIndex) {
			StableHashCombine64(hash, StableHashString64(jointOrder[jointIndex].GetString()));
			StableHashCombine64(hash, static_cast<std::uint64_t>(static_cast<std::int64_t>(topology.GetParent(jointIndex))));
			if (jointIndex < bindTransforms.size()) {
				StableHashMatrix64(hash, bindTransforms[jointIndex]);
			}
			else {
				StableHashMatrix64(hash, GfMatrix4d(1.0));
			}
		}

		return hash;
	}

	static bool AssetPathHasAnyPrefix(const SdfPath& path, const std::vector<SdfPath>& prefixes)
	{
		for (const SdfPath& prefix : prefixes) {
			if (path.HasPrefix(prefix)) {
				return true;
			}
		}
		return false;
	}

	std::optional<org::clod::CLodCacheLoader::MeshCacheIdentity> BuildAssetAssemblyIdentity(
		const UsdStageRefPtr& stage,
		const std::string& sourceIdentifier,
		UsdTimeCode geomTimeCode,
		const AssetAssembly& assembly)
	{
		if (!stage) {
			return std::nullopt;
		}
		return USDGeometryExtractor::BuildWholeAssetAssemblyIdentity(stage, sourceIdentifier, geomTimeCode, assembly.firstMesh);
	}

	// Nothing, without a reason, for a mesh that no assembly draws; with one, when it keeps the asset from having any.
	static std::optional<AssetAssemblyMesh> ClassifyAssetAssemblyMesh(
		const UsdGeomMesh& mesh,
		UsdSkelCache& skelCache,
		const UsdStageRefPtr& stage,
		double metersPerUnit,
		std::unordered_map<std::uint64_t, std::shared_ptr<Skeleton>>& skeletons,
		std::string* fallbackReason)
	{
		if (!mesh || IsBrNiflyCollisionMesh(mesh) || IsBrNiflyLODRenderMesh(mesh)) {
			return std::nullopt;
		}
		if (fallbackReason) {
			fallbackReason->clear();
		}

		AssetAssemblyMesh kind;

		auto skinningQuery = USDGeometryExtractor::GetSkinningQuery(mesh, skelCache);
		if (!skinningQuery) {
			if (MeshHasUsdSkinningPrimvars(mesh)) {
				if (fallbackReason) {
					*fallbackReason = "skinned USD mesh '" + mesh.GetPrim().GetPath().GetString() +
						"' has joint primvars but no inherited UsdSkel skeleton";
				}
				return std::nullopt;
			}
			return kind;
		}

		UsdSkelBindingAPI bindingAPI(mesh.GetPrim());
		UsdSkelSkeleton skel = bindingAPI.GetInheritedSkeleton();
		if (!skel) {
			if (fallbackReason) {
				*fallbackReason = "skinned USD mesh '" + mesh.GetPrim().GetPath().GetString() +
					"' produced a skinning query but no inherited UsdSkel skeleton";
			}
			return std::nullopt;
		}

		if (const UsdSkelRoot skelRoot = UsdSkelRoot::Find(skel.GetPrim()))
			skelCache.Populate(skelRoot, UsdTraverseInstanceProxies());
		UsdSkelSkeletonQuery skelQuery = skelCache.GetSkelQuery(skel);
		if (!skelQuery) {
			if (fallbackReason) {
				*fallbackReason = "UsdSkel skeleton query could not be built for '" +
					skel.GetPrim().GetPath().GetString() + "'";
			}
			return std::nullopt;
		}

		const VtTokenArray jointOrder = skelQuery.GetJointOrder();
		kind.skinned = true;
		kind.skinDomain = ComputeUsdSkeletonDomainHash(skel, jointOrder, skelQuery);

		if (!skeletons.contains(kind.skinDomain)) {
			auto skeleton = BuildPayloadSkeleton(skel, jointOrder, skelQuery, metersPerUnit, true, stage);
			if (!skeleton) {
				if (fallbackReason) {
					*fallbackReason = "failed to build base skeleton for '" +
						skel.GetPrim().GetPath().GetString() + "'";
				}
				return std::nullopt;
			}
			skeletons.emplace(kind.skinDomain, std::move(skeleton));
		}

		return kind;
	}

	AssetAssembly DiscoverAssetAssembly(
		const UsdStageRefPtr& stage,
		UsdSkelCache& skelCache,
		const StageImportContext& stageContext,
		UsdTimeCode geomTimeCode,
		const InMemoryStageOptions& stageOptions,
		const ImportSettings& importSettings,
		std::string* fallbackReason)
	{
		ZoneScopedN("USDLoader::AssetAssembly::Discover");
		AssetAssembly result;
		struct MeshMaterials
		{
			UsdGeomMesh mesh;
			std::vector<std::string> paths; // in the order of the mesh's subsets
		};
		std::vector<MeshMaterials> meshes;
		std::unordered_set<std::string> visited;
		for (const USDGeometryExtractor::AssemblyMeshInstance& meshInstance : USDGeometryExtractor::EnumerateAssemblyMeshInstances(stage, geomTimeCode)) {
			const UsdGeomMesh& mesh = meshInstance.mesh;
			if (!mesh || !visited.insert(mesh.GetPrim().GetPath().GetString()).second) continue;
			std::string reason;
			const auto kind = ClassifyAssetAssemblyMesh(mesh, skelCache, stage, stageContext.metersPerUnit, result.skeletons, &reason);
			if (!kind) {
				if (reason.empty()) continue;
				if (fallbackReason) *fallbackReason = reason;
				return AssetAssembly();
			}
			bool authoredDoubleSided = false;
			if (UsdGeomGprim gprim(mesh.GetPrim()); gprim) gprim.GetDoubleSidedAttr().Get(&authoredDoubleSided, geomTimeCode);

			MeshMaterials entry{ .mesh = mesh };
			const auto addMaterial = [&](const UsdShadeMaterial& material, const std::optional<UsdGeomSubset>& subset) {
				if (ShouldTemporarilyBlockBrniflyVertexAlphaOverlay(BuildGeometryExtractOptions(mesh, material, stageOptions))) {
					spdlog::debug("USD whole-asset CLod discovery omitting temporary BRNifly overlay '{}'.", mesh.GetPrim().GetPath().GetString());
					return;
				}
				const std::string path = AssetAssemblyMaterialDomainPath(material);
				const auto [found, added] = result.materialByPath.try_emplace(path, static_cast<std::uint32_t>(result.materials.size()));
				if (added) result.materials.push_back({ .material = material, .firstMesh = mesh, .staticTextureOverrideSourceName = mesh.GetPrim().GetName().GetString() });
				AssetAssemblyMaterial& shared = result.materials[found->second];
				shared.forceDoubleSided = shared.forceDoubleSided || authoredDoubleSided || ShouldForceDoubleSidedByName(material, subset, importSettings);
				entry.paths.push_back(path);
			};
			UsdShadeMaterialBindingAPI bindAPI(mesh);
			const auto subsets = bindAPI.GetMaterialBindSubsets();
			for (const UsdGeomSubset& subset : subsets) addMaterial(UsdShadeMaterialBindingAPI(subset).ComputeBoundMaterial(), subset);
			// Faces in no subset keep the mesh's own material.
			if (subsets.empty() || USDGeometryExtractor::HasUnassignedFaces(mesh, subsets, geomTimeCode)) addMaterial(bindAPI.ComputeBoundMaterial(), std::nullopt);
			if (entry.paths.empty()) continue;
			result.meshes.emplace(mesh.GetPrim().GetPath().GetString(), *kind);
			meshes.push_back(std::move(entry));
		}

		for (AssetAssemblyMaterial& material : result.materials) {
			if (material.material) {
				ProcessMaterial(material.material, stage, stageOptions, stageContext.isUSDZ, stageContext.directory, importSettings.loadMaterialTextures);
			}
			material.resolved = ResolveMaterialForMesh(material.material, BuildMaterialUvSetDescriptors(material.material), material.forceDoubleSided,
				material.firstMesh.GetPrim(), nullptr, material.staticTextureOverrideSourceName);
		}

		for (const bool blended : { false, true }) {
			for (const MeshMaterials& mesh : meshes) {
				const std::vector<std::string> paths = AssetAssemblyMaterialPaths(result, mesh.paths, blended);
				if (paths.empty()) continue;
				if (!result.firstMesh) result.firstMesh = mesh.mesh;
				if (!result.slotsByMaterials.try_emplace(paths, static_cast<std::uint32_t>(result.palette.size())).second) continue;
				for (const std::string& path : paths) result.palette.push_back(result.materialByPath.at(path));
			}
		}
		return result;
	}

	std::shared_ptr<Mesh> BuildMeshFromAssetAssemblyPrebuilt(
		std::optional<org::clod::ClusterLODPrebuiltData>&& prebuilt,
		std::vector<std::shared_ptr<Material>> palette)
	{
		if (!prebuilt) {
			return nullptr;
		}
		std::string error;
		std::shared_ptr<Skeleton> baseSkeleton = SkeletonArtifactCache::ResolveSkeleton(prebuilt->assemblySkeletonArtifact, &error);
		if (!prebuilt->assemblySkeletonArtifact.Empty() && !baseSkeleton) {
			spdlog::warn("USD CLod skeleton artifact {} could not be resolved: {}",
				prebuilt->assemblySkeletonArtifact.id.ToString(), error);
			return nullptr;
		}
		auto mesh = CreateClusterLODMergedMesh(std::move(*prebuilt), std::move(palette), &error, std::move(baseSkeleton));
		if (!mesh) spdlog::warn("USD CLod assembly mesh could not be made: {}", error);
		return mesh;
	}

	std::shared_ptr<Mesh> TryLoadAssetAssemblyMesh(
		const UsdStageRefPtr& stage,
		const std::string& sourceIdentifier,
		UsdTimeCode geomTimeCode,
		const AssetAssembly& assembly)
	{
		ZoneScopedN("USDLoader::AssetAssembly::TryLoadCache");
		auto identity = BuildAssetAssemblyIdentity(stage, sourceIdentifier, geomTimeCode, assembly);
		auto prebuilt = identity ? org::clod::CLodCacheLoader::TryLoadPrebuilt(*identity) : std::nullopt;
		if (!prebuilt || prebuilt->groups.empty()) return nullptr;
		std::vector<std::shared_ptr<Material>> palette;
		for (const std::uint32_t material : assembly.palette) palette.push_back(assembly.materials[material].resolved);
		return BuildMeshFromAssetAssemblyPrebuilt(std::move(prebuilt), std::move(palette));
	}

	std::shared_ptr<Mesh> BuildAssetAssemblyMeshFromPreprocessedData(
		const UsdStageRefPtr& stage,
		const StageImportContext& stageContext,
		const std::string& sourceIdentifier,
		UsdTimeCode geomTimeCode,
		const AssetAssembly& assembly,
		std::string* outFailureReason)
	{
		ZoneScopedN("USDLoader::AssetAssembly::BuildCache");
		if (outFailureReason) outFailureReason->clear();
		auto fail = [&](std::string reason) -> std::shared_ptr<Mesh> {
			if (outFailureReason) *outFailureReason = std::move(reason);
			return nullptr;
		};

		struct Placement
		{
			const AssetAssemblyMesh* mesh = nullptr;
			GfMatrix4d transform;
			std::string bindJoint;
		};
		std::vector<org::clod::ClusterLODExternalPart> externalParts;
		std::vector<org::clod::ClusterLODAssemblyInstanceSpec> instances;
		std::vector<Placement> placements; // of the instances

		// What the geometry adds to a material: its UV sets, and a reason to draw both sides.
		struct MaterialGeometry
		{
			const std::vector<MeshUvSetData>* uvSets = nullptr;
			bool forceDoubleSided = false;
		};
		std::vector<MaterialGeometry> materialGeometry(assembly.materials.size());

		// A mesh's blended materials are one part and its others are one, with a slot for each material.
		struct MeshPart
		{
			std::uint32_t firstSlot = 0;
			bool blended = false;
			std::vector<const MeshPreprocessResult*> materials;
			std::vector<std::optional<org::clod::ClusterLODPrebuiltData>> entries; // the part's, or one for each material
			std::string reason;
		};
		std::vector<MeshPart> parts;
		std::unordered_map<std::string, std::vector<std::size_t>> partsByMesh;
		const auto instancesOfStage = USDGeometryExtractor::EnumerateAssemblyMeshInstances(stage, geomTimeCode);
		for (const USDGeometryExtractor::AssemblyMeshInstance& meshInstance : instancesOfStage) {
			const std::string meshPath = meshInstance.mesh.GetPrim().GetPath().GetString();
			if (!assembly.meshes.contains(meshPath)) continue;
			const auto [meshParts, added] = partsByMesh.try_emplace(meshPath);
			if (!added) continue;
			const auto recordIt = loadingCache.preprocessedMeshCache.find(meshPath);
			if (recordIt == loadingCache.preprocessedMeshCache.end()) {
				if (const auto skipped = loadingCache.skippedPreprocessedMeshReasons.find(meshPath);
					skipped != loadingCache.skippedPreprocessedMeshReasons.end()) {
					spdlog::debug("USD whole-asset CLod assembly omitting intentionally skipped mesh '{}': {}.", meshPath, skipped->second);
					continue;
				}
				return fail("unexpectedly missing preprocessed mesh '" + meshPath + "'");
			}
			const PreprocessedMeshRecord& record = recordIt->second;
			std::vector<std::string> paths;
			for (const PreprocessedMeshSubset& subset : record.subsets) {
				const std::string& path = paths.emplace_back(AssetAssemblyMaterialDomainPath(subset.material));
				const auto material = assembly.materialByPath.find(path);
				if (material == assembly.materialByPath.end()) return fail("mesh '" + meshPath + "' has the unexpected material '" + path + "'");
				MaterialGeometry& geometry = materialGeometry[material->second];
				if (geometry.uvSets == nullptr || geometry.uvSets->empty()) geometry.uvSets = &subset.result.ingest.GetAttributeSets();
				geometry.forceDoubleSided = geometry.forceDoubleSided || record.authoredDoubleSided || subset.inferredDoubleSided || subset.result.forceDoubleSidedPreview;
			}
			for (const bool blended : { false, true }) {
				const std::vector<std::string> drawn = AssetAssemblyMaterialPaths(assembly, paths, blended);
				if (drawn.empty()) continue;
				const auto slots = assembly.slotsByMaterials.find(drawn);
				if (slots == assembly.slotsByMaterials.end()) return fail("the materials of mesh '" + meshPath + "' changed since discovery");
				MeshPart part{ .firstSlot = slots->second, .blended = blended };
				for (std::size_t i = 0; i < paths.size(); ++i) {
					if (AssetAssemblyMaterialIsBlended(assembly, paths[i]) == blended) part.materials.push_back(&record.subsets[i].result);
				}
				meshParts->second.push_back(parts.size());
				parts.push_back(std::move(part));
			}
		}

		TaskSchedulerManager::GetInstance().ParallelFor("USDLoader::AssetAssembly::Parts", parts.size(), [&](std::size_t index) {
			MeshPart& part = parts[index];
			if (part.materials.size() == 1u && part.materials[0]->HasPartEntry()) {
				part.entries.push_back(part.materials[0]->prebuiltData);
				return;
			}
			if (auto entry = USDGeometryExtractor::LoadOrBuildPart(part.materials, part.reason)) {
				part.entries.push_back(std::move(entry));
				return;
			}
			if (part.materials.size() == 1u) return;
			spdlog::warn("USD CLod assembly: the {} materials of '{}' are parts of their own: {}", part.materials.size(), part.materials[0]->sourcePrimPath, part.reason);
			for (const MeshPreprocessResult* const& material : part.materials) {
				part.entries.push_back(USDGeometryExtractor::LoadOrBuildPart(std::span(&material, 1u), part.reason));
			}
		});
		for (const MeshPart& part : parts) {
			const bool complete = !part.entries.empty() && std::ranges::all_of(part.entries, [](const auto& entry) { return entry && entry->cacheSource.contentHash != 0u; });
			if (!complete) return fail("no CLod cache entry for '" + part.materials[0]->sourcePrimPath + "': " + part.reason);
		}

		// Merged nodes hold no blended surface beside voxels: those have no triangles to blend.
		const auto hasVoxels = [](const MeshPart& part) {
			return std::ranges::any_of(part.entries, [](const auto& entry) {
				return std::ranges::any_of(entry->groups, [](const org::clod::ClusterLODGroup& group) { return (group.flags & org::clod::CLOD_GROUP_FLAG_IS_VOXEL) != 0u; });
			});
		};
		const bool voxels = std::ranges::any_of(parts, [&](const MeshPart& part) { return !part.blended && hasVoxels(part); });
		for (const USDGeometryExtractor::AssemblyMeshInstance& meshInstance : instancesOfStage) {
			const std::string meshPath = meshInstance.mesh.GetPrim().GetPath().GetString();
			const auto meshParts = partsByMesh.find(meshPath);
			if (meshParts == partsByMesh.end()) continue;
			const GfMatrix4d transform = meshInstance.localToStage * GfMatrix4d(stageContext.upRot, GfVec3d(0.0));
			for (const std::size_t index : meshParts->second) {
				const MeshPart& part = parts[index];
				const bool keepOpen = part.blended && (voxels || hasVoxels(part));
				for (std::size_t i = 0; i < part.entries.size(); ++i) {
					instances.push_back({
						.partIndex = USDGeometryExtractor::AddAssemblyPart(externalParts, *part.entries[i]),
						.transform = USDGeometryExtractor::AssemblyTransformFromUsdMatrix(transform, stageContext.metersPerUnit),
						.materialBase = part.firstSlot + static_cast<std::uint32_t>(i),
						.keepOpen = keepOpen,
					});
					placements.push_back({ &assembly.meshes.at(meshPath), transform, meshInstance.assemblyBindJoint });
				}
			}
		}

		ClusterLODAssemblySkeletonData expandedAssemblySkeleton;
		std::vector<GfMatrix4d> expandedBindGlobals;
		std::unordered_map<std::uint64_t, std::vector<uint32_t>> remapByInstanceKey;
		std::unordered_map<std::string, uint32_t> expandedJointByAuthoredName;
		// The animations of the assembly's skeletons, by skeleton path; none when the wind moves the assembly.
		std::unordered_map<std::string, SampledSkeletonAnimation> animationBySkeleton;
		UsdGeomXformCache skeletonXformCache(geomTimeCode);
		auto skeletonInstanceTransform = [&](const PayloadSkeletonBuildMetadata& metadata, const GfMatrix4d& meshInstanceTransform) {
			const UsdPrim skeletonPrim = stage->GetPrimAtPath(SdfPath(metadata.skeletonPath));
			const UsdSkelRoot skeletonRoot = skeletonPrim ? UsdSkelRoot::Find(skeletonPrim) : UsdSkelRoot();
			const UsdPrim defaultPrim = stage->GetDefaultPrim();
			if (skeletonRoot && defaultPrim && skeletonRoot.GetPrim() == defaultPrim) {
				// A skeleton authored on the assembly root is already a complete, assembly-space
				// hierarchy. Every part inherits it, but that does not make it a part-local
				// skeleton that should be transformed and duplicated for every mesh instance.
				return skeletonXformCache.GetLocalToWorldTransform(skeletonPrim) *
					GfMatrix4d(stageContext.upRot, GfVec3d(0.0));
			}
			return meshInstanceTransform;
		};
		auto buildInstanceKey = [](const PayloadSkeletonBuildMetadata& metadata, const GfMatrix4d& transform, std::string_view bindJoint) {
			std::uint64_t hash = StableHashString64(metadata.skeletonPath);
			for (const std::string& name : metadata.boneNames) {
				StableHashCombine64(hash, StableHashString64(name));
			}
			StableHashMatrix64(hash, transform);
			StableHashCombine64(hash, StableHashString64(std::string(bindJoint)));
			return hash;
		};
		auto appendOrReuseSkeletonInstance = [&](const std::shared_ptr<Skeleton>& sourceSkeleton, const GfMatrix4d& transform, std::string_view bindJoint) -> std::vector<uint32_t> {
			if (!sourceSkeleton) {
				return {};
			}
			const auto metadataIt = loadingCache.payloadSkeletonMetadata.find(sourceSkeleton.get());
			if (metadataIt == loadingCache.payloadSkeletonMetadata.end()) {
				return {};
			}
			const PayloadSkeletonBuildMetadata& metadata = metadataIt->second;
			const std::uint64_t instanceKey = buildInstanceKey(metadata, transform, bindJoint);
			if (auto existing = remapByInstanceKey.find(instanceKey); existing != remapByInstanceKey.end()) {
				return existing->second;
			}

			std::vector<uint32_t> remap(metadata.boneNames.size(), 0u);
			const auto animationIt = animationBySkeleton.find(metadata.skeletonPath);
			const SampledSkeletonAnimation* animation =
				animationIt != animationBySkeleton.end() && animationIt->second.parentIndices.size() == metadata.boneNames.size()
				? &animationIt->second
				: nullptr;
			const uint32_t baseJoint = static_cast<uint32_t>(expandedAssemblySkeleton.jointNames.size());
			if (baseJoint == 0u) {
				expandedAssemblySkeleton.windProfileIdentity = metadata.windProfileIdentity;
				expandedAssemblySkeleton.dynamicWindMetadata = metadata.dynamicWindMetadata;
				expandedAssemblySkeleton.dynamicWindMetadata.bones.clear();
			}
			std::vector<uint32_t> assemblyGroupByLocal(metadata.dynamicWindMetadata.groups.size(), 0xFFFFFFFFu);
			for (uint32_t localGroup = 0; localGroup < assemblyGroupByLocal.size(); ++localGroup) {
				const auto& sourceGroup = metadata.dynamicWindMetadata.groups[localGroup];
				auto found = std::ranges::find_if(expandedAssemblySkeleton.dynamicWindMetadata.groups, [&](const auto& candidate) {
					return candidate.role == sourceGroup.role && candidate.profileGroupId == sourceGroup.profileGroupId &&
						candidate.flags == sourceGroup.flags && candidate.reductionPriority == sourceGroup.reductionPriority &&
						candidate.minimumDriverCount == sourceGroup.minimumDriverCount;
				});
				if (found == expandedAssemblySkeleton.dynamicWindMetadata.groups.end()) {
					assemblyGroupByLocal[localGroup] = static_cast<uint32_t>(expandedAssemblySkeleton.dynamicWindMetadata.groups.size());
					expandedAssemblySkeleton.dynamicWindMetadata.groups.push_back(sourceGroup);
				}
				else assemblyGroupByLocal[localGroup] = static_cast<uint32_t>(std::distance(expandedAssemblySkeleton.dynamicWindMetadata.groups.begin(), found));
			}
			auto attachedGroup = [&]() {
				auto found = std::ranges::find(expandedAssemblySkeleton.dynamicWindMetadata.groups,
					DynamicWindSimulationGroupRole::AttachedBranch, &DynamicWindSimulationGroupData::role);
				if (found != expandedAssemblySkeleton.dynamicWindMetadata.groups.end())
					return static_cast<uint32_t>(std::distance(expandedAssemblySkeleton.dynamicWindMetadata.groups.begin(), found));
				DynamicWindSimulationGroupData group;
				if (expandedAssemblySkeleton.dynamicWindMetadata.groups.size() > 1u)
					group = expandedAssemblySkeleton.dynamicWindMetadata.groups[1u];
				group.flags &= ~DynamicWindMetadata::GroupFlagTrunk;
				group.role = DynamicWindSimulationGroupRole::AttachedBranch;
				group.profileGroupId = expandedAssemblySkeleton.dynamicWindMetadata.attachedBranchProfileGroupId;
				group.reductionPriority = 1.0f;
				group.minimumDriverCount = 0u;
				const uint32_t index = static_cast<uint32_t>(expandedAssemblySkeleton.dynamicWindMetadata.groups.size());
				expandedAssemblySkeleton.dynamicWindMetadata.groups.push_back(group);
				return index;
			};
			std::vector<uint32_t> generatedAttachedLocals;
			for (uint32_t jointIndex = 0; jointIndex < static_cast<uint32_t>(metadata.boneNames.size()); ++jointIndex) {
				const GfMatrix4d sourceBind = jointIndex < metadata.bindXforms.size()
					? metadata.bindXforms[jointIndex]
					: GfMatrix4d(1.0);
				const GfMatrix4d expandedBind = sourceBind * transform;
				int32_t parentIndex = jointIndex < metadata.parentIndices.size()
					? metadata.parentIndices[jointIndex]
					: -1;
				const int32_t localParent = parentIndex >= 0 && static_cast<uint32_t>(parentIndex) < jointIndex ? parentIndex : -1;
				if (localParent >= 0) {
					parentIndex = static_cast<int32_t>(baseJoint + static_cast<uint32_t>(localParent));
				}
				else {
					parentIndex = -1;
					if (!bindJoint.empty()) {
						if (const auto authoredParent = expandedJointByAuthoredName.find(std::string(bindJoint));
							authoredParent != expandedJointByAuthoredName.end()) {
							parentIndex = static_cast<int32_t>(authoredParent->second);
						}
						else {
							spdlog::warn(
								"USD assembly skeleton instance '{}' references missing bind joint '{}'; leaving root detached.",
								metadata.skeletonPath,
								bindJoint);
						}
					}
					// Skeletons that are animated on their own do not carry each other.
					else if (!expandedBindGlobals.empty() && animationBySkeleton.empty()) {
						const GfVec3d rootTranslation = expandedBind.ExtractTranslation();
						double bestDistanceSquared = std::numeric_limits<double>::infinity();
						int32_t bestParent = -1;
						for (uint32_t candidateIndex = 0; candidateIndex < static_cast<uint32_t>(expandedBindGlobals.size()); ++candidateIndex) {
							const GfVec3d delta = rootTranslation - expandedBindGlobals[candidateIndex].ExtractTranslation();
							const double distanceSquared = GfDot(delta, delta);
							if (distanceSquared < bestDistanceSquared) {
								bestDistanceSquared = distanceSquared;
								bestParent = static_cast<int32_t>(candidateIndex);
							}
						}
						parentIndex = bestParent;
					}
				}

				GfMatrix4d restLocal = expandedBind;
				if (parentIndex >= 0 && static_cast<uint32_t>(parentIndex) < expandedBindGlobals.size()) {
					restLocal = expandedBind * expandedBindGlobals[static_cast<uint32_t>(parentIndex)].GetInverse();
				}

				expandedAssemblySkeleton.jointNames.push_back(
					metadata.skeletonPath + "[" + std::to_string(remapByInstanceKey.size()) + "]/" + metadata.boneNames[jointIndex]);
				expandedJointByAuthoredName.try_emplace(metadata.boneNames[jointIndex], baseJoint + jointIndex);
				expandedJointByAuthoredName.try_emplace(
					std::string(UsdJointLeafName(metadata.boneNames[jointIndex])),
					baseJoint + jointIndex);
				expandedAssemblySkeleton.parentIndices.push_back(parentIndex);
				if (animation) {
					std::vector<JointPose> track(animation->times.size());
					for (size_t time = 0; time < track.size(); ++time) {
						if (localParent >= 0 && localParent == animation->parentIndices[jointIndex]) {
							track[time] = animation->poses[time][jointIndex];
							continue;
						}
						// A root takes the instance's placement; a joint given another parent keeps its place in the skeleton.
						const GfMatrix4d jointTransform = animation->SkeletonSpaceTransform(time, jointIndex);
						GfMatrix4d local = jointTransform * transform;
						if (localParent >= 0) {
							local = jointTransform * animation->SkeletonSpaceTransform(time, static_cast<size_t>(localParent)).GetInverse();
						}
						else if (parentIndex >= 0 && static_cast<uint32_t>(parentIndex) < expandedBindGlobals.size()) {
							local = local * expandedBindGlobals[static_cast<uint32_t>(parentIndex)].GetInverse();
						}
						track[time] = JointPose::FromMatrix(local);
					}
					SkeletonAnimationData& expandedAnimation = expandedAssemblySkeleton.animation;
					if (expandedAnimation.tracks.empty()) expandedAnimation.name = animation->name;
					expandedAnimation.duration = std::max(expandedAnimation.duration, animation->duration);
					AppendSkeletonTrack(expandedAnimation, baseJoint + jointIndex, animation->times, track, metadata.metersPerUnit);
				}
				DirectX::XMFLOAT4X4 inverseBind{};
				DirectX::XMFLOAT4X4 restLocalMatrix{};
				DirectX::XMFLOAT4X4 bindGlobalMatrix{};
				StoreMatrix4x4(inverseBind, DirectX::XMMatrixInverse(nullptr, DirectXMatrixFromUsdMatrix(expandedBind, metadata.metersPerUnit)));
				StoreMatrix4x4(restLocalMatrix, DirectXMatrixFromUsdMatrix(restLocal, metadata.metersPerUnit));
				StoreMatrix4x4(bindGlobalMatrix, DirectXMatrixFromUsdMatrix(expandedBind, metadata.metersPerUnit));
				expandedAssemblySkeleton.inverseBindMatrices.push_back(inverseBind);
				expandedAssemblySkeleton.restLocalMatrices.push_back(restLocalMatrix);
				expandedAssemblySkeleton.bindGlobalMatrices.push_back(bindGlobalMatrix);
				const uint32_t localGroup = jointIndex < metadata.windSimulationGroupIndices.size()
					? metadata.windSimulationGroupIndices[jointIndex]
					: 0xFFFFFFFFu;
				uint32_t assemblyGroup = localGroup < assemblyGroupByLocal.size() ? assemblyGroupByLocal[localGroup] : 0xFFFFFFFFu;
				if (assemblyGroup == 0xFFFFFFFFu && !bindJoint.empty() && animationBySkeleton.empty()) {
					assemblyGroup = attachedGroup();
					generatedAttachedLocals.push_back(jointIndex);
				}
				expandedAssemblySkeleton.windSimulationGroupIndices.push_back(assemblyGroup);
				DynamicWindBoneData windBone;
				if (jointIndex < metadata.dynamicWindMetadata.bones.size()) {
					windBone = metadata.dynamicWindMetadata.bones[jointIndex];
					if (windBone.chainOriginBoneIndex != 0xFFFFFFFFu &&
						windBone.chainOriginBoneIndex < metadata.boneNames.size()) {
						windBone.chainOriginBoneIndex += baseJoint;
					}
				}
				expandedAssemblySkeleton.dynamicWindMetadata.bones.push_back(windBone);
				expandedBindGlobals.push_back(expandedBind);
				remap[jointIndex] = baseJoint + jointIndex;
			}
			for (uint32_t localJoint : generatedAttachedLocals) {
				uint32_t origin = localJoint;
				uint32_t chainIndex = 0u;
				float distanceFromOrigin = 0.0f;
				while (origin < metadata.parentIndices.size() && metadata.parentIndices[origin] >= 0) {
					const uint32_t parent = static_cast<uint32_t>(metadata.parentIndices[origin]);
					if (!std::ranges::contains(generatedAttachedLocals, parent)) break;
					const auto& childBind = expandedAssemblySkeleton.bindGlobalMatrices[baseJoint + origin];
					const auto& parentBind = expandedAssemblySkeleton.bindGlobalMatrices[baseJoint + parent];
					const float dx = childBind._41 - parentBind._41;
					const float dy = childBind._42 - parentBind._42;
					const float dz = childBind._43 - parentBind._43;
					distanceFromOrigin += std::sqrt(dx * dx + dy * dy + dz * dz);
					origin = parent;
					++chainIndex;
				}
				auto& windBone = expandedAssemblySkeleton.dynamicWindMetadata.bones[baseJoint + localJoint];
				windBone.chainOriginBoneIndex = baseJoint + origin;
				windBone.indexInBoneChain = chainIndex;
				windBone.chainBoneCount = 1u;
				windBone.chainLength = distanceFromOrigin;
			}
			std::unordered_map<uint32_t, float> generatedChainLengths;
			for (uint32_t localJoint : generatedAttachedLocals) {
				auto& bone = expandedAssemblySkeleton.dynamicWindMetadata.bones[baseJoint + localJoint];
				if (bone.chainOriginBoneIndex >= expandedAssemblySkeleton.dynamicWindMetadata.bones.size()) continue;
				auto& origin = expandedAssemblySkeleton.dynamicWindMetadata.bones[bone.chainOriginBoneIndex];
				origin.chainBoneCount = (std::max)(origin.chainBoneCount, bone.indexInBoneChain + 1u);
				generatedChainLengths[bone.chainOriginBoneIndex] = (std::max)(generatedChainLengths[bone.chainOriginBoneIndex], bone.chainLength);
			}
			for (uint32_t localJoint : generatedAttachedLocals) {
				auto& bone = expandedAssemblySkeleton.dynamicWindMetadata.bones[baseJoint + localJoint];
				const auto& origin = expandedAssemblySkeleton.dynamicWindMetadata.bones[bone.chainOriginBoneIndex];
				bone.chainBoneCount = origin.chainBoneCount;
				bone.chainLength = generatedChainLengths[bone.chainOriginBoneIndex];
			}
			remapByInstanceKey.emplace(instanceKey, remap);
			return remap;
		};

		struct SkeletonAppendWorkItem
		{
			org::clod::ClusterLODAssemblyInstanceSpec* instance = nullptr;
			const Placement* placement = nullptr;
			std::shared_ptr<Skeleton> skeleton;
			const PayloadSkeletonBuildMetadata* metadata = nullptr;
			std::size_t order = 0;
		};

		std::vector<SkeletonAppendWorkItem> skeletonAppendWork;
		for (std::size_t i = 0; i < instances.size(); ++i) {
			const Placement& placement = placements[i];
			if (!placement.mesh->skinned) continue;
			const auto skeleton = assembly.skeletons.find(placement.mesh->skinDomain);
			if (skeleton == assembly.skeletons.end()) continue;
			const auto metadataIt = loadingCache.payloadSkeletonMetadata.find(skeleton->second.get());
			if (metadataIt == loadingCache.payloadSkeletonMetadata.end()) continue;
			skeletonAppendWork.push_back({ &instances[i], &placement, skeleton->second, &metadataIt->second, skeletonAppendWork.size() });
		}
		std::ranges::sort(skeletonAppendWork, [](const SkeletonAppendWorkItem& lhs, const SkeletonAppendWorkItem& rhs) {
			const std::size_t left = lhs.metadata->boneNames.size(), right = rhs.metadata->boneNames.size();
			if (left != right) return left > right;
			if (lhs.metadata->skeletonPath != rhs.metadata->skeletonPath) return lhs.metadata->skeletonPath < rhs.metadata->skeletonPath;
			return lhs.order < rhs.order;
		});
		const bool windDriven = std::ranges::any_of(skeletonAppendWork, [](const SkeletonAppendWorkItem& workItem) {
			return std::ranges::any_of(workItem.metadata->windSimulationGroupIndices, [](uint32_t group) { return group != 0xFFFFFFFFu; });
		});
		std::unordered_set<std::string> animationsRead;
		for (const SkeletonAppendWorkItem& workItem : skeletonAppendWork) {
			const std::string& path = workItem.metadata->skeletonPath;
			if (windDriven || !animationsRead.insert(path).second) continue;
			if (auto animation = ReadSkeletonAnimation(UsdSkelSkeleton(stage->GetPrimAtPath(SdfPath(path))), stage)) {
				animationBySkeleton.emplace(path, std::move(*animation));
			}
		}
		for (const SkeletonAppendWorkItem& workItem : skeletonAppendWork) {
			workItem.instance->boneRemapIndices = appendOrReuseSkeletonInstance(
				workItem.skeleton, skeletonInstanceTransform(*workItem.metadata, workItem.placement->transform), workItem.placement->bindJoint);
		}

		if (!expandedAssemblySkeleton.Empty()) {
			spdlog::info(
				"USD CLod assembly expanded skeleton: joints={} uniqueInstances={} appendJobs={}",
				expandedAssemblySkeleton.jointNames.size(),
				remapByInstanceKey.size(),
				skeletonAppendWork.size());
			LogAssemblySkeletonTopologyDiagnostics(expandedAssemblySkeleton, "build");
		}
		SkeletonArtifactReference expandedSkeletonArtifact;
		if (!expandedAssemblySkeleton.Empty()) {
			std::string artifactError;
			auto savedArtifact = SkeletonArtifactCache::Save(expandedAssemblySkeleton, &artifactError);
			if (!savedArtifact) {
				spdlog::error("USD CLod assembly skeleton artifact save failed: {}", artifactError);
				return fail("skeleton artifact save failed: " + artifactError);
			}
			expandedSkeletonArtifact = *savedArtifact;
		}

		if (instances.empty()) return fail("the assembly has no placements");
		try {
			org::clod::ClusterLODMergeStats stats;
			org::clod::ClusterLODMergeSettings settings = org::clod::ClusterLODAssemblySettings();
			const std::vector<org::clod::ClusterLODMergeJoint> joints = AssemblyMergeJoints(expandedAssemblySkeleton);
			settings.joints = joints;
			settings.materialSlotCount = static_cast<std::uint32_t>(assembly.palette.size());
			org::clod::ClusterLODPrebuildArtifacts artifacts = org::clod::BuildClusterLODAssembly(externalParts, instances, settings, &stats);
			spdlog::info("USD CLod assembly: {} placements of {} parts with {} material slots, {} merged nodes in {} levels, {} open at every distance, {} voxel nodes, {} nodes with bones, {} traversal nodes over {} bones; root {} triangles, error {}",
				instances.size(), externalParts.size(), assembly.palette.size(), stats.nodes, stats.levels, stats.topPortals, stats.voxelNodes, stats.skinnedNodes, stats.boneOverflowNodes, settings.nodeBoneLimit, stats.rootTriangles, stats.rootError);
			if (std::ranges::any_of(placements, [](const Placement& placement) { return placement.mesh->skinned; })) {
				artifacts.prebuiltData.assemblySkeletonArtifact = expandedSkeletonArtifact;
			}

			const auto identity = BuildAssetAssemblyIdentity(stage, sourceIdentifier, geomTimeCode, assembly);
			if (!identity) return fail("could not derive the assembly's cache identity");
			if (!org::clod::CLodCacheLoader::SavePrebuiltLocked(*identity, artifacts.prebuiltData, artifacts.cacheBuildData.AsPayload())) {
				return fail("assembly cache save failed");
			}
			auto prebuilt = org::clod::CLodCacheLoader::TryLoadPrebuilt(*identity);
			if (!prebuilt) return fail("the assembly's cache entry could not be reopened after save");
			std::vector<std::shared_ptr<Material>> palette;
			for (const std::uint32_t index : assembly.palette) {
				const AssetAssemblyMaterial& material = assembly.materials[index];
				const MaterialGeometry& geometry = materialGeometry[index];
				const bool hasUvSets = geometry.uvSets != nullptr && !geometry.uvSets->empty();
				palette.push_back(ResolveMaterialForMesh(material.material, hasUvSets ? *geometry.uvSets : BuildMaterialUvSetDescriptors(material.material),
					material.forceDoubleSided || geometry.forceDoubleSided, material.firstMesh.GetPrim(), nullptr, material.staticTextureOverrideSourceName));
			}
			auto mesh = BuildMeshFromAssetAssemblyPrebuilt(std::move(prebuilt), std::move(palette));
			return mesh ? mesh : fail("the assembly's cache entry could not create a mesh");
		}
		catch (const std::exception& e) {
			spdlog::warn("USD whole-asset CLod assembly build failed: {}", e.what());
			return fail(std::string("assembly builder exception: ") + e.what());
		}
	}

}
