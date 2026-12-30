#pragma once

// Merged meshes as static assets (ClusterLODMergedMesh.h).
//
// Wraps the host's asset source. A key the host's predicate accepts names a merged mesh: its CLod cache
// (CLodCache::TryLoadMergedMesh) names the parts its portals open and the materials of its palette, so the mesh is ready without any
// part: the wrapped source gives the materials (LoadStoredMaterial), and CLod loads the parts when a view needs them.
// Every other key goes straight to the wrapped source.

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <BasicRenderer/StaticImport/StaticAssetSource.h>

namespace br::staticimport
{
	class MergedMeshAssetSource final : public IStaticAssetSource
	{
	public:
		using KeyPredicate = std::function<bool(std::string_view assetKey)>;

		// `inner` must outlive this.
		MergedMeshAssetSource(IStaticAssetSource& inner, KeyPredicate isMergedMesh);

		[[nodiscard]] std::string CanonicalAssetKey(std::string_view assetKey) const override;
		void SetReadyRenderableAssetsCallback(ReadyAssetsCallback callback) override;
		StaticAssetParts TryGetReadyParts(
			std::string_view assetKey,
			const StaticMaterialVariant& variant) const override;
		[[nodiscard]] bool ReleaseAsset(std::string_view assetKey, const StaticMaterialVariant& variant,
			std::vector<std::shared_ptr<const void>>& released) override;
		StaticAssetStatus QueueOrPollRenderableAsset(std::string_view assetKey) override;
		StaticAssetStatus PublishRenderableAssetIfReady(std::string_view assetKey) override;
		std::size_t PublishReadyRenderableAssets(std::size_t maxCount) override;
		[[nodiscard]] bool HasReadyRenderableAssets() const override;
		bool RequestMaterialVariant(std::string_view assetKey, const StaticMaterialVariant& variant) override;
		bool HasKnownFailure(std::string_view assetKey) const override;
		std::optional<std::string> KnownUnsupportedStaticImportReason(std::string_view assetKey) const override;
		[[nodiscard]] StaticMaterialVariant MakeMaterialVariant(
			std::uint64_t hash,
			std::vector<recipe::MaterialOverride>&& overrides) const override;
		[[nodiscard]] StaticMaterialVariant MakeMaterialVariant(
			const recipe::BatchRecipeView& recipe,
			const recipe::MappedGroup& group) const override;
		[[nodiscard]] std::uint64_t MaterialVariantContentHash(const StaticMaterialVariant& variant) const override;
		[[nodiscard]] std::size_t MaterialVariantOverrideCount(const StaticMaterialVariant& variant) const override;

	private:
		struct MergedMesh
		{
			StaticAssetParts renderable;
			bool failed = false;
			bool loading = false;
			bool polledWhileLoading = false; // that poll is owed the ready callback
		};
		StaticAssetStatus PollMergedMesh(std::string_view assetKey);
		std::shared_ptr<Mesh> LoadMergedMesh(std::string_view assetKey, std::string& outReason) const;

		IStaticAssetSource* _inner;
		KeyPredicate _isMergedMesh;
		mutable std::mutex _mutex;
		std::unordered_map<std::string, MergedMesh> _meshes;
		ReadyAssetsCallback _readyCallback;
	};
}
