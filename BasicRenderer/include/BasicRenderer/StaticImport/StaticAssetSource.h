#pragma once

// The asset cache surface the static import pipeline depends on.
//
// The pipeline never loads or owns renderable assets itself. It asks a host-provided
// source for the parts of an asset (optionally under a material variant), polls and
// publishes asynchronous loads, and learns about failures through this interface. The
// host decides what an asset key means (SARP uses canonical game model paths) and how
// a material variant's overrides are stored.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <BasicRenderer/Assets/RenderableAsset.h>
#include <BasicRenderer/StaticImport/StaticSceneRecipe.h>

class Material;

namespace br::staticimport
{
	// Lifecycle of an asynchronously requested asset.
	enum class StaticAssetStatus
	{
		Invalid,        // The key does not name an asset.
		Ready,          // Published; its parts are available.
		ReadyToPublish, // Loaded, waiting to be published.
		Queued,
		Loading,
		Failed,
		Unsupported
	};

	// A material variant of an asset. `overrides` is host-owned data describing the
	// variant and is opaque to the pipeline; null (and hash 0) selects the asset's own
	// materials. `hash` is the host's identity for the override set.
	struct StaticMaterialVariant
	{
		std::uint64_t hash = 0;
		std::shared_ptr<const void> overrides;
	};

	// A published asset's parts. They stay valid while this is held, also when the source has forgotten the asset.
	using StaticAssetParts = std::shared_ptr<const std::vector<br::import::RenderableAssetPart>>;

	class IStaticAssetSource
	{
	public:
		using ReadyAssetsCallback = std::function<void()>;

		virtual ~IStaticAssetSource() = default;

		// The canonical form of an asset key: keys naming the same asset map to the
		// same string. The pipeline keys asset dependencies by it and falls back to
		// the key as given when the result is empty.
		[[nodiscard]] virtual std::string CanonicalAssetKey(std::string_view assetKey) const
		{
			return std::string{ assetKey };
		}

		// Invoked (from any thread) when asynchronous loads have results ready to
		// publish. An empty callback clears it.
		virtual void SetReadyRenderableAssetsCallback(ReadyAssetsCallback callback) = 0;

		// The parts of an already published asset or material variant, or null when
		// it is not ready. Never starts a load.
		virtual StaticAssetParts TryGetReadyParts(
			std::string_view assetKey,
			const StaticMaterialVariant& variant) const = 0;

		// Forgets a published asset (or one variant of it) that nobody uses, so that the next request loads it again. False when
		// somebody still holds its parts or it is still loading: ask again later. What it held goes to `released`, for the
		// caller to destroy where that costs nothing. The default suits a source that keeps everything.
		[[nodiscard]] virtual bool ReleaseAsset(std::string_view assetKey, const StaticMaterialVariant& variant,
			std::vector<std::shared_ptr<const void>>& released)
		{
			(void)assetKey;
			(void)variant;
			(void)released;
			return true;
		}

		// Starts an asynchronous load if none is known, otherwise reports its state.
		// Does not publish a loaded result.
		virtual StaticAssetStatus QueueOrPollRenderableAsset(std::string_view assetKey) = 0;

		// Publishes the asset if its load has finished.
		virtual StaticAssetStatus PublishRenderableAssetIfReady(std::string_view assetKey) = 0;

		// Publishes up to maxCount finished loads; returns how many were published.
		virtual std::size_t PublishReadyRenderableAssets(std::size_t maxCount) = 0;

		[[nodiscard]] virtual bool HasReadyRenderableAssets() const = 0;

		// Requests the asset under the given material variant (the plain asset for the
		// default variant). Returns true once the variant's parts are available.
		virtual bool RequestMaterialVariant(std::string_view assetKey, const StaticMaterialVariant& variant) = 0;

		virtual bool HasKnownFailure(std::string_view assetKey) const = 0;

		// The reason the asset can never be imported as static geometry, if known.
		virtual std::optional<std::string> KnownUnsupportedStaticImportReason(std::string_view assetKey) const = 0;

		// The material that a merged mesh stores for one of its parts (CLodCache::SaveMaterial, NifLoader::EncodeMaterial), so that the
		// part need not be loaded for it: as the asset's own import would give it. Null when it is not there. Any thread.
		[[nodiscard]] virtual std::shared_ptr<Material> LoadStoredMaterial(std::uint64_t material, std::string_view assetKey);

		// ---- Material variants ----
		//
		// The pipeline makes material variants from the material overrides of static
		// scene recipes; the host stores the overrides in its own form. The defaults
		// carry no overrides, for a host without material variants.

		// The variant of `hash` with `overrides` (moved from an owning recipe group).
		[[nodiscard]] virtual StaticMaterialVariant MakeMaterialVariant(
			std::uint64_t hash,
			std::vector<recipe::MaterialOverride>&& overrides) const
		{
			(void)overrides;
			return StaticMaterialVariant{ .hash = hash };
		}

		// The variant of a mapped recipe group; its overrides are copied out of `recipe`.
		[[nodiscard]] virtual StaticMaterialVariant MakeMaterialVariant(
			const recipe::BatchRecipeView& recipe,
			const recipe::MappedGroup& group) const
		{
			(void)recipe;
			return StaticMaterialVariant{ .hash = group.materialOverrideHash };
		}

		// The host's content hash of a variant's overrides, which keys the variant's
		// material-variant dependency.
		[[nodiscard]] virtual std::uint64_t MaterialVariantContentHash(const StaticMaterialVariant& variant) const
		{
			return variant.hash;
		}

		// How many overrides a variant carries (telemetry).
		[[nodiscard]] virtual std::size_t MaterialVariantOverrideCount(const StaticMaterialVariant& variant) const
		{
			(void)variant;
			return 0;
		}
	};
}
