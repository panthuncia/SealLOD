#include "Runtime/IO/ReadbackCaptureService.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstring>
#include <future>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "OpenRenderGraph/ExternalClient.h"
#include "OpenRenderGraph/Runtime.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "Render/RenderGraph/RenderGraphExtension.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"
#include "Resources/Resource.h"
#include "Resources/VersionedResource.h"
#include "Runtime/Device/DeviceManager.h"

namespace br {

namespace {

std::atomic<ReadbackCaptureService*> g_service{nullptr};

// Failed submissions of one after-graph request before it is answered as failed. A resource may get its backing some frames after
// the request.
constexpr uint32_t kMaxFailures = 64;

} // namespace

ReadbackCaptureService* GetReadbackCaptureService() { return g_service.load(std::memory_order_acquire); }

struct FrameReadbackCaptures::Request {
	std::shared_ptr<org::Resource> resource; // Null for a request by identifier: the site's pass supplies the resource.
	ReadbackCaptureCallback callback;
	ReadbackCaptureResult result;
	rhi::ResourcePtr readback; // The copy's destination, made when the copy is recorded.
	std::shared_ptr<org::Resource> readbackResource; // Or a destination the requester made (AwaitCopy).
	uint64_t totalBytes = 0;
	std::optional<uint32_t> fillAfter; // After-graph: every word of the buffer set to this after the copy.
	bool afterGraph = false;
	std::chrono::steady_clock::time_point asked = std::chrono::steady_clock::now();
	uint32_t submissions = 0; // after-graph: the submissions it went out in (a failed queued one is retried)
	uint32_t failures = 0; // after-graph: its submissions that failed. From the first on it goes out on its own.
	bool unrecordable = false; // RecordCapture could not copy it.
	std::shared_ptr<std::atomic<bool>> taken = std::make_shared<std::atomic<bool>>(false); // after a pass: ReadbackCaptureTaken
};

struct FrameReadbackCaptures::Site {
	std::string anchor;
	std::string passName;
	std::string identifier; // Set for a graph resource by identifier: each build looks it up in the graph being built.
	std::weak_ptr<org::Resource> resource; // Otherwise the resource itself.
	std::mutex mutex;
	std::vector<std::shared_ptr<Request>> pending;
	uint32_t preparedFrames = 0; // frames that took requests and were not submitted or dropped yet: they may give them back
	// Where a recording's copies go to wait for the frame's fence. Shared with the service.
	std::shared_ptr<std::mutex> recordedMutex;
	std::weak_ptr<std::vector<std::shared_ptr<Request>>> recorded;
};

namespace {

bool IsTexture(const org::Resource& resource) {
	return dynamic_cast<const org::PixelBuffer*>(&resource) != nullptr;
}

// Makes the readback buffer, fills the result's description and records the copy of `source` into it. False, with a log line, when
// there is nothing to copy or no buffer to copy to: the request is then answered as failed.
bool RecordCapture(rhi::CommandList& commands, rhi::ResourceHandle source, const org::Resource& resource,
	FrameReadbackCaptures::Request& request) {
	// The graph's device. Copies are recorded only by a graph that runs, so there is a runtime.
	auto device = org::Runtime::Current()->Device();
	auto& result = request.result;
	result.desc.resourceId = resource.GetGlobalResourceID();
	std::vector<rhi::CopyableFootprint> footprints;
	if (const auto* texture = dynamic_cast<const org::PixelBuffer*>(&resource)) {
		const uint32_t mips = (std::max)(1u, resource.GetMipLevels());
		const uint32_t slices = (std::max)(1u, resource.GetArraySize());
		footprints.resize(static_cast<size_t>(mips) * slices);
		rhi::FootprintRangeDesc range{};
		range.texture = source;
		range.mipCount = mips;
		range.arraySize = slices;
		range.planeCount = 1;
		const auto info = device.GetCopyableFootprints(range, footprints.data(), static_cast<uint32_t>(footprints.size()));
		request.totalBytes = info.totalBytes;
		result.desc.kind = ReadbackResourceKind::Texture;
		result.format = texture->GetFormat();
		result.width = texture->GetWidth();
		result.height = texture->GetHeight();
		result.depth = 1;
	} else {
		// Any buffer resource: a plain buffer or a dynamic one (DynamicStructuredBuffer is a BufferBase, not a Buffer).
		const auto* buffer = dynamic_cast<const org::BufferBase*>(&resource);
		request.totalBytes = buffer ? buffer->GetBufferSize() : 0;
		result.desc.kind = ReadbackResourceKind::Buffer;
	}
	if (request.totalBytes == 0) {
		spdlog::warn("ReadbackCapture: '{}' has no bytes to copy", resource.GetName());
		return false;
	}

	rhi::ResourceDesc desc{};
	desc.type = rhi::ResourceType::Buffer;
	desc.contentLifetime = rhi::ContentLifetime::Transient;
	desc.heapType = rhi::HeapType::Readback;
	desc.buffer.sizeBytes = request.totalBytes;
	desc.debugName = "ReadbackCapture";
	if (rhi::Failed(device.CreateCommittedResource(desc, request.readback))) {
		spdlog::error("ReadbackCapture: could not create a {} byte readback buffer", request.totalBytes);
		return false;
	}
	const auto destination = request.readback->GetHandle();
	if (result.desc.kind == ReadbackResourceKind::Texture) {
		const uint32_t mips = (std::max)(1u, resource.GetMipLevels());
		for (size_t index = 0; index < footprints.size(); ++index) {
			rhi::BufferTextureCopyFootprint region{};
			region.texture = source;
			region.buffer = destination;
			region.mip = static_cast<uint32_t>(index % mips);
			region.arraySlice = static_cast<uint32_t>(index / mips);
			region.footprint = footprints[index];
			commands.CopyTextureToBuffer(region);
		}
	} else {
		commands.CopyBufferRegion(destination, 0, source, 0, request.totalBytes);
	}
	result.layouts = std::move(footprints);
	return true;
}

// Copies the resource after its anchor, for each request waiting on the site this frame.
struct CaptureBindings {
	org::ResourceBindingToken source{};
	std::shared_ptr<FrameReadbackCaptures::Site> site;
	std::shared_ptr<org::Resource> resource;
	// A versioned resource (or another resolver) instead of `resource`: each preparation copies the version it binds.
	std::shared_ptr<org::IResourceResolver> resolver;
};

// The requests a frame's preparation took from its site. Preparation runs on the render thread one frame at a time, so every
// site of a frame takes the requests made before that frame, and a capture's targets all come from one frame. Taking them in
// Record instead raced with the submission thread, which records the previous frame while the render thread runs on: one
// capture could read some targets from frame N and the rest from N+1. Requests a frame did not record go back to the site.
struct TakenCaptures {
	std::weak_ptr<FrameReadbackCaptures::Site> site;
	std::vector<std::shared_ptr<FrameReadbackCaptures::Request>> requests;
	~TakenCaptures() {
		if (auto owner = site.lock()) {
			std::scoped_lock lock(owner->mutex);
			--owner->preparedFrames;
			for (const auto& request : requests) request->taken->store(false, std::memory_order_release);
			owner->pending.insert(owner->pending.begin(), requests.begin(), requests.end());
		}
	}
};

struct CaptureFrameData {
	std::shared_ptr<TakenCaptures> taken;
	std::shared_ptr<org::Resource> resource;  // describes what is copied; every version has the same shape class
};

class ReadbackCapturePass : public org::TypedRenderGraphPass<ReadbackCapturePass, CaptureFrameData, CaptureBindings> {
public:
	ReadbackCapturePass(std::shared_ptr<FrameReadbackCaptures::Site> site, std::shared_ptr<org::Resource> resource,
		std::shared_ptr<org::IResourceResolver> resolver)
		: m_site(std::move(site)), m_resource(std::move(resource)), m_resolver(std::move(resolver)) {}

