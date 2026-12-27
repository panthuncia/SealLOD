#include <BasicRenderer/Assets/TexturePipeline.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <unordered_map>

#include <objbase.h>

#include <ORGModuleServices/PathText.h>
#include <spdlog/spdlog.h>

#include "Assets/Textures/Cache/ProcessedTextureCache.h"
#include "Assets/Textures/Pipeline/TexturePipelineStages.h"
#include "Assets/Textures/Processing/TextureProcessingManager.h"
#include <BasicRenderer/Assets/CachePaths.h>

namespace br::textures
{
	namespace
	{
		std::mutex g_requestedMutex;
		std::unordered_map<std::string, std::weak_ptr<TextureAsset>> g_requested;
		std::mutex g_loaderMutex;
		TextureLoader g_loader;

		std::vector<std::uint8_t> ReadFileRange(const FileTextureSource& file)
		{
			std::ifstream stream(file.path, std::ios::binary | std::ios::ate);
			if (!stream) throw std::runtime_error("cannot open texture source '" + org::PathText(file.path) + "'");
			const auto fileSize = static_cast<std::uint64_t>(stream.tellg());
			if (file.offset > fileSize) throw std::runtime_error("texture source range past the end of '" + org::PathText(file.path) + "'");
			const auto size = file.size == 0 ? fileSize - file.offset : file.size;
			if (file.offset + size > fileSize) throw std::runtime_error("texture source range past the end of '" + org::PathText(file.path) + "'");
			std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
			stream.seekg(static_cast<std::streamoff>(file.offset));
			stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
			if (!stream) throw std::runtime_error("cannot read texture source '" + org::PathText(file.path) + "'");
			return bytes;
		}

		// DirectXTex filters mips and converts formats through WIC, which needs COM on the calling thread. The renderer's
		// workers run in the process's implicit MTA; an offline tool's own threads may have no COM at all.
		// DirectXTex keeps one WIC factory for the process. Should every thread in the MTA leave it, COM tears the apartment
		// down and unloads the codecs that factory lives in, and the next mip generation calls through a dangling vtable: hold
		// the MTA for the process's lifetime.
		void HoldMultithreadedApartment()
		{
			static std::once_flag once;
			std::call_once(once, [] {
				CO_MTA_USAGE_COOKIE cookie{};
				(void)CoIncrementMTAUsage(&cookie);
			});
		}

		struct ScopedCom {
			HRESULT hr = [] {
				HoldMultithreadedApartment();
				return CoInitializeEx(nullptr, COINIT_MULTITHREADED);
			}();
			~ScopedCom() { if (SUCCEEDED(hr)) CoUninitialize(); }
		};

		TextureFileMeta CacheMeta(const TextureRequest& request)
		{
			TextureFileMeta meta{};
			meta.filePath = request.source.identity;
			meta.preferSRGB = request.preferSRGB;
			meta.processing = request.processing;
			// A source the file system cannot version (a part of a file, bytes in memory)
			// carries its version in its identity.
			if (!request.source.version.empty()) {
				meta.processing.sourceIdentity = request.source.identity + "@" + request.source.version;
			}
			return meta;
		}

		// Whether a LoadOnly request's missing mips are generated to keep a cut-out's coverage.
		bool KeepsCoverageOnLoad(const TextureRequest& request)
		{
			return request.generateMipMaps && request.processing.alphaCoverageReference != 0u;
		}
	}

	TextureSource MakeFileTextureSource(const std::filesystem::path& path)
	{
		TextureSource source;
		// The processed cache versions a file identity by its write time itself.
		try {
			source.identity = path.string();
		} catch (const std::system_error&) {
			source.identity = ws2s(path.native()); // the name has characters the system code page lacks
		}
		source.formatHint = ws2s(path.extension().native());
		source.data = FileTextureSource{ .path = path };
		return source;
	}

	std::string TextureCacheKey(const TextureRequest& request)
	{
		if (request.preparation == TexturePreparation::LoadOnly) {
			// Not a processed-cache key (nothing is cached); it only identifies the load.
			return "load#" + request.source.identity + "@" + request.source.version +
				(request.preferSRGB ? "#srgb" : "#linear") +
				(KeepsCoverageOnLoad(request) ? "#coverage:" + std::to_string(request.processing.alphaCoverageReference) : std::string());
		}
		return TextureProcessingManager::GetInstance().CacheKey(CacheMeta(request));
	}

