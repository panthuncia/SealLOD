#include <BasicRenderer/StaticImport/MergedMeshAssetSource.h>

#include <format>

#include <spdlog/spdlog.h>

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Assets/Import/CLodCache.h>
#include <BasicRenderer/Assets/Import/ClusterLODMergedMesh.h>
#include <BasicRenderer/Assets/Import/NifLoader.h>

namespace br::staticimport
{
	std::shared_ptr<Material> IStaticAssetSource::LoadStoredMaterial(std::uint64_t material, std::string_view)
	{
		return NifLoader::DecodeMaterial(org::clod::CLodCache::TryLoadMaterial(material), true);
	}

	MergedMeshAssetSource::MergedMeshAssetSource(IStaticAssetSource& inner, KeyPredicate isMergedMesh)
		: _inner(&inner), _isMergedMesh(std::move(isMergedMesh))
	{
	}

	StaticAssetStatus MergedMeshAssetSource::PollMergedMesh(std::string_view assetKey)
	{
		const std::string key(assetKey);
		{
			std::lock_guard lock(_mutex);
			const auto [it, added] = _meshes.try_emplace(key);
			if (!added) {
				// Not waited for: a task that waits may be the one that the load is stacked under.
				if (it->second.loading) {
					it->second.polledWhileLoading = true;
					return StaticAssetStatus::Loading;
				}
				return it->second.failed ? StaticAssetStatus::Failed : StaticAssetStatus::Ready;
			}
			it->second.loading = true;
		}
		// Read outside the lock: every scene preparation polls merged meshes, and a cold read costs milliseconds.
		std::string reason;
		auto built = LoadMergedMesh(assetKey, reason);
		const bool failed = !built;
		if (failed) spdlog::warn("Merged mesh '{}': {}", assetKey, reason);
		ReadyAssetsCallback wake;
		{
			std::lock_guard lock(_mutex);
			auto& mesh = _meshes.at(key);
			mesh.loading = false;
			mesh.failed = failed;
			if (!failed) {
				br::import::RenderableAssetPart renderablePart;
				renderablePart.meshes.push_back(std::move(built));
				renderablePart.name = key;
				mesh.renderable = std::make_shared<const std::vector<br::import::RenderableAssetPart>>(1, std::move(renderablePart));
			}
			if (mesh.polledWhileLoading) wake = _readyCallback;
		}
		if (wake) wake();
		return failed ? StaticAssetStatus::Failed : StaticAssetStatus::Ready;
	}

	std::shared_ptr<Mesh> MergedMeshAssetSource::LoadMergedMesh(std::string_view assetKey, std::string& outReason) const
	{
		auto cached = org::clod::CLodCache::TryLoadMergedMesh(assetKey);
		if (!cached || cached->prebuiltData.externalParts.empty()) {
			outReason = "its cache is missing, stale or unreadable";
			return nullptr;
		}
		auto& data = cached->prebuiltData;
		std::vector<std::shared_ptr<Material>> palette;
		palette.reserve(data.paletteParts.size());
		for (const std::uint32_t index : data.paletteParts) {
			const org::clod::ClusterLODExternalPart* part = index < data.externalParts.size() ? &data.externalParts[index] : nullptr;
			palette.push_back(part && part->material != 0u ? _inner->LoadStoredMaterial(part->material, part->assetKey) : nullptr);
			if (!palette.back()) {
				outReason = std::format("the material of part {} ('{}') is missing", index, part ? part->assetKey : std::string{});
				return nullptr;
			}
		}
		return CreateClusterLODMergedMesh(std::move(data), std::move(palette), &outReason);
	}

	std::string MergedMeshAssetSource::CanonicalAssetKey(std::string_view assetKey) const
	{
		if (_isMergedMesh(assetKey)) return std::string(assetKey);
		return _inner->CanonicalAssetKey(assetKey);
	}

	void MergedMeshAssetSource::SetReadyRenderableAssetsCallback(ReadyAssetsCallback callback)
	{
		{
			std::lock_guard lock(_mutex);
			_readyCallback = callback;
		}
		_inner->SetReadyRenderableAssetsCallback(std::move(callback));
	}

