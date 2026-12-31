#include <BasicRenderer/Assets/Import/CLodCacheLoader.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <format>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <boost/container_hash/hash.hpp>
#include <pxr/usd/ar/packageUtils.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/propertySpec.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdSkel/bindingAPI.h>
#include <pxr/usd/usdSkel/skeleton.h>

#include <BasicRenderer/Assets/CachePaths.h>

// The USD half of cache identity. Kept apart so the cache store has no USD dependency.
namespace org::clod::CLodCacheLoader {

namespace {
	struct LayerPrimIdentity {
		std::string sourceIdentifier;
		std::string primPath;
	};

	std::string GetLayerCacheSourceIdentifier(const pxr::SdfLayerHandle& layer)
	{
		if (!layer) {
			return {};
		}

		const std::string& realPath = layer->GetRealPath();
		return NormalizeCacheSourcePath(realPath.empty() ? layer->GetIdentifier() : realPath);
	}

	std::optional<LayerPrimIdentity> GetStrongestAuthoredValueIdentity(
		const pxr::UsdAttribute& attr,
		pxr::UsdTimeCode geomTimeCode)
	{
		if (!attr) {
			return std::nullopt;
		}

		for (const auto& spec : attr.GetPropertyStack(geomTimeCode)) {
			if (!spec || !spec->GetLayer()) {
				continue;
			}

			const bool hasTimeSamples =
				!spec->GetLayer()->ListTimeSamplesForPath(spec->GetPath()).empty();
			if (!spec->HasDefaultValue() && !hasTimeSamples) {
				continue;
			}

			LayerPrimIdentity identity{};
			identity.sourceIdentifier = GetLayerCacheSourceIdentifier(spec->GetLayer());
			// With the variant selection: a prim's variants are different geometry.
			identity.primPath = spec->GetPath().GetPrimOrPrimVariantSelectionPath().GetString();
			if (!identity.sourceIdentifier.empty() && !identity.primPath.empty()) {
				return identity;
			}
		}

		return std::nullopt;
	}

	std::optional<LayerPrimIdentity> GetReferencedGeometryIdentity(
		const pxr::UsdGeomMesh& mesh,
		pxr::UsdTimeCode geomTimeCode)
	{
		const std::optional<LayerPrimIdentity> pointsIdentity =
			GetStrongestAuthoredValueIdentity(mesh.GetPointsAttr(), geomTimeCode);
		const std::optional<LayerPrimIdentity> countsIdentity =
			GetStrongestAuthoredValueIdentity(mesh.GetFaceVertexCountsAttr(), geomTimeCode);
		const std::optional<LayerPrimIdentity> indicesIdentity =
			GetStrongestAuthoredValueIdentity(mesh.GetFaceVertexIndicesAttr(), geomTimeCode);

		if (!pointsIdentity || !countsIdentity || !indicesIdentity) {
			return std::nullopt;
		}

		const auto matchesPoints = [&pointsIdentity](const LayerPrimIdentity& other) {
			return other.sourceIdentifier == pointsIdentity->sourceIdentifier &&
				other.primPath == pointsIdentity->primPath;
		};

		if (!matchesPoints(*countsIdentity) || !matchesPoints(*indicesIdentity)) {
			return std::nullopt;
		}

		return pointsIdentity;
	}

	// The other attributes extracted with the points, where another prim's opinion is the strongest: a reference may override the
	// normals, say, of the geometry whose points name the entry. Without the layers' paths, as in RevisionSuffix.
	std::string OverriddenAttributesSuffix(const pxr::UsdGeomMesh& mesh, pxr::UsdTimeCode geomTimeCode)
	{
		const std::optional<LayerPrimIdentity> pointsIdentity = GetStrongestAuthoredValueIdentity(mesh.GetPointsAttr(), geomTimeCode);
		if (!pointsIdentity) {
			return {};
		}
		std::vector<pxr::UsdAttribute> attributes = {
			mesh.GetNormalsAttr(), mesh.GetOrientationAttr(), mesh.GetHoleIndicesAttr(), mesh.GetSubdivisionSchemeAttr()
		};
		for (const pxr::UsdProperty& property : mesh.GetPrim().GetAuthoredPropertiesInNamespace("primvars")) {
			if (const pxr::UsdAttribute attribute = property.As<pxr::UsdAttribute>()) {
				attributes.push_back(attribute);
			}
		}
		std::size_t seed = 0;
		bool overridden = false;
		for (const pxr::UsdAttribute& attribute : attributes) {
			const std::optional<LayerPrimIdentity> identity = GetStrongestAuthoredValueIdentity(attribute, geomTimeCode);
			if (!identity || (identity->sourceIdentifier == pointsIdentity->sourceIdentifier && identity->primPath == pointsIdentity->primPath)) {
				continue;
			}
			boost::hash_combine(seed, attribute.GetName().GetString());
			boost::hash_combine(seed, identity->primPath);
			overridden = true;
		}
		return overridden ? std::format("#usd_overridden_attributes={:016x}", seed) : std::string{};
	}