	CaptureBindings Declare(org::PassBuilder& builder) {
		if (m_resolver) return {builder.CopySource(org::ResourceResolverAndRange(*m_resolver)), m_site, m_resource, m_resolver};
		return {builder.CopySource(m_resource), m_site, m_resource, nullptr};
	}

	CaptureFrameData Prepare(const CaptureBindings& bindings, const org::PassPrepareContext&) {
		auto& site = *bindings.site;
		std::scoped_lock lock(site.mutex);
		if (site.pending.empty()) return {};
		auto taken = std::make_shared<TakenCaptures>();
		taken->site = bindings.site;
		++site.preparedFrames;
		taken->requests.swap(site.pending);
		for (const auto& request : taken->requests) request->taken->store(true, std::memory_order_release);
		auto resource = bindings.resource;
		if (bindings.resolver)
			if (auto current = bindings.resolver->Resolve(); !current.empty() && current.front()) resource = std::move(current.front());
		return {std::move(taken), std::move(resource)};
	}

	static void Record(const CaptureBindings& bindings, const CaptureFrameData& frame, org::PassRecordContext& recording) {
		if (!frame.taken || frame.taken->requests.empty()) return;
		auto& site = *bindings.site;
		const auto source = recording.Resolve(bindings.source).GetHandle();
		std::vector<std::shared_ptr<FrameReadbackCaptures::Request>> taken;
		taken.swap(frame.taken->requests);
		for (auto& request : taken)
			request->unrecordable = !RecordCapture(recording.Commands(), source, *frame.resource, *request);
		auto list = site.recorded.lock();
		if (!list || !site.recordedMutex) return;
		std::scoped_lock lock(*site.recordedMutex);
		for (auto& request : taken) list->push_back(std::move(request));
	}

private:
	std::shared_ptr<FrameReadbackCaptures::Site> m_site;
	std::shared_ptr<org::Resource> m_resource;
	std::shared_ptr<org::IResourceResolver> m_resolver;
};

// The versioned resource of the graph whose current version is `resource`, or null. Its passes declare the versioned resource,
// so a copy declares it too: the version alone would be another resource to the graph, with barriers of its own.
std::shared_ptr<org::IResourceResolver> VersionedOwnerOf(const org::RenderGraph& graph, const org::Resource& resource) {
	for (const auto& [id, resolver] : graph._resolverMap) {
		const auto* versioned = dynamic_cast<const org::IVersionedResource*>(resolver.get());
		if (!versioned || versioned->LateBound()) continue;
		if (const auto version = versioned->SelectVersion(nullptr); version && version->resource.get() == &resource) return resolver;
	}
	return nullptr;
}

} // namespace

class ReadbackCaptureExtension final : public org::IRenderGraphExtension {
public:
	ReadbackCaptureExtension(FrameReadbackCaptures& owner, FrameReadbackCaptures::ResourceLookup lookup) : m_owner(owner), m_lookup(std::move(lookup)) {}

