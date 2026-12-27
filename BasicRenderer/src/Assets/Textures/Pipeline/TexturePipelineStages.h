#pragma once

// Loading steps the texture pipeline's graph jobs (TexturePipelineArtifacts) run.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include <BasicRenderer/Assets/Texture.h>
#include <BasicRenderer/Assets/TexturePipeline.h>

namespace br::textures
{
	// The processing description of a request; it keys the processed cache.
	TextureFileMeta TextureProcessingMeta(const TextureRequest& request);

	// What a LoadOnly request uploads: its decoded source, with coverage-keeping mips when it asks for them (generateMipMaps
	// and processing.alphaCoverageReference).
	std::shared_ptr<TextureSourceData> DecodeLoadOnlyTexture(const TextureRequest& request);

	// Who loads LoadTexture's textures: the texture streaming manager, while it runs.
	using TextureLoader = std::function<void(const std::shared_ptr<TextureAsset>&, std::function<void(bool)>)>;
	void SetTextureLoader(TextureLoader loader);

	// The full description (every mip) recorded in a conditioned cache file's header.
	std::optional<org::TextureDescription> ReadConditionedCacheDescription(const std::wstring& path);

	// A Processed texture's cache entry read whole on the CPU. A missing or damaged entry is processed again on the calling
	// thread, the CPU standing in for the GPU's BC7, and written. Throws when neither works.
	std::shared_ptr<TextureSourceData> ReadCacheOnCpu(const TextureAsset& texture, const std::string& reason);

	// Starts a DirectStorage upload of the mip window from topMip down out of a conditioned
	// cache file; null when DirectStorage cannot serve it. Poll its state; Uploading
	// completes through DirectStorageManager::PollRequest.
	std::shared_ptr<TextureDirectStorageReloadJobHandle> BeginCacheWindowUpload(
		const std::wstring& path, std::uint32_t topMip, bool allowRTV, bool allowUAV);

	// The mip window from topMip down of source data holding the full chain.
	std::shared_ptr<TextureSourceData> ShapeSourceForTopMip(
		const std::shared_ptr<TextureSourceData>& data, std::uint32_t topMip);

	// Whether a format holds colour values that no sRGB format of the same layout can state: 8-bit gray, 16-bit integers.
	bool LacksSrgbFormat(rhi::Format format);
	// Stores sRGB-encoded values of such a format as RGBA8 sRGB, unchanged. Left as they are, a later step takes them for linear
	// and encodes them again. Data of any other format is not touched.
	void StoreInSrgbFormat(TextureSourceData& data);

	// A request's ITextureMipProvider, or null for any other source.
	std::shared_ptr<ITextureMipProvider> ProvidedTextureMipProvider(const TextureRequest& request);
	// The full shape of a provided Processed texture its processing would leave as it is, its format as the request
	// samples it (preferSRGB applied); nullopt when it must be processed, or isn't provided.
	std::optional<TextureShape> ProvidedPassthroughShape(const TextureRequest& request);
	// A provider's mips from topMip down, in the full texture's layout, its format as the request samples it. Throws when
	// the provider fails or leaves out a mip it was asked for.
	std::shared_ptr<TextureSourceData> ReadProvidedTextureMips(const TextureRequest& request, std::uint32_t topMip);
}