	std::optional<SourceFile> StatSourceFile(const std::string& path)
	{
		const std::filesystem::path file(s2ws(path));
		std::error_code ec;
		const std::uint64_t size = std::filesystem::file_size(file, ec);
		if (ec) {
			return std::nullopt;
		}
		const auto time = std::filesystem::last_write_time(file, ec);
		if (ec) {
			return std::nullopt;
		}
		return SourceFile{ path, size, static_cast<std::int64_t>(time.time_since_epoch().count()) };
	}

	void AddLayerFile(const pxr::SdfLayerHandle& layer, std::set<std::string>& paths)
	{
		if (!layer || layer->GetRealPath().empty()) {
			return;
		}
		// A layer within a package is the package's file.
		paths.insert(pxr::ArSplitPackageRelativePathOuter(layer->GetRealPath()).first);
	}

	void AddPrimLayerFiles(const pxr::UsdPrim& prim, std::set<std::string>& paths)
	{
		for (const pxr::SdfPrimSpecHandle& spec : prim.GetPrimStack()) {
			if (spec) {
				AddLayerFile(spec->GetLayer(), paths);
			}
		}
	}

	std::vector<SourceFile> StatSourceFiles(const std::set<std::string>& paths)
	{
		std::vector<SourceFile> files;
		for (const std::string& path : paths) {
			if (auto file = StatSourceFile(path)) {
				files.push_back(std::move(*file));
			}
		}
		return files;
	}

	// Without the paths: hosts name one asset by one identifier wherever its files are.
	std::string RevisionSuffix(std::vector<SourceFile> files)
	{
		if (files.empty()) {
			return {};
		}
		std::ranges::sort(files, {}, [](const SourceFile& file) { return std::tuple(file.size, file.writeTime); });
		std::size_t seed = 0;
		for (const SourceFile& file : files) {
			boost::hash_combine(seed, file.size);
			boost::hash_combine(seed, file.writeTime);
		}
		return std::format("#usd_source_files={:016x}", seed);
	}

	std::string MeshRevisionSuffix(const pxr::UsdGeomMesh& mesh)
	{
		std::set<std::string> paths;
		for (const pxr::UsdPrim& prim : pxr::UsdPrimRange(mesh.GetPrim(), pxr::UsdTraverseInstanceProxies())) {
			AddPrimLayerFiles(prim, paths);
		}
		if (const pxr::UsdSkelSkeleton skeleton = pxr::UsdSkelBindingAPI(mesh.GetPrim()).GetInheritedSkeleton()) {
			AddPrimLayerFiles(skeleton.GetPrim(), paths);
		}
		return RevisionSuffix(StatSourceFiles(paths));
	}

	MeshCacheIdentity BuildIdentityWithoutRevision(
		const pxr::UsdGeomMesh& mesh,
		const pxr::UsdStageRefPtr& stage,
		const std::string& subsetName,
		pxr::UsdTimeCode geomTimeCode)
	{
		MeshCacheIdentity identity{};
		if (stage && stage->GetRootLayer()) {
			identity.sourceIdentifier = NormalizeCacheSourcePath(
				stage->GetRootLayer()->GetIdentifier());
		}
		identity.primPath = mesh.GetPrim().GetPath().GetString();
		identity.subsetName = subsetName;

		if (auto referencedGeometryIdentity = GetReferencedGeometryIdentity(mesh, geomTimeCode)) {
			identity.sourceIdentifier = std::move(referencedGeometryIdentity->sourceIdentifier);
			identity.primPath = std::move(referencedGeometryIdentity->primPath);
		}

		return identity;
	}
}

std::vector<SourceFile> StageSourceFiles(const pxr::UsdStageRefPtr& stage, std::span<const std::string> otherFiles)
{
	std::set<std::string> paths(otherFiles.begin(), otherFiles.end());
	if (stage) {
		for (const pxr::SdfLayerHandle& layer : stage->GetUsedLayers()) {
			AddLayerFile(layer, paths);
		}
	}
	return StatSourceFiles(paths);
}

bool AreSourceFilesCurrent(std::span<const SourceFile> files)
{
	return std::ranges::all_of(files, [](const SourceFile& file) { return StatSourceFile(file.path) == file; });
}

std::string StageRevisionSuffix(const pxr::UsdStageRefPtr& stage)
{
	return RevisionSuffix(StageSourceFiles(stage));
}

MeshCacheIdentity BuildIdentity(
	const pxr::UsdGeomMesh& mesh,
	const pxr::UsdStageRefPtr& stage,
	const std::string& subsetName,
	pxr::UsdTimeCode geomTimeCode)
{
	return BuildIdentity(mesh, stage, subsetName, geomTimeCode, {});
}

MeshCacheIdentity BuildIdentity(
	const pxr::UsdGeomMesh& mesh,
	const pxr::UsdStageRefPtr& stage,
	const std::string& subsetName,
	pxr::UsdTimeCode geomTimeCode,
	const std::string& sourceIdentifierOverride)
{
	MeshCacheIdentity identity = BuildIdentityWithoutRevision(mesh, stage, subsetName, geomTimeCode);
	if (!sourceIdentifierOverride.empty()) {
		identity.sourceIdentifier = NormalizeCacheSourcePath(sourceIdentifierOverride);
	}
	identity.sourceIdentifier += OverriddenAttributesSuffix(mesh, geomTimeCode);
	identity.sourceIdentifier += MeshRevisionSuffix(mesh);
	return identity;
}

}
