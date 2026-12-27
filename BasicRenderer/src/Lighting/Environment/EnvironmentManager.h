#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <unordered_map>
#include <optional>
#include <mutex>
#include <vector>
#include <functional>
#include <future>
#include <string>

#include "BasicRenderer/Scene/Environment.h"
#include "Render/Runtime/FrameWorkQueue.h"
#include "BasicRenderer/Extensions/EnvironmentWorkService.h"
#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include "BasicRenderer/Extensions/Buffers/LazyDynamicStructuredBuffer.h"
#include "Resources/ResourceGroup.h"
#include "Resources/PixelBuffer.h"
#include "Interfaces/IResourceProvider.h"

namespace org { class BufferView; }
namespace org { class DynamicBuffer; }
namespace org { class PixelBuffer; }
namespace org::runtime { class IUploadService; }
struct TextureSourceData;

// What the cached cubemaps of an environment are named by: its name, which file its HDRI is (a hash of the path) and which copy of
// that file they were made from (size and write time), so a replaced file is converted and filtered again.
std::wstring EnvironmentCacheKey(const std::wstring& name, const std::filesystem::path& hdri);

// Deletes the environment's cached cubemaps in the directory that this build does not read under cacheKey: those of another copy
// of its HDRI and those of older file names. Other environments' files stay, and so do those of an HDRI of the same name in another
// folder, which another host may be using.
void RemoveSupersededEnvironmentCaches(const std::filesystem::path& directory, const std::wstring& name, const std::wstring& cacheKey);

// Whether an environment and a load of its source are still wanted. Loads, conversions and prefilters finish on other threads, or
// after the GPU, and hold this instead of the environment, which may be gone by then. Written on the render thread under the
// manager's update mutex; read on the render thread, or under that mutex.
struct EnvironmentLife {
	Environment* environment = nullptr; // null once it is destroyed
	std::uint64_t load = 0; // the latest load of its source: what an older one still delivers is dropped
	std::shared_ptr<const bool> managerAlive;

	// The environment if it lives and `a_load` is its latest load, else null.
	Environment* Loading(std::uint64_t a_load) const { return load == a_load ? environment : nullptr; }
};

class EnvironmentManager : public org::IResourceProvider {
public:
	using RequestReadbackFn = std::function<void(std::shared_ptr<org::PixelBuffer>, std::wstring, std::function<void()>, bool)>;

	static std::unique_ptr<EnvironmentManager> CreateUnique(std::shared_ptr<org::runtime::IUploadService> uploadService) {
		return std::unique_ptr<EnvironmentManager>(new EnvironmentManager(std::move(uploadService)));
	}
	void SetUploadService(std::shared_ptr<org::runtime::IUploadService> uploadService) { m_uploadService = std::move(uploadService); }

	void SetRequestReadbackFn(RequestReadbackFn fn) {
		m_requestReadback = std::move(fn);
	}
	void SetWorkServices(br::render::EnvironmentWorkServices services) {
		m_workServices = std::move(services);
	}
	// TextureFactory::SubmitBC6HCompressionJob: compresses a cached RGBA16F skybox for later launches.
	using Bc6hCompressorFn = std::function<bool(std::shared_ptr<TextureSourceData>, std::string,
		std::function<void(std::shared_ptr<TextureSourceData>)>)>;
	void SetBc6hCompressor(Bc6hCompressorFn fn) { m_bc6hCompressor = std::move(fn); }
	// On the render thread, when a cubemap prefiltered this session is replaced by its BC6H cache. The frame graph registers
	// the active environment's cubemaps when it is built and keeps the ones registered until it is rebuilt.
	using PrefilteredCubemapReplacedFn = std::function<void(const Environment*)>;
	void SetPrefilteredCubemapReplacedFn(PrefilteredCubemapReplacedFn fn) { m_prefilteredCubemapReplaced = std::move(fn); }

	// On the render thread, once a loaded source gave an environment its cubemaps.
	using EnvironmentLoadedFn = std::function<void(const Environment*)>;
	void SetEnvironmentLoadedFn(EnvironmentLoadedFn fn) { m_environmentLoaded = std::move(fn); }

	// Render thread. Destroying the environment removes it: its unfinished work is dropped, and its index is given out again once the
	// GPU is past the frames that read it.
	// blankCubemap: the sky it shows until its source has loaded. Without one its entry names no cubemap until then, and nothing may
	// sample its sky.
	std::unique_ptr<Environment> CreateEnvironment(std::wstring name, std::shared_ptr<org::PixelBuffer> blankCubemap);
	// Render thread: the index of an entry with these cubemaps and no diffuse light, for frames without an environment. The first call
	// makes it, and it stays.
	unsigned int GetBlankEnvironmentIndex(const std::shared_ptr<org::PixelBuffer>& cubemap,
		const std::shared_ptr<org::PixelBuffer>& prefilteredCubemap);

	void UpdateEnvironmentView(const Environment& environment) {
		m_environmentInfoBuffer->UpdateView(environment.GetEnvironmentBufferView(), &environment.m_environmentInfo);
	}