	void GatherStructuralPasses(org::RenderGraph& graph, std::vector<org::ExternalPassDesc>& out) override {
		std::vector<std::shared_ptr<FrameReadbackCaptures::Site>> sites;
		{
			std::scoped_lock lock(m_owner.m_mutex);
			for (auto it = m_owner.m_sites.begin(); it != m_owner.m_sites.end();) {
				// A site of a resource goes into a new graph only for requests that wait. The graph that runs holds the resource, so
				// one of an older graph is still alive here: with a copy in each new graph it would stay so for ever.
				if (it->second->identifier.empty() && !Waiting(*it->second)) it = m_owner.m_sites.erase(it);
				else sites.push_back((it++)->second);
			}
		}
		for (const auto& site : sites) {
			// A before-anchor's copy takes the last priority, so every pass the graph can order ahead of the anchor runs first. It
			// joins only the graph that builds its anchor: placed before nothing, it would belong to no frame epoch.
			const bool before = site->anchor.starts_with(kReadbackBeforePrefix);
			if (before && !graph.FindPassBuilder(site->anchor.substr(kReadbackBeforePrefix.size()))) continue;
			auto resource = site->identifier.empty() ? site->resource.lock() : m_lookup ? m_lookup(site->identifier) : nullptr;
			if (!resource && !site->identifier.empty()) resource = graph.RequestCurrentResource(org::ResourceIdentifier{site->identifier}, true);
			if (!resource) continue;
			auto resolver = VersionedOwnerOf(graph, *resource);
			out.push_back(org::ExternalPassDesc::Render(site->passName, std::make_shared<ReadbackCapturePass>(site, std::move(resource), std::move(resolver)))
				.At(before ? org::ExternalInsertPoint::Before(site->anchor.substr(kReadbackBeforePrefix.size()), INT_MAX - 1)
					: org::ExternalInsertPoint::After(site->anchor)));
		}
	}

private:
	static bool Waiting(FrameReadbackCaptures::Site& site) {
		std::scoped_lock lock(site.mutex);
		return !site.pending.empty() || site.preparedFrames != 0;
	}