	void SetTextureLoader(TextureLoader loader)
	{
		std::lock_guard lock(g_loaderMutex);
		g_loader = std::move(loader);
	}

	void LoadTexture(const std::shared_ptr<TextureAsset>& texture, std::function<void(bool loaded)> ready)
	{
		if (!texture) {
			if (ready) ready(false);
			return;
		}
		TextureLoader loader;
		{
			std::lock_guard lock(g_loaderMutex);
			loader = g_loader;
		}
		if (!loader) throw std::runtime_error("LoadTexture: the texture pipeline is not running");
		loader(texture, std::move(ready));
	}

	bool WaitForTexture(const std::shared_ptr<TextureAsset>& texture, std::chrono::milliseconds timeout)
	{
		struct Wait {
			std::mutex mutex;
			std::condition_variable done;
			bool finished = false;
			bool loaded = false;
		};
		auto wait = std::make_shared<Wait>();
		LoadTexture(texture, [wait](bool loaded) {
			{
				std::lock_guard lock(wait->mutex);
				wait->finished = true;
				wait->loaded = loaded;
			}
			wait->done.notify_all();
		});
		std::unique_lock lock(wait->mutex);
		wait->done.wait_for(lock, timeout, [&] { return wait->finished; });
		return wait->finished && wait->loaded;
	}

	TextureFileMeta TextureProcessingMeta(const TextureRequest& request)
	{
		return CacheMeta(request);
	}

	std::shared_ptr<TextureAsset> RequestTexture(TextureRequest request)
	{
		auto key = TextureCacheKey(request);
		// Textures share their processed form by cache key, but each sampler is its own texture.
		const auto textureKey = key + "|sampler:" + std::to_string(reinterpret_cast<std::uintptr_t>(request.sampler.get())) +
			(request.mipStreaming ? "|stream" : "|resident") + (request.generateMipMaps ? "|gpumips" : "");
		std::lock_guard lock(g_requestedMutex);
		auto& slot = g_requested[textureKey];
		if (auto existing = slot.lock()) return existing;
		auto texture = TextureAsset::CreateForPipeline(
			std::make_shared<const TextureRequest>(std::move(request)), key);
		slot = texture;
		return texture;
	}

	std::shared_ptr<TextureAsset> TextureWithClampMode(const std::shared_ptr<TextureAsset>& texture, std::uint8_t textureClampMode)
	{
		if (!texture) return texture;
		rhi::SamplerDesc desc = texture->SamplerState().GetDesc();
		const auto addressU = desc.addressU;
		const auto addressV = desc.addressV;
		SetTextureClampMode(desc, textureClampMode);
		if (desc.addressU == addressU && desc.addressV == addressV) return texture;
		auto sampler = org::Sampler::CreateSampler(desc);
		std::shared_ptr<TextureAsset> result;
		if (texture->IsPipelineTexture()) {
			TextureRequest request = *texture->PipelineRequest();
			// Null for the default sampler, as the loaders ask for it: both then share one texture.
			request.sampler = sampler == org::Sampler::GetDefaultSampler() ? nullptr : std::move(sampler);
			result = RequestTexture(std::move(request));
			if (result->Meta().filePath != texture->Meta().filePath) result->Meta().filePath = texture->Meta().filePath;
		}
		else {
			result = TextureAsset::CreateFromImage(texture->ImagePtr(), std::move(sampler), texture->DebugName());
			result->Meta() = texture->Meta();
		}
		return result;
	}

	namespace
	{
		struct BuiltCache
		{
			std::shared_ptr<TextureSourceData> data;
			bool written = false;
		};

