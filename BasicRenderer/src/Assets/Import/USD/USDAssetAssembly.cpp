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
#include <map>
#include <span>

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
#include <BasicRenderer/Streaming/MemoryBoundedTasks.h>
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

	// A skeleton that several placements follow, with what the rest of the assembly attaches to it.
	struct AssemblySkeletonSlot
	{
		ClusterLODAssemblySkeletonData skeleton;
		bool animated = false;   // plays the animations of its skeletons; the wind moves none of it
		bool inOwnSpace = false; // else in the assembly's
		GfMatrix4d toRoot{ 1.0 };
		std::vector<GfMatrix4d> bindGlobals;     // of its joints, in its space
		std::vector<GfMatrix4d> rootBindGlobals; // the same in the assembly's space
		std::vector<org::clod::ClusterLODMergeJoint> mergeJoints; // in the assembly's space
		std::unordered_map<std::string, uint32_t> jointByAuthoredName;
		std::uint32_t skeletonInstances = 0;
		std::string placedBy; // what places its first skeleton
	};

	static std::size_t CommonPathDepth(std::string_view a, std::string_view b)
	{
		std::size_t depth = 0;
		for (std::size_t i = 0; i < (std::min)(a.size(), b.size()) && a[i] == b[i]; ++i) depth += a[i] == '/' ? 1u : 0u;
		return depth;
	}

	// The bounds of a part's groups where the placement puts them.
	static DirectX::XMFLOAT4 PlacedBounds(const org::clod::ClusterLODPrebuiltData& part, const org::clod::ClusterLODAssemblyTransform& transform)
	{
		const DirectX::XMFLOAT4 local = part.objectBoundingSphere.sphere;
		const auto along = [&](const DirectX::XMFLOAT4& row) { return row.x * local.x + row.y * local.y + row.z * local.z + row.w; };
		const auto column = [](float x, float y, float z) { return std::sqrt(x * x + y * y + z * z); };
		const DirectX::XMFLOAT4 &a = transform.row0, &b = transform.row1, &c = transform.row2;
		const float scale = (std::max)({ column(a.x, b.x, c.x), column(a.y, b.y, c.y), column(a.z, b.z, c.z) });
		return { along(a), along(b), along(c), local.w * scale };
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

	// By palette slot, a number for its material: each prototype of a USD tree has material prims of its own, often with the same network,
	// and merged nodes draw those as one. `materials` are assembly.materials' own.
	static std::vector<std::uint32_t> SlotMaterials(const AssetAssembly& assembly, std::span<const std::shared_ptr<Material>> materials)
	{
		std::map<std::string, std::uint32_t> numbers;
		std::vector<std::string> contents(materials.size());
		std::vector<std::uint32_t> result;
		for (std::size_t slot = 0; slot < assembly.palette.size(); ++slot) {
			const std::uint32_t material = assembly.palette[slot];
			if (contents[material].empty()) contents[material] = USDMaterialCache::MaterialContent(USDMaterialCache::DescribeMaterial(*materials[material]));
			// Voxels leave out what the coverage does not let through, and it reads the UV set of the slot's own geometry.
			const org::clod::VoxelCoverageMaterial coverage = slot < assembly.slotCoverage.size() ? assembly.slotCoverage[slot] : org::clod::VoxelCoverageMaterial{};
			result.push_back(numbers.try_emplace(contents[material] + std::format("|{} {}", coverage.sampler ? 1 : 0, coverage.uvSet), static_cast<std::uint32_t>(numbers.size())).first->second);
		}
		return result;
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
		auto identity = USDGeometryExtractor::BuildWholeAssetAssemblyIdentity(stage, sourceIdentifier, geomTimeCode, assembly.firstMesh);
		if (identity && !assembly.slotCoverage.empty()) {
			// Merged nodes voxelize their parts' triangles again, with these.
			std::uint64_t hash = StableHashString64("slot coverage 1");
			for (const org::clod::VoxelCoverageMaterial& slot : assembly.slotCoverage) StableHashCombine64(hash, StableHashString64(slot.identity));
			identity->sourceIdentifier += std::format("#usd_slot_coverage={:016x}", hash);
		}
		if (identity) {
			// Which slots merged nodes draw as one also depends on the code that converts materials.
			std::vector<std::shared_ptr<Material>> materials;
			for (const AssetAssemblyMaterial& material : assembly.materials) materials.push_back(material.resolved);
			std::uint64_t hash = StableHashString64("slot materials 1");
			for (const std::uint32_t material : SlotMaterials(assembly, materials)) StableHashCombine64(hash, material);
			identity->sourceIdentifier += std::format("#usd_slot_materials={:016x}", hash);
		}
		return identity;
	}

	// Fills in slotCoverage and cutOutFiles. The masks are kept for the meshes that are extracted next.
	static void ReadSlotCoverage(AssetAssembly& assembly, const InMemoryStageOptions& stageOptions, const ImportSettings& importSettings)
	{
		const org::clod::ClusterLODBuilderSettings settings = org::clod::GetDefaultBuilderSettings(stageOptions.sourceIdentifier);
		std::vector<std::optional<br::import::CutOutTexture>> cutOuts(assembly.materials.size());
		for (std::size_t i = 0; i < cutOuts.size(); ++i) {
			const AssetAssemblyMaterial& material = assembly.materials[i];
			if (!br::import::MayMakeVoxels(settings, material.forceDoubleSided)) continue;
			cutOuts[i] = FindCutOutTexture(material.firstMesh, material.material, BuildGeometryExtractOptions(material.firstMesh, material.material, stageOptions), importSettings);
			if (!cutOuts[i]) continue;
			if (std::holds_alternative<br::textures::FileTextureSource>(cutOuts[i]->texture->data)) assembly.cutOutFiles.push_back(cutOuts[i]->texture->identity);
		}
		std::vector<std::shared_ptr<const org::clod::VoxelCoverageMaterial>> coverage(cutOuts.size());
		TaskSchedulerManager::GetInstance().ParallelFor("USDLoader::AssetAssembly::SlotCoverage", cutOuts.size(), [&](std::size_t i) {
			if (cutOuts[i]) coverage[i] = cutOuts[i]->Load().Material();
		});
		if (std::ranges::none_of(coverage, [](const auto& material) { return material != nullptr; })) return;
		for (const std::uint32_t material : assembly.palette) {
			assembly.slotCoverage.push_back(coverage[material] ? *coverage[material] : org::clod::VoxelCoverageMaterial{});
		}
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
		ReadSlotCoverage(result, stageOptions, importSettings);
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
		auto mesh = CreateClusterLODMergedMesh(std::move(*prebuilt), std::move(palette), &error);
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
			std::string placedBy;
			DirectX::XMFLOAT4 sphere{}; // in the assembly's space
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

		// A part took 10 to 37 KB a triangle to build (the parts of a pine, 0.2 to 1.1 million triangles).
		constexpr std::uint64_t kPartBytesPerTriangle = 40'000u;
		std::vector<br::MemoryBoundedItem> partBuilds;
		for (const MeshPart& part : parts) {
			std::uint64_t triangles = 0;
			for (const MeshPreprocessResult* material : part.materials) triangles += material->ingest.GetIndices().size() / 3u;
			partBuilds.push_back({ .bytes = triangles * kPartBytesPerTriangle, .work = triangles });
		}
		(void)br::RunWithinMemory("USDLoader::AssetAssembly::Parts", partBuilds, { .budgetBytes = br::DefaultBuildMemoryBudget() }, [&](std::size_t index, bool) {
			MeshPart& part = parts[index];
			part.entries.clear();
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
					placements.push_back({ &assembly.meshes.at(meshPath), transform, meshInstance.assemblyBindJoint, meshInstance.placedBy,
						PlacedBounds(*part.entries[i], instances.back().transform) });
				}
			}
		}

		// The skeletons that move by themselves, each with what follows it. One holds all of the assembly's joints unless several of its
		// skeletons do: trees with a trunk each in the wind, or rigs with an animation each.
		std::vector<AssemblySkeletonSlot> skeletonSlots;
		struct SkeletonInstance
		{
			std::uint32_t slot = 0;
			std::vector<uint32_t> remap; // to joints of the slot
		};
		std::unordered_map<std::uint64_t, SkeletonInstance> skeletonInstances; // by buildInstanceKey
		bool severalSlots = false;
		bool allAnimated = false; // no skeleton that moves by itself does so in the wind, and one is animated
		// The animations of the assembly's skeletons, by skeleton path; the wind, not its animation, moves a skeleton that has wind data.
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
		struct SkeletonAppendWorkItem
		{
			org::clod::ClusterLODAssemblyInstanceSpec* instance = nullptr;
			const Placement* placement = nullptr;
			std::shared_ptr<Skeleton> skeleton;
			const PayloadSkeletonBuildMetadata* metadata = nullptr;
			std::size_t order = 0;
		};
		std::vector<SkeletonAppendWorkItem> skeletonAppendWork;
		const auto animationOf = [&](const PayloadSkeletonBuildMetadata& metadata) -> const SampledSkeletonAnimation* {
			const auto found = animationBySkeleton.find(metadata.skeletonPath);
			return found != animationBySkeleton.end() && found->second.parentIndices.size() == metadata.boneNames.size() ? &found->second : nullptr;
		};
		// Whether the skeleton moves by itself. One that is bound to a joint, or that the wind moves without a trunk, follows another.
		const auto movesByItself = [&](const SkeletonAppendWorkItem& workItem) {
			if (!workItem.placement->bindJoint.empty()) return false;
			if (animationOf(*workItem.metadata) != nullptr) return true;
			const auto& groups = workItem.metadata->dynamicWindMetadata.groups;
			return std::ranges::any_of(workItem.metadata->windSimulationGroupIndices, [&](uint32_t group) {
				return group < groups.size() && groups[group].role == DynamicWindSimulationGroupRole::Trunk;
			});
		};
		// The joint that a skeleton without a parent of its own follows: of the slot whose first skeleton is placed nearest to it in the
		// stage's tree, then in space. By name when one is bound (each slot's first of that name), else the nearest.
		struct FollowedJoint
		{
			std::uint32_t slot = 0;
			std::int32_t joint = -1;
		};
		const auto followedJoint = [&](const Placement& placement, const GfVec3d& at) {
			FollowedJoint best;
			std::size_t bestDepth = 0;
			double bestDistanceSquared = std::numeric_limits<double>::infinity();
			for (std::uint32_t slotIndex = 0; slotIndex < skeletonSlots.size(); ++slotIndex) {
				const AssemblySkeletonSlot& slot = skeletonSlots[slotIndex];
				const std::size_t depth = skeletonSlots.size() > 1u ? CommonPathDepth(slot.placedBy, placement.placedBy) : 0u;
				const auto consider = [&](std::uint32_t joint) {
					const GfVec3d delta = at - slot.rootBindGlobals[joint].ExtractTranslation();
					const double distanceSquared = GfDot(delta, delta);
					if (best.joint >= 0 && (depth < bestDepth || (depth == bestDepth && distanceSquared >= bestDistanceSquared))) return;
					best = { slotIndex, static_cast<std::int32_t>(joint) };
					bestDepth = depth;
					bestDistanceSquared = distanceSquared;
				};
				if (!placement.bindJoint.empty()) {
					if (const auto named = slot.jointByAuthoredName.find(placement.bindJoint); named != slot.jointByAuthoredName.end()) consider(named->second);
				}
				else for (std::uint32_t joint = 0; joint < slot.rootBindGlobals.size(); ++joint) consider(joint);
			}
			return best;
		};
		auto appendOrReuseSkeletonInstance = [&](const SkeletonAppendWorkItem& workItem) -> SkeletonInstance {
			const PayloadSkeletonBuildMetadata& metadata = *workItem.metadata;
			const std::string& bindJoint = workItem.placement->bindJoint;
			const GfMatrix4d rootTransform = skeletonInstanceTransform(metadata, workItem.placement->transform);
			const std::uint64_t instanceKey = buildInstanceKey(metadata, rootTransform, bindJoint);
			if (auto existing = skeletonInstances.find(instanceKey); existing != skeletonInstances.end()) {
				return existing->second;
			}

			const GfMatrix4d rootBind = metadata.bindXforms.empty() ? rootTransform : metadata.bindXforms.front() * rootTransform;
			const bool follows = !skeletonSlots.empty() && (!bindJoint.empty() || !allAnimated);
			const FollowedJoint followed = follows ? followedJoint(*workItem.placement, rootBind.ExtractTranslation()) : FollowedJoint{};
			std::uint32_t slotIndex = followed.slot;
			if (skeletonSlots.empty() || (severalSlots && movesByItself(workItem))) {
				slotIndex = static_cast<std::uint32_t>(skeletonSlots.size());
				AssemblySkeletonSlot& added = skeletonSlots.emplace_back();
				added.placedBy = workItem.placement->placedBy;
				added.animated = severalSlots ? animationOf(metadata) != nullptr : allAnimated;
				// The wind poses a skeleton in its own space, so that equal trees share one. Animated poses are made in the assembly's.
				added.inOwnSpace = severalSlots && !added.animated;
				if (added.inOwnSpace) added.toRoot = rootTransform;
			}
			AssemblySkeletonSlot& slot = skeletonSlots[slotIndex];
			ClusterLODAssemblySkeletonData& expandedAssemblySkeleton = slot.skeleton;
			std::vector<GfMatrix4d>& expandedBindGlobals = slot.bindGlobals;
			const GfMatrix4d transform = !slot.inOwnSpace ? rootTransform
				: slot.skeletonInstances == 0u		  ? GfMatrix4d(1.0)
													  : rootTransform * slot.toRoot.GetInverse();

			std::vector<uint32_t> remap(metadata.boneNames.size(), 0u);
			const SampledSkeletonAnimation* animation = slot.animated ? animationOf(metadata) : nullptr;
			const uint32_t baseJoint = static_cast<uint32_t>(expandedAssemblySkeleton.jointNames.size());
			if (baseJoint == 0u) {
				expandedAssemblySkeleton.windProfileIdentity = metadata.windProfileIdentity;
				expandedAssemblySkeleton.dynamicWindMetadata = metadata.dynamicWindMetadata;
				expandedAssemblySkeleton.dynamicWindMetadata.bones.clear();
			}
			// In its own space a skeleton does not name its place in the assembly, so that equal ones are one artifact.
			const std::string instanceName =
				(slot.inOwnSpace ? metadata.skeletonPath.substr(metadata.skeletonPath.find_last_of('/') + 1u) : metadata.skeletonPath) +
				"[" + std::to_string(slot.skeletonInstances) + "]/";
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
						const auto authoredParent = slot.jointByAuthoredName.find(bindJoint);
						if (authoredParent != slot.jointByAuthoredName.end()) {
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
					else if (!expandedBindGlobals.empty() && !slot.animated) {
						const GfVec3d rootTranslation = expandedBind.ExtractTranslation();
						double bestDistanceSquared = std::numeric_limits<double>::infinity();
						for (uint32_t candidateIndex = 0; candidateIndex < static_cast<uint32_t>(expandedBindGlobals.size()); ++candidateIndex) {
							const GfVec3d delta = rootTranslation - expandedBindGlobals[candidateIndex].ExtractTranslation();
							const double distanceSquared = GfDot(delta, delta);
							if (distanceSquared < bestDistanceSquared) {
								bestDistanceSquared = distanceSquared;
								parentIndex = static_cast<int32_t>(candidateIndex);
							}
						}
					}
				}

				GfMatrix4d restLocal = expandedBind;
				if (parentIndex >= 0 && static_cast<uint32_t>(parentIndex) < expandedBindGlobals.size()) {
					restLocal = expandedBind * expandedBindGlobals[static_cast<uint32_t>(parentIndex)].GetInverse();
				}

				expandedAssemblySkeleton.jointNames.push_back(
					instanceName + metadata.boneNames[jointIndex]);
				slot.jointByAuthoredName.try_emplace(metadata.boneNames[jointIndex], baseJoint + jointIndex);
				slot.jointByAuthoredName.try_emplace(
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
				if (slot.animated) assemblyGroup = 0xFFFFFFFFu;
				else if (assemblyGroup == 0xFFFFFFFFu && !bindJoint.empty()) {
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
				const GfMatrix4d expandedRootBind = slot.inOwnSpace ? sourceBind * rootTransform : expandedBind;
				slot.rootBindGlobals.push_back(expandedRootBind);
				org::clod::ClusterLODMergeJoint& mergeJoint = slot.mergeJoints.emplace_back();
				if (parentIndex >= 0) mergeJoint.parent = static_cast<std::uint32_t>(parentIndex);
				DirectX::XMFLOAT4X4 rootBindMatrix{};
				StoreMatrix4x4(rootBindMatrix, DirectXMatrixFromUsdMatrix(expandedRootBind, metadata.metersPerUnit));
				mergeJoint.pivot = { rootBindMatrix._41, rootBindMatrix._42, rootBindMatrix._43 };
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
			++slot.skeletonInstances;
			return skeletonInstances.emplace(instanceKey, SkeletonInstance{ slotIndex, std::move(remap) }).first->second;
		};

		for (std::size_t i = 0; i < instances.size(); ++i) {
			const Placement& placement = placements[i];
			if (!placement.mesh->skinned) continue;
			const auto skeleton = assembly.skeletons.find(placement.mesh->skinDomain);
			if (skeleton == assembly.skeletons.end()) continue;
			const auto metadataIt = loadingCache.payloadSkeletonMetadata.find(skeleton->second.get());
			if (metadataIt == loadingCache.payloadSkeletonMetadata.end() || metadataIt->second.boneNames.empty()) continue;
			skeletonAppendWork.push_back({ &instances[i], &placement, skeleton->second, &metadataIt->second, skeletonAppendWork.size() });
		}
		std::ranges::sort(skeletonAppendWork, [](const SkeletonAppendWorkItem& lhs, const SkeletonAppendWorkItem& rhs) {
			const std::size_t left = lhs.metadata->boneNames.size(), right = rhs.metadata->boneNames.size();
			if (left != right) return left > right;
			if (lhs.metadata->skeletonPath != rhs.metadata->skeletonPath) return lhs.metadata->skeletonPath < rhs.metadata->skeletonPath;
			return lhs.order < rhs.order;
		});
		const auto movedByWind = [](const SkeletonAppendWorkItem& workItem) {
			return std::ranges::any_of(workItem.metadata->windSimulationGroupIndices, [](uint32_t group) { return group != 0xFFFFFFFFu; });
		};
		std::unordered_set<std::string> animationsRead;
		for (const SkeletonAppendWorkItem& workItem : skeletonAppendWork) {
			const std::string& path = workItem.metadata->skeletonPath;
			if (movedByWind(workItem) || !animationsRead.insert(path).second) continue;
			if (auto animation = ReadSkeletonAnimation(UsdSkelSkeleton(stage->GetPrimAtPath(SdfPath(path))), stage)) {
				animationBySkeleton.emplace(path, std::move(*animation));
			}
		}
		// The skeletons that move by themselves come first, so that the others find what they follow.
		std::unordered_set<std::uint64_t> independentSkeletons;
		bool independentAnimated = false, independentInWind = false;
		for (const SkeletonAppendWorkItem& workItem : skeletonAppendWork) {
			if (!movesByItself(workItem)) continue;
			(animationOf(*workItem.metadata) ? independentAnimated : independentInWind) = true;
			independentSkeletons.insert(buildInstanceKey(*workItem.metadata, skeletonInstanceTransform(*workItem.metadata, workItem.placement->transform), {}));
		}
		allAnimated = !independentInWind &&
			(independentAnimated || (!animationBySkeleton.empty() && std::ranges::none_of(skeletonAppendWork, movedByWind)));
		severalSlots = independentSkeletons.size() > 1u && independentSkeletons.size() <= org::clod::CLOD_MAX_SKELETON_SLOTS;
		if (independentSkeletons.size() > org::clod::CLOD_MAX_SKELETON_SLOTS) {
			spdlog::warn("USD CLod assembly: {} skeletons move by themselves, more than the {} an asset can tell apart; they are posed as one.",
				independentSkeletons.size(), org::clod::CLOD_MAX_SKELETON_SLOTS);
		}
		if (severalSlots) std::ranges::stable_partition(skeletonAppendWork, movesByItself);
		std::vector<std::vector<DirectX::XMFLOAT4>> slotSpheres;
		for (const SkeletonAppendWorkItem& workItem : skeletonAppendWork) {
			SkeletonInstance instance = appendOrReuseSkeletonInstance(workItem);
			slotSpheres.resize(skeletonSlots.size());
			slotSpheres[instance.slot].push_back(workItem.placement->sphere);
			workItem.instance->skinBase = instance.slot;
			workItem.instance->boneRemapIndices = std::move(instance.remap);
		}

		std::vector<org::clod::ClusterLODSkeletonSlot> savedSlots;
		for (std::size_t index = 0; index < skeletonSlots.size(); ++index) {
			const AssemblySkeletonSlot& slot = skeletonSlots[index];
			spdlog::info(
				"USD CLod assembly expanded skeleton: slot={} of {} joints={} uniqueInstances={} appendJobs={}",
				index, skeletonSlots.size(),
				slot.skeleton.jointNames.size(),
				slot.skeletonInstances,
				skeletonAppendWork.size());
			LogAssemblySkeletonTopologyDiagnostics(slot.skeleton, "build");
			std::string artifactError;
			const auto savedArtifact = SkeletonArtifactCache::Save(slot.skeleton, &artifactError);
			if (!savedArtifact) {
				spdlog::error("USD CLod assembly skeleton artifact save failed: {}", artifactError);
				return fail("skeleton artifact save failed: " + artifactError);
			}
			org::clod::ClusterLODSkeletonSlot& saved = savedSlots.emplace_back();
			saved.skeleton = *savedArtifact;
			if (!severalSlots) continue;
			saved.toRoot = USDGeometryExtractor::AssemblyTransformFromUsdMatrix(slot.toRoot, stageContext.metersPerUnit);
			const std::vector<DirectX::XMFLOAT4>& spheres = slotSpheres[index];
			const meshopt_Bounds bounds = meshopt_computeSphereBounds(&spheres.front().x, spheres.size(), sizeof(spheres.front()),
				&spheres.front().w, sizeof(spheres.front()));
			saved.sphere = { bounds.center[0], bounds.center[1], bounds.center[2], bounds.radius * (1.0f + 1.0e-5f) };
		}

		if (instances.empty()) return fail("the assembly has no placements");
		try {
			std::vector<std::shared_ptr<Material>> resolved(assembly.materials.size()); // null where no slot has it
			for (const std::uint32_t index : assembly.palette) {
				if (resolved[index]) continue;
				const AssetAssemblyMaterial& material = assembly.materials[index];
				const MaterialGeometry& geometry = materialGeometry[index];
				const bool hasUvSets = geometry.uvSets != nullptr && !geometry.uvSets->empty();
				resolved[index] = ResolveMaterialForMesh(material.material, hasUvSets ? *geometry.uvSets : BuildMaterialUvSetDescriptors(material.material),
					material.forceDoubleSided || geometry.forceDoubleSided, material.firstMesh.GetPrim(), nullptr, material.staticTextureOverrideSourceName);
			}
			std::vector<std::shared_ptr<Material>> palette;
			for (const std::uint32_t index : assembly.palette) palette.push_back(resolved[index]);
			const std::vector<std::uint32_t> slotMaterials = SlotMaterials(assembly, resolved); // now with the geometry's UV sets

			org::clod::ClusterLODMergeStats stats;
			std::vector<org::clod::ClusterLODMergeVoxelLevel> voxelLevels;
			org::clod::ClusterLODMergeSettings settings = org::clod::ClusterLODAssemblySettings();
			settings.voxelLevels = &voxelLevels;
			std::vector<std::span<const org::clod::ClusterLODMergeJoint>> skeletonJoints;
			for (const AssemblySkeletonSlot& slot : skeletonSlots) skeletonJoints.push_back(slot.mergeJoints);
			settings.skeletons = skeletonJoints;
			settings.materialSlotCount = static_cast<std::uint32_t>(assembly.palette.size());
			settings.slotMaterials = slotMaterials;
			settings.slotCoverage = assembly.slotCoverage;
			org::clod::ClusterLODPrebuildArtifacts artifacts = org::clod::BuildClusterLODAssembly(externalParts, instances, settings, &stats);
			spdlog::info("USD CLod assembly: {} placements of {} parts with {} material slots of {} materials, {} merged nodes in {} levels, {} open at every distance, {} voxel nodes, {} nodes with bones, {} traversal nodes over {} bones; root {} triangles, error {}",
				instances.size(), externalParts.size(), assembly.palette.size(), std::set<std::uint32_t>(slotMaterials.begin(), slotMaterials.end()).size(), stats.nodes, stats.levels, stats.topPortals, stats.voxelNodes, stats.skinnedNodes, stats.boneOverflowNodes, settings.nodeBoneLimit, stats.rootTriangles, stats.rootError);
			for (const org::clod::ClusterLODMergeVoxelLevel& level : voxelLevels) {
				if (level.entities == 0u) continue;
				spdlog::info("USD CLod assembly: voxels of {:.4g} m: {} nodes in {} sets from {} entities in {} regions ({} traced); {} cubes, {} clusters ({} ended by bones), {} KiB, {:.1f} s",
					level.width, level.nodes, level.sets, level.entities, level.regions, level.traced, level.cubes, level.clusters, level.clustersAtBoneLimit, level.bytes / 1024u, level.seconds);
			}
			artifacts.prebuiltData.skeletonSlots = std::move(savedSlots);

			const auto identity = BuildAssetAssemblyIdentity(stage, sourceIdentifier, geomTimeCode, assembly);
			if (!identity) return fail("could not derive the assembly's cache identity");
			if (!org::clod::CLodCacheLoader::SavePrebuiltLocked(*identity, artifacts.prebuiltData, artifacts.cacheBuildData.AsPayload())) {
				return fail("assembly cache save failed");
			}
			auto prebuilt = org::clod::CLodCacheLoader::TryLoadPrebuilt(*identity);
			if (!prebuilt) return fail("the assembly's cache entry could not be reopened after save");
			auto mesh = BuildMeshFromAssetAssemblyPrebuilt(std::move(prebuilt), std::move(palette));
			return mesh ? mesh : fail("the assembly's cache entry could not create a mesh");
		}
		catch (const std::bad_alloc&) {
			throw; // another asset without the assembly would be no answer to short memory
		}
		catch (const std::exception& e) {
			spdlog::warn("USD whole-asset CLod assembly build failed: {}", e.what());
			return fail(std::string("assembly builder exception: ") + e.what());
		}
	}

}