	bool MergedMeshAssetSource::ReleaseAsset(std::string_view assetKey, const StaticMaterialVariant& variant,
		std::vector<std::shared_ptr<const void>>& released)
	{
		if (!_isMergedMesh(assetKey)) return _inner->ReleaseAsset(assetKey, variant, released);
		std::lock_guard lock(_mutex);
		const auto it = _meshes.find(std::string(assetKey));
		if (it == _meshes.end() || it->second.failed) return true;
		if (it->second.loading || it->second.renderable.use_count() > 1) return false;
		released.push_back(std::move(it->second.renderable));
		_meshes.erase(it);
		return true;
	}

	StaticAssetParts MergedMeshAssetSource::TryGetReadyParts(
		std::string_view assetKey,
		const StaticMaterialVariant& variant) const
	{
		if (_isMergedMesh(assetKey)) {
			std::lock_guard lock(_mutex);
			const auto it = _meshes.find(std::string(assetKey));
			return it != _meshes.end() && !it->second.failed && !it->second.loading ? it->second.renderable : nullptr;
		}
		return _inner->TryGetReadyParts(assetKey, variant);
	}

	StaticAssetStatus MergedMeshAssetSource::QueueOrPollRenderableAsset(std::string_view assetKey)
	{
		if (_isMergedMesh(assetKey)) return PollMergedMesh(assetKey);
		return _inner->QueueOrPollRenderableAsset(assetKey);
	}

	StaticAssetStatus MergedMeshAssetSource::PublishRenderableAssetIfReady(std::string_view assetKey)
	{
		if (_isMergedMesh(assetKey)) return PollMergedMesh(assetKey);
		return _inner->PublishRenderableAssetIfReady(assetKey);
	}

	std::size_t MergedMeshAssetSource::PublishReadyRenderableAssets(std::size_t maxCount)
	{
		return _inner->PublishReadyRenderableAssets(maxCount);
	}

	bool MergedMeshAssetSource::HasReadyRenderableAssets() const
	{
		return _inner->HasReadyRenderableAssets();
	}

	bool MergedMeshAssetSource::RequestMaterialVariant(std::string_view assetKey, const StaticMaterialVariant& variant)
	{
		if (_isMergedMesh(assetKey)) return PollMergedMesh(assetKey) == StaticAssetStatus::Ready;
		return _inner->RequestMaterialVariant(assetKey, variant);
	}

	bool MergedMeshAssetSource::HasKnownFailure(std::string_view assetKey) const
	{
		if (_isMergedMesh(assetKey)) {
			std::lock_guard lock(_mutex);
			const auto it = _meshes.find(std::string(assetKey));
			return it != _meshes.end() && it->second.failed;
		}
		return _inner->HasKnownFailure(assetKey);
	}

	std::optional<std::string> MergedMeshAssetSource::KnownUnsupportedStaticImportReason(std::string_view assetKey) const
	{
		if (_isMergedMesh(assetKey)) return std::nullopt;
		return _inner->KnownUnsupportedStaticImportReason(assetKey);
	}

	StaticMaterialVariant MergedMeshAssetSource::MakeMaterialVariant(std::uint64_t hash, std::vector<recipe::MaterialOverride>&& overrides) const
	{
		return _inner->MakeMaterialVariant(hash, std::move(overrides));
	}

	StaticMaterialVariant MergedMeshAssetSource::MakeMaterialVariant(const recipe::BatchRecipeView& recipe, const recipe::MappedGroup& group) const
	{
		return _inner->MakeMaterialVariant(recipe, group);
	}

	std::uint64_t MergedMeshAssetSource::MaterialVariantContentHash(const StaticMaterialVariant& variant) const
	{
		return _inner->MaterialVariantContentHash(variant);
	}

	std::size_t MergedMeshAssetSource::MaterialVariantOverrideCount(const StaticMaterialVariant& variant) const
	{
		return _inner->MaterialVariantOverrideCount(variant);
	}
}