		// Processes a Processed texture on the calling thread and writes its cache entry. Throws when it cannot be processed.
		BuiltCache BuildCacheOnCpu(const TextureAsset& texture)
		{
			const TextureRequest& request = *texture.PipelineRequest();
			const ScopedCom com;
			const TextureFileMeta meta = TextureProcessingMeta(request);
			using Clock = std::chrono::steady_clock;
			const auto ms = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
			const auto t0 = Clock::now();
			const auto source = DecodeTextureSource(request);
			const auto t1 = Clock::now();
			auto processed = TextureProcessingManager::GetInstance().Process(source, meta);
			const auto t2 = Clock::now();
			const auto result = processed.gpuCompression
				? TextureProcessingManager::FinalizeOnCpu(processed.prepared, meta)
				: processed.result;
			const auto t3 = Clock::now();
			if (!result) throw std::runtime_error("processing '" + request.source.identity + "' gave no texture");
			const bool written = !TextureProcessingManager::WriteCache(texture.PipelineCacheKey(), *result).empty();
			const auto t4 = Clock::now();
			static const bool timing = [] {
				char* value = nullptr;
				std::size_t length = 0;
				const bool on = _dupenv_s(&value, &length, "SARP_TEXTURE_TIMING") == 0 && value && value[0] == '1';
				std::free(value);
				return on;
			}();
			if (timing) {
				const auto dims = [](const std::shared_ptr<TextureSourceData>& a_data) {
					if (!a_data || a_data->desc.imageDimensions.empty()) return std::string("?");
					return std::to_string(a_data->desc.imageDimensions[0].width) + "x" + std::to_string(a_data->desc.imageDimensions[0].height) + " fmt " +
						std::to_string(static_cast<int>(a_data->desc.format)) + " subresources " + std::to_string(a_data->subresources.size());
				};
				spdlog::warn("Texture timing '{}': source {} -> {}; decode {:.0f} ms, process {:.0f} ms, {} {:.0f} ms, write {:.0f} ms", request.source.identity,
					dims(source), dims(result), ms(t0, t1), ms(t1, t2), processed.gpuCompression ? "CPU stand-in for GPU BC7" : "finalize (in process)", ms(t2, t3),
					ms(t3, t4));
			}
			return { result, written };
		}
	}

	TextureConditionResult ConditionTextureOnCpu(const std::shared_ptr<TextureAsset>& texture)
	{
		if (!texture || !texture->IsPipelineTexture()) throw std::runtime_error("ConditionTextureOnCpu: not a pipeline texture");
		const TextureRequest& request = *texture->PipelineRequest();
		if (request.preparation == TexturePreparation::LoadOnly) return TextureConditionResult::NotProcessed;
		// Streamed from its provider as it is: nothing to cache.
		if (ProvidedPassthroughShape(request)) return TextureConditionResult::NotProcessed;

		const std::wstring cachePath = TextureProcessingManager::ConditionedCachePath(texture->PipelineCacheKey());
		if (ReadConditionedCacheDescription(cachePath)) {
			// The renderer reads the file straight into video memory, so this is where damage is found.
			if (processed_texture_cache::VerifyFile(cachePath)) return TextureConditionResult::AlreadyCached;
			spdlog::warn("Texture pipeline: damaged cache file '{}' for '{}'; building it again",
				org::PathText(std::filesystem::path(cachePath)), request.source.identity);
			processed_texture_cache::DiscardFile(cachePath);
		}
		if (!BuildCacheOnCpu(*texture).written) {
			throw std::runtime_error("ConditionTextureOnCpu: could not write the cache for '" + request.source.identity + "'");
		}
		return TextureConditionResult::Built;
	}