	FrameReadbackCaptures& m_owner;
	FrameReadbackCaptures::ResourceLookup m_lookup;
};

FrameReadbackCaptures::FrameReadbackCaptures()
	: m_recordedThisFrame(std::make_shared<std::vector<std::shared_ptr<Request>>>()) {
	g_service.store(this, std::memory_order_release);
}

FrameReadbackCaptures::~FrameReadbackCaptures() {
	ReadbackCaptureService* expected = this;
	g_service.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

namespace {
// The site recordings append to. One mutex for every site: recordings of different sites can run in parallel.
std::shared_ptr<std::mutex> RecordedMutex() {
	static const auto mutex = std::make_shared<std::mutex>();
	return mutex;
}
} // namespace

void FrameReadbackCaptures::RequestReadbackCapture(const std::string& passName, org::Resource* resource, const org::RangeSpec& range,
	ReadbackCaptureCallback callback, org::QueueKind) {
	if (!resource || !callback) return;
	auto request = std::make_shared<Request>();
	request->resource = resource->shared_from_this();
	request->callback = std::move(callback);
	request->result.desc.range = range;
	request->result.desc.kind = IsTexture(*resource) ? ReadbackResourceKind::Texture : ReadbackResourceKind::Buffer;
	request->result.desc.resourceId = resource->GetGlobalResourceID();

	std::scoped_lock lock(m_mutex);
	if (!m_accepting) return;
	if (passName == kReadbackAfterGraph) {
		request->afterGraph = true;
		m_afterGraph.push_back(std::move(request));
		return;
	}
	auto shared = request->resource;
	AddPendingLocked(passName, "#" + std::to_string(resource->GetGlobalResourceID()), {}, shared, std::move(request));
}

void FrameReadbackCaptures::RequestReadbackAndFillAfterGraph(org::Resource* buffer, uint32_t word, ReadbackCaptureCallback callback) {
	if (!buffer || !callback) return;
	auto request = std::make_shared<Request>();
	request->resource = buffer->shared_from_this();
	request->callback = std::move(callback);
	request->result.desc.kind = ReadbackResourceKind::Buffer;
	request->result.desc.resourceId = buffer->GetGlobalResourceID();
	request->fillAfter = word;
	request->afterGraph = true;
	const bool texture = IsTexture(*buffer);
	if (texture) spdlog::error("ReadbackCapture: '{}' is a texture, which cannot be filled with a word", buffer->GetName());
	std::scoped_lock lock(m_mutex);
	if (m_accepting) (texture ? m_failed : m_afterGraph).push_back(std::move(request));
}

rhi::ResourceHandle FrameReadbackCaptures::FillSourceFor(uint32_t word, uint64_t bytes) {
	auto& source = m_fillSources[word];
	if (source.buffer && source.bytes >= bytes) return source.buffer->GetHandle();
	if (source.buffer) m_retiredFillSources.push_back(std::move(source.buffer));
	const uint64_t size = (std::max<uint64_t>)(bytes, 2u * source.bytes);
	auto device = DeviceManager::GetInstance().GetDevice();
	rhi::ResourceDesc desc{};
	desc.type = rhi::ResourceType::Buffer;
	desc.contentLifetime = rhi::ContentLifetime::Static;
	desc.heapType = rhi::HeapType::Upload;
	desc.buffer.sizeBytes = size;
	desc.debugName = "ReadbackCaptureFill";
	rhi::ResourcePtr buffer;
	if (rhi::Failed(device.CreateCommittedResource(desc, buffer))) return {};
	void* mapped = nullptr;
	buffer->Map(&mapped);
	if (!mapped) return {};
	auto* words = static_cast<uint32_t*>(mapped);
	for (uint64_t i = 0; i < size / sizeof(uint32_t); ++i) words[i] = word;
	buffer->Unmap(0, size);
	source.buffer = std::move(buffer);
	source.bytes = size;
	return source.buffer->GetHandle();
}

ReadbackCaptureTaken FrameReadbackCaptures::RequestGraphResourceCapture(const std::string& passName, const std::string& resourceIdentifier,
	const org::RangeSpec& range, ReadbackCaptureCallback callback) {
	if (resourceIdentifier.empty() || !callback || passName == kReadbackAfterGraph) return nullptr;
	auto request = std::make_shared<Request>();
	request->callback = std::move(callback);
	request->result.desc.range = range;
	std::scoped_lock lock(m_mutex);
	if (!m_accepting) return nullptr;
	return AddPendingLocked(passName, resourceIdentifier, resourceIdentifier, nullptr, std::move(request));
}

ReadbackCaptureTaken FrameReadbackCaptures::AddPendingLocked(const std::string& passName, std::string key, std::string identifier,
	const std::shared_ptr<org::Resource>& resource, std::shared_ptr<Request> request) {
	auto& site = m_sites[std::make_pair(passName, key)];
	if (!site || (site->identifier.empty() && site->resource.expired())) {
		site = std::make_shared<Site>();
		site->anchor = passName;
		site->identifier = std::move(identifier);
		site->resource = resource;
		site->passName = "ReadbackCapture::" + passName + "::" + key;
		site->recordedMutex = RecordedMutex();
		site->recorded = m_recordedThisFrame;
		m_rebuildRequested = true;
		spdlog::info("ReadbackCapture: adding a copy of '{}' at '{}'; the frame graph rebuilds once",
			resource ? resource->GetName() : key, passName);
	}
	ReadbackCaptureTaken taken = request->taken;
	std::scoped_lock siteLock(site->mutex);
	site->pending.push_back(std::move(request));
	return taken;
}

std::unique_ptr<org::IRenderGraphExtension> FrameReadbackCaptures::CreateExtension(ResourceLookup lookup) {
	return std::make_unique<ReadbackCaptureExtension>(*this, std::move(lookup));
}

size_t FrameReadbackCaptures::SiteCount() {
	std::scoped_lock lock(m_mutex);
	return m_sites.size();
}

bool FrameReadbackCaptures::ConsumeRebuildRequest() {
	std::scoped_lock lock(m_mutex);
	return std::exchange(m_rebuildRequested, false);
}

void FrameReadbackCaptures::RetryAfterGraphLocked(std::shared_ptr<Request> request, const char* reason) {
	if (!m_accepting) return;
	const auto name = request->resource ? request->resource->GetName() : std::string("?");
	if (++request->failures >= kMaxFailures) {
		spdlog::error("ReadbackCapture: the after-graph capture of '{}' failed {} times, giving up: {}", name, request->failures, reason);
		m_failed.push_back(std::move(request));
		return;
	}
	if (request->failures == 1)
		spdlog::error("ReadbackCapture: the after-graph capture of '{}' failed, retrying from the next frame on: {}", name, reason);
	m_afterGraph.push_back(std::move(request));
}

void FrameReadbackCaptures::SubmitCopies(org::ExternalClient& client, uint32_t queueSlot,
	const std::vector<std::shared_ptr<Request>>& requests, bool repeated) {
	// A buffer that is filled after its copy arrives and leaves as a copy destination, and is a source in between.
	std::vector<org::Resource*> filled, copied;
	for (const auto& request : requests) {
		auto& list = request->fillAfter ? filled : copied;
		if (std::ranges::find(list, request->resource.get()) == list.end()) list.push_back(request->resource.get());
	}
	std::erase_if(copied, [&](org::Resource* resource) { return std::ranges::find(filled, resource) != filled.end(); });
	std::vector<org::ExternalClient::Access> accesses;
	for (auto* resource : copied) accesses.push_back(org::ExternalClient::Access::CopySource(*resource));
	for (auto* resource : filled) accesses.push_back(org::ExternalClient::Access::CopyDestination(*resource));
	const auto turnFilled = [&](rhi::CommandList& list, rhi::ResourceAccessType before, rhi::ResourceAccessType after) {
		if (filled.empty()) return;
		std::vector<rhi::BufferBarrier> barriers;
		for (auto* resource : filled) {
			rhi::BufferBarrier barrier{};
			barrier.buffer = resource->GetAPIResource().GetHandle();
			barrier.beforeSync = barrier.afterSync = rhi::ResourceSyncState::Copy;
			barrier.beforeAccess = before;
			barrier.afterAccess = after;
			barriers.push_back(barrier);
		}
		rhi::BarrierBatch batch{};
		batch.buffers = {barriers.data(), static_cast<uint32_t>(barriers.size())};
		list.Barriers(batch);
	};
	const auto signal = client.Submit(queueSlot, accesses, [&](rhi::CommandList& list) {
		turnFilled(list, rhi::ResourceAccessType::CopyDest, rhi::ResourceAccessType::CopySource);
		for (const auto& request : requests)
			request->unrecordable = !RecordCapture(list, request->resource->GetAPIResource().GetHandle(), *request->resource, *request);
		turnFilled(list, rhi::ResourceAccessType::CopySource, rhi::ResourceAccessType::CopyDest);
		// The fills go with the copies they follow, so a submission that fails loses no words.
		for (const auto& request : requests) {
			if (!request->fillAfter || request->unrecordable) continue;
			const auto source = FillSourceFor(*request->fillAfter, request->totalBytes);
			if (!source.valid()) {
				spdlog::error("ReadbackCapture: no fill source for {} bytes; '{}' is not reset", request->totalBytes, request->resource->GetName());
				continue;
			}
			list.CopyBufferRegion(request->resource->GetAPIResource().GetHandle(), 0, source, 0, request->totalBytes);
		}
	}, {}, std::make_shared<std::vector<std::shared_ptr<Request>>>(requests), {}, repeated);
	std::scoped_lock lock(m_mutex);
	for (const auto& request : requests) {
		if (request->unrecordable) {
			m_failed.push_back(request);
			continue;
		}
		++request->submissions;
		m_inFlight.push_back({signal.timeline, signal.value, request, {}, signal.failed});
	}
}

void FrameReadbackCaptures::SubmitAfterGraph(org::ExternalClient& client, uint32_t queueSlot) {
	std::vector<std::shared_ptr<Request>> requests;
	{
		std::scoped_lock lock(m_mutex);
		if (m_afterGraph.empty()) return;
		requests.swap(m_afterGraph);
	}
	// The copies, and the fills that follow them, go out as one submission. When it fails, each request goes out on its own, so one
	// that cannot be copied holds back no other. One that failed before goes on its own from the start.
	std::vector<std::shared_ptr<Request>> together, alone;
	for (auto& request : requests) (request->failures ? alone : together).push_back(std::move(request));
	if (!together.empty()) {
		try {
			SubmitCopies(client, queueSlot, together, true);
		} catch (const std::exception&) {
			// The reason shows again below, with the request that has it.
			alone.insert(alone.end(), together.begin(), together.end());
		}
	}
	for (auto& request : alone) {
		try {
			SubmitCopies(client, queueSlot, {request}, false);
		} catch (const org::ExternalClient::ResourceMoving&) {
			// A move is short: the next frame's submission finds the resource where it went.
			std::scoped_lock lock(m_mutex);
			if (m_accepting) m_afterGraph.push_back(std::move(request));
		} catch (const std::exception& error) {
			std::scoped_lock lock(m_mutex);
			RetryAfterGraphLocked(std::move(request), error.what());
		}
	}
}

void FrameReadbackCaptures::NoteFrameSubmitted(rhi::Timeline frameFence, uint64_t value) {
	std::vector<std::shared_ptr<Request>> recorded;
	{
		std::scoped_lock recordedLock(*RecordedMutex());
		recorded.swap(*m_recordedThisFrame);
	}
	if (recorded.empty()) return;
	std::scoped_lock lock(m_mutex);
	for (auto& request : recorded) {
		if (request->unrecordable) m_failed.push_back(std::move(request));
		else m_inFlight.push_back({frameFence, value, std::move(request)});
	}
}

void FrameReadbackCaptures::ProcessCompleted() {
	std::vector<std::shared_ptr<Request>> completed, failed;
	{
		std::scoped_lock lock(m_mutex);
		// After-graph copies signal the graph's external client timeline, which goes with the graph. A rebuild does not wait for
		// the GPU, so a copy can still be in flight when its graph retires. The runtime answers a point on a destroyed timeline
		// as reached (the client waited for it first), where the timeline itself would be a stale handle.
		auto* runtime = org::Runtime::Current();
		for (auto it = m_inFlight.begin(); it != m_inFlight.end();) {
			const bool reached = runtime ? runtime->Reached({it->timeline, it->value})
				: it->timeline.GetCompletedValue() >= it->value;
			if (reached && it->failed && it->failed->load(std::memory_order_acquire)) {
				// Queued behind the submission thread and failed there: retried next frame, as a throw is.
				RetryAfterGraphLocked(std::move(it->request), "its queued submission failed");
				it = m_inFlight.erase(it);
			} else if (reached) {
				completed.push_back(std::move(it->request));
				it = m_inFlight.erase(it);
			} else {
				++it;
			}
		}
		failed.swap(m_failed);
	}
	// A capture of large planes (a 2560x1600 RGBA32F plane is 65 MB) copied here took the render thread about 0.6 s per capture
	// and held back every answer behind it; above this size the copy runs on a worker.
	constexpr uint64_t kWorkerCopyBytes = 4ull << 20;
	const auto unmap = [](Request& request) {
		if (request.readbackResource) {
			request.readbackResource->GetAPIResource().Unmap(0, 0);
			request.readbackResource.reset();
		} else if (request.readback) {
			request.readback->Unmap(0, 0);
			request.readback.Reset();
		}
	};
	const auto answer = [](Request& request) {
		try {
			request.callback(std::move(request.result));
		} catch (const std::exception& error) {
			spdlog::error("ReadbackCapture: a callback threw: {}", error.what());
		}
	};
	for (auto& request : failed) {
		request->readback.Reset();
		request->result.layouts.clear();
		request->result.data.clear();
		request->result.failed = true;
		answer(*request);
	}
	std::vector<std::shared_ptr<Request>> copied;
	{
		std::scoped_lock lock(m_mutex);
		for (auto it = m_copying.begin(); it != m_copying.end();) {
			if (it->copy.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
				++it;
				continue;
			}
			copied.push_back(std::move(it->request));
			it = m_copying.erase(it);
		}
	}
	for (auto& request : copied) {
		unmap(*request);
		answer(*request);
	}
	for (auto& request : completed) {
		// A prompt answer comes a frame or three after the request. A slow one was held back by the GPU, the submission thread or
		// frames that did not run. Its contents are as old as its copy.
		if (request->afterGraph) {
			const double waitedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - request->asked).count();
			if (waitedMs > 500.0)
				spdlog::warn("ReadbackCapture: an after-graph capture of '{}' answered {:.0f} ms after its request ({} submission(s))",
					request->resource ? request->resource->GetName() : std::string("?"), waitedMs, request->submissions);
		}
		void* mapped = nullptr;
		if (request->readbackResource) request->readbackResource->GetAPIResource().Map(&mapped);
		else if (request->readback) request->readback->Map(&mapped);
		if (mapped && request->totalBytes >= kWorkerCopyBytes) {
			auto copy = std::async(std::launch::async, [request, mapped]() {
				request->result.data.resize(request->totalBytes);
				std::memcpy(request->result.data.data(), mapped, request->totalBytes);
			});
			std::scoped_lock lock(m_mutex);
			m_copying.push_back({ request, std::move(copy) });
			continue;
		}
		request->result.data.resize(request->totalBytes);
		if (mapped) std::memcpy(request->result.data.data(), mapped, request->totalBytes);
		if (mapped) {
			unmap(*request);
		} else {
			request->readbackResource.reset();
			request->readback.Reset();
		}
		answer(*request);
	}
}

void FrameReadbackCaptures::AwaitCopy(std::shared_ptr<rhi::TimelinePtr> timeline, uint64_t value, std::shared_ptr<org::Resource> readback,
	uint64_t totalBytes, ReadbackCaptureResult result, ReadbackCaptureCallback callback) {
	if (!timeline || !readback || !callback) return;
	auto request = std::make_shared<Request>();
	request->resource = readback;
	request->readbackResource = std::move(readback);
	request->totalBytes = totalBytes;
	request->result = std::move(result);
	request->callback = std::move(callback);
	std::scoped_lock lock(m_mutex);
	if (!m_accepting) return;
	const auto handle = timeline->Get();
	m_inFlight.push_back({handle, value, std::move(request), std::move(timeline)});
}

void FrameReadbackCaptures::Shutdown() {
	std::scoped_lock lock(m_mutex);
	m_accepting = false;
	m_afterGraph.clear();
	m_failed.clear();
	m_inFlight.clear();
	for (auto& [key, site] : m_sites) {
		std::scoped_lock siteLock(site->mutex);
		site->pending.clear();
	}
	m_sites.clear();
	std::scoped_lock recordedLock(*RecordedMutex());
	m_recordedThisFrame->clear();
}

} // namespace br