	// Loads the environment's cached cubemap, or its HDRI, through the texture pipeline;
	// conversion, prefiltering and SH run once it is resident.
	void SetFromHDRI(Environment* e, const std::filesystem::path& hdriPath);
	// Once per frame on the render thread, ahead of the environment job graph: gives environments the sources that finished loading.
	// A loaded texture's upload is only posted to the frame graph's upload pass, which runs after that job graph. Work reading the
	// texture is parked then and released one frame update later, by when the frame between them has recorded the upload.
	void ReleaseUploadedWork();
	~EnvironmentManager();

	std::shared_ptr<org::Resource> ProvideResource(org::ResourceIdentifier const& key) override;
	std::vector<org::ResourceIdentifier> GetSupportedKeys() override;
	std::vector<org::ResourceIdentifier> GetSupportedResolverKeys() override;
	std::shared_ptr<org::IResourceResolver> ProvideResolver(org::ResourceIdentifier const& key) override;

private:
	// useCache false: from the HDRI, whatever is cached.
	void LoadSource(Environment* e, const std::filesystem::path& hdriPath, bool useCache);
	explicit EnvironmentManager(std::shared_ptr<org::runtime::IUploadService> uploadService);
	std::shared_ptr<org::runtime::IUploadService> m_uploadService;
	std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::Resource>, org::ResourceIdentifier::Hasher> m_resources;
	std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::IResourceResolver>, org::ResourceIdentifier::Hasher> m_resolvers;

	std::shared_ptr<org::LazyDynamicStructuredBuffer<EnvironmentInfo>> m_environmentInfoBuffer;
	// Indexed like the info buffer and written by the SH pass alone. It holds kMaxEnvironmentSH from the start: a resize replays
	// the CPU shadow, which has zeros where the GPU wrote coefficients.
	static constexpr uint32_t kMaxEnvironmentSH = 64;
	std::shared_ptr<org::LazyDynamicStructuredBuffer<EnvironmentSH>> m_environmentSHBuffer;
	std::mutex m_environmentInfoBufferMutex; // Mutex for thread safety

	unsigned int m_skyboxResolution = 2048;
	// Reads a cached RGBA16F skybox and submits it to the GPU BC6H encoder, once (SubmitSkyboxCompression).
	std::future<void> m_skyboxCompression;
	Bc6hCompressorFn m_bc6hCompressor;
	PrefilteredCubemapReplacedFn m_prefilteredCubemapReplaced;
	EnvironmentLoadedFn m_environmentLoaded;
	unsigned int m_reflectionCubemapResolution = 512;

	// Queue ownership belongs to the renderer-scoped service. The environment
	// artifact producer only submits owned work requests into that service.
	br::render::EnvironmentWorkServices m_workServices;
	std::shared_ptr<std::mutex> m_environmentUpdateMutex = std::make_shared<std::mutex>(); // Mutex for thread safety
	// False once the manager is destroyed, guarded by *m_environmentUpdateMutex: completions check it before they touch the manager.
	std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
	// From ~Environment, on the render thread.
	void RemoveEnvironment(Environment& environment);
	// Info buffer views of removed environments that the GPU is done with; any thread adds, the render thread takes them back.
	struct ReturnedSlots {
		std::mutex mutex;
		std::vector<std::shared_ptr<org::BufferView>> views;
	};
	std::shared_ptr<ReturnedSlots> m_returnedSlots = std::make_shared<ReturnedSlots>();
	// A free index's view, with no diffuse light there: the coefficients of the environment that held it are cleared.
	std::shared_ptr<org::BufferView> AddEnvironmentSlot();
	std::shared_ptr<org::BufferView> m_blankSlot; // GetBlankEnvironmentIndex
	std::shared_ptr<org::PixelBuffer> m_blankCubemap;
	// Under *m_environmentUpdateMutex, on the render thread. cachedPrefiltered: the environment's BC6H prefiltered cubemap, loaded with its cached cubemap; null prefilters it.
	void ApplyEnvironmentSource(Environment* e, const std::wstring& cacheKey, const std::shared_ptr<TextureAsset>& source, bool cachedCubemap,
		const std::shared_ptr<TextureAsset>& cachedPrefiltered);
	// Under *m_environmentUpdateMutex: loads the BC6H prefiltered cubemap cache just written and swaps it in once resident.
	void LoadCompressedPrefilteredCubemap(const std::shared_ptr<EnvironmentLife>& life, std::uint64_t load, const std::filesystem::path& path);

	std::shared_ptr<org::ResourceGroup> m_workingEnvironmentCubemapGroup; // Temporary group for prefiltered cubemap generation
	std::shared_ptr<org::ResourceGroup> m_workingHDRIGroup; // Temporary group for prefiltered cubemap generation

	std::shared_ptr<org::ResourceGroup> m_environmentPrefilteredCubemapGroup;
	RequestReadbackFn m_requestReadback;
	std::vector<std::function<void()>> m_finishedLoads; // guarded by *m_environmentUpdateMutex, like the next two
	std::vector<std::function<void()>> m_workParkedForUpload;
	std::vector<std::function<void()>> m_workAwaitingFrameUpload;
	// What a load replaced in an environment, until the next frame's ReleaseUploadedWork. Loads are applied after the frame's uploads
	// are flushed: that frame still samples the old cubemap through the environment's entry, and is not submitted yet, so a release
	// now would not wait for it.
	std::vector<std::shared_ptr<TextureAsset>> m_replacedCubemaps;

	friend class Environment;
};