	TextureCacheCheck CheckTextureCache()
	{
		std::vector<std::filesystem::path> files;
		std::error_code error;
		const auto directory = std::filesystem::path(GetCacheFilePath(L"processed_verified.bin", L"textures")).parent_path();
		for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
			if (processed_texture_cache::IsConditionedCacheExtension(it->path().extension().wstring())) files.push_back(it->path());
		}
		const auto readBefore = processed_texture_cache::VerifiedFileReads();
		std::atomic<std::size_t> next{ 0 }, damaged{ 0 };
		{
			// Few: each holds a whole file.
			std::vector<std::jthread> threads;
			for (std::size_t i = 0; i < (std::min)(files.size(), std::size_t(8)); ++i) {
				threads.emplace_back([&] {
					for (std::size_t file = next++; file < files.size(); file = next++) {
						const std::wstring path = files[file].wstring();
						if (processed_texture_cache::VerifyFile(path)) continue;
						spdlog::warn("Texture pipeline: damaged cache file '{}'; removing it", org::PathText(files[file]));
						processed_texture_cache::DiscardFile(path);
						++damaged;
					}
				});
			}
		}
		processed_texture_cache::SaveVerifiedFiles();
		return { files.size(), static_cast<std::size_t>(processed_texture_cache::VerifiedFileReads() - readBefore), damaged.load() };
	}

	std::shared_ptr<TextureSourceData> ReadCacheOnCpu(const TextureAsset& texture, const std::string& reason)
	{
		const std::wstring cachePath = TextureProcessingManager::ConditionedCachePath(texture.PipelineCacheKey());
		if (ReadConditionedCacheDescription(cachePath)) {
			try {
				return LoadTextureSourceDataFromConditionedCacheFilePath(cachePath, reason);
			}
			catch (const processed_texture_cache::DamagedFile&) {
				spdlog::warn("Texture pipeline: damaged cache file '{}' for '{}'; building it again",
					org::PathText(std::filesystem::path(cachePath)), texture.PipelineRequest()->source.identity);
				processed_texture_cache::DiscardFile(cachePath);
			}
		}
		const BuiltCache built = BuildCacheOnCpu(texture);
		// As every other reader sees it, when it could be written.
		return built.written ? LoadTextureSourceDataFromConditionedCacheFilePath(cachePath, reason) : built.data;
	}

	std::shared_ptr<TextureSourceData> LoadPreparedTextureOnCpu(const std::shared_ptr<TextureAsset>& texture)
	{
		if (!texture || !texture->IsPipelineTexture()) throw std::runtime_error("LoadPreparedTextureOnCpu: not a pipeline texture");
		const TextureRequest& request = *texture->PipelineRequest();
		if (request.preparation == TexturePreparation::LoadOnly) {
			const ScopedCom com;
			return DecodeLoadOnlyTexture(request);
		}
		if (ProvidedPassthroughShape(request)) return ReadProvidedTextureMips(request, 0);
		auto data = ReadCacheOnCpu(*texture, "prepared on the CPU");
		if (!data) throw std::runtime_error("LoadPreparedTextureOnCpu: could not read the cache for '" + request.source.identity + "'");
		return data;
	}

	std::shared_ptr<TextureSourceData> DecodeLoadOnlyTexture(const TextureRequest& request)
	{
		auto source = DecodeTextureSource(request);
		return KeepsCoverageOnLoad(request) ? TextureProcessingManager::WithCoverageMips(source, CacheMeta(request)) : source;
	}

	std::shared_ptr<TextureSourceData> DecodeTextureSource(const TextureRequest& request)
	{
		const auto& source = request.source;
		if (const auto* file = std::get_if<FileTextureSource>(&source.data)) {
			auto extension = org::PathText(file->path.extension());
			std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			const bool wicCannotRead = extension == ".hdr" || extension == ".tga";
			if (file->offset == 0 && file->size == 0 && !wicCannotRead) {
				return LoadTextureSourceDataFromFilePath(file->path, request.preferSRGB, "texture pipeline");
			}
			const auto bytes = ReadFileRange(*file);
			return LoadTextureSourceDataFromImageBytes(bytes.data(), bytes.size(), request.preferSRGB, source.formatHint, source.identity);
		}
		if (const auto* memory = std::get_if<MemoryTextureSource>(&source.data)) {
			if (!memory->bytes) throw std::runtime_error("texture source '" + source.identity + "' has no bytes");
			return LoadTextureSourceDataFromImageBytes(memory->bytes->data(), memory->bytes->size(), request.preferSRGB, source.formatHint, source.identity);
		}
		if (std::holds_alternative<ProvidedTextureSource>(source.data)) {
			// Every mip, for processing or a LoadOnly upload.
			return ReadProvidedTextureMips(request, 0);
		}
		const auto& decoded = std::get<DecodedTextureSource>(source.data);
		if (!decoded.data) throw std::runtime_error("texture source '" + source.identity + "' has no pixels");
		return std::make_shared<TextureSourceData>(*decoded.data);
	}
}
