#include "VirtualGeometry/GeometryStorage/CLodDiskStreaming.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <numeric>
#include <span>

#include <spdlog/spdlog.h>
#include <tracy/Tracy.hpp>

#include <BasicRenderer/Assets/CachePack.h>
#include <BasicRenderer/Assets/Import/CLodCache.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <BasicTelemetry/Telemetry.h>

namespace br::render {

namespace {

uint64_t CLodIoNowNs() {
	using Clock = std::chrono::steady_clock;
	return static_cast<uint64_t>(
		std::chrono::duration_cast<std::chrono::nanoseconds>(
			Clock::now().time_since_epoch()).count());
}

uint32_t CLodIoAdmissionTarget() {
	static const uint32_t target = [] {
		// A group counts against this until its GPU copy completes, not just
		// until its read does: about 150 ms on SaveLab (a 23 ms read, then
		// about 3.6 frames to residency). Throughput is this depth over that
		// latency, so it was the limit: the old max(blocking threads x 192, 384)
		// = 768 left requests a median 0.96 s in the CPU queue, and 1536 or 2048
		// cut r100 visual stability by 0.6 s (2048 is where it levels off).
		uint32_t result = 2048u;
		char* value = nullptr;
		size_t length = 0u;
		if (_dupenv_s(&value, &length, "SARP_CLOD_IO_ADMISSION_DEPTH") == 0 &&
			value != nullptr) {
			char* end = nullptr;
			const unsigned long parsed = std::strtoul(value, &end, 10);
			if (end != value && parsed > 0u) {
				result = std::clamp<uint32_t>(
					static_cast<uint32_t>(parsed), 1u, 2048u);
			}
		}
		std::free(value);
		return result;
	}();
	return target;
}

// The most requests one dispatch hands to I/O tasks; the admission depth still bounds what is in flight. It was a fixed
// 128 (twice a pass), which held dispatch near 256 groups a pass whatever the request budget.
uint32_t CLodIoDispatchLimit() {
	static const uint32_t limit = [] {
		uint32_t result = 2048u;
		char* value = nullptr;
		size_t length = 0u;
		if (_dupenv_s(&value, &length, "SARP_CLOD_IO_DISPATCH_LIMIT") == 0 && value != nullptr) {
			char* end = nullptr;
			const unsigned long parsed = std::strtoul(value, &end, 10);
			if (end != value && parsed > 0u) {
				result = std::clamp<uint32_t>(static_cast<uint32_t>(parsed), 1u, 2048u);
			}
		}
		std::free(value);
		return result;
	}();
	return limit;
}

uint32_t CLodIoTaskBatchSize() {
	static const uint32_t batchSize = [] {
		// Most cached/mapped reads complete in microseconds. Grouping a few
		// requests amortizes generic scheduler and completion-publication costs.
		uint32_t result = 8u;
		char* value = nullptr;
		size_t length = 0u;
		if (_dupenv_s(&value, &length, "SARP_CLOD_IO_TASK_BATCH_SIZE") == 0 &&
			value != nullptr) {
			char* end = nullptr;
			const unsigned long parsed = std::strtoul(value, &end, 10);
			if (end != value && parsed > 0u) {
				result = std::clamp<uint32_t>(
					static_cast<uint32_t>(parsed), 1u, 32u);
			}
		}
		std::free(value);
		return result;
	}();
	return batchSize;
}

// A group's pages read into memory through the file-read service (BasicRenderer: DirectStorage's system-memory queue), when
// the memory-mapped reads failed. None when it was not attempted (there is no service, it cannot read into memory, or there is
// no container path); otherwise whether it loaded, with the reason in outMessage when it did not. Pages are read one after
// another in group order, skipping those that need no fetch; the first failed read ends the group.
std::optional<bool> TryLoadPagesIntoMemoryThroughFileReads(
	org::modules::IFileReadService* fileReads,
	const std::wstring& containerPath,
	std::span<const ClusterLODGroupDiskLocator> pageDiskLocators,
	std::span<const uint32_t> meshPageIndices,
	const std::vector<bool>& segmentNeedsFetch,
	CLodCache::LoadedGroupPayload& payload,
	std::string& outMessage) {
	if (fileReads == nullptr || !fileReads->CanReadToMemory()) {
		return std::nullopt;
	}
	if (containerPath.empty()) {
		return std::nullopt;
	}
	outMessage.clear();
	if (!fileReads->CanReadToMemory()) {
		outMessage = "DirectStorage system-memory queue unavailable";
		return false;
	}
	payload.pageBlobs.assign(meshPageIndices.size(), {});
	std::vector<org::modules::FileMemoryReadRegion> regions;
	regions.reserve(meshPageIndices.size());
	for (uint32_t pageOffset = 0; pageOffset < static_cast<uint32_t>(meshPageIndices.size()); ++pageOffset) {
		if (!segmentNeedsFetch.empty() &&
			pageOffset < static_cast<uint32_t>(segmentNeedsFetch.size()) &&
			!segmentNeedsFetch[pageOffset]) {
			continue;
		}
		const uint32_t meshPageIndex = meshPageIndices[pageOffset];
		if (meshPageIndex >= pageDiskLocators.size()) {
			return false;
		}
		const ClusterLODGroupDiskLocator& locator = pageDiskLocators[meshPageIndex];
		regions.push_back({ locator.blobOffset, locator.blobSizeBytes, &payload.pageBlobs[pageOffset] });
	}
	std::string readMessage;
	if (!fileReads->ReadToMemory(containerPath, regions, &readMessage)) {
		outMessage = readMessage.empty() ? "DirectStorage CLod page read failed" : readMessage;
		return false;
	}
	outMessage = "loaded selected CLod mesh pages through DirectStorage";
	return true;
}

}

CLodDiskStreamingPipeline::CLodDiskStreamingPipeline(ICLodDiskStreamingStorage& storage, rhi::Device device, org::modules::IFileReadService* fileReads)
	: m_storage(storage)
	, m_clodFileReads(fileReads) {
	if (device) {
		auto result = device.CreateTimeline(
			m_clodDirectStorageCompletionFencePtr,
			0,
			"CLodDirectStorageCompletionFence");
		if (result == rhi::Result::Ok && m_clodDirectStorageCompletionFencePtr) {
			m_clodDirectStorageCompletionFenceHandle = m_clodDirectStorageCompletionFencePtr.Get();
		}
	}
}

void CLodDiskStreamingPipeline::Invalidate() {
	std::vector<org::modules::FileReadTicket> pendingDirectStorageUploads;
	pendingDirectStorageUploads.reserve(m_clodPendingDirectStorageUploads.size());
	for (const auto& pendingUpload : m_clodPendingDirectStorageUploads) {
		if (pendingUpload.uploadTicket.IsValid()) {
			pendingDirectStorageUploads.push_back(pendingUpload.uploadTicket);
		}
	}
	if (!pendingDirectStorageUploads.empty() && m_clodFileReads != nullptr) {
		std::string waitMessage;
		if (!m_clodFileReads->Wait(pendingDirectStorageUploads, &waitMessage) && !waitMessage.empty()) {
			spdlog::warn("CLod streaming: DirectStorage invalidate wait reported '{}'", waitMessage);
		}
		m_clodPendingDirectStorageUploads.clear();
	}
	m_clodPendingDirectStorageLaunches.clear();

	// Bump generation so in-flight IO tasks produce stale results that will be rejected.
	m_clodDiskStreamingGeneration.fetch_add(1, std::memory_order_release);

	{
		std::lock_guard<std::mutex> lock(m_clodDiskStreamingMutex);
		m_clodDiskStreamingRequests.clear();
		m_clodDiskStreamingQueuedGroups.clear();
	}
	{
		std::lock_guard<std::mutex> lock(m_clodDiskStreamingResultsMutex);
		m_clodDiskStreamingResults.clear();
		m_clodDiskStreamingCompletions.clear();
	}
}

void CLodDiskStreamingPipeline::DispatchBatch() {
	// Drain up to CLodIoDispatchLimit() highest-priority requests from the pending queue.
	std::vector<CLodDiskStreamingRequest> batch;
	{
		std::lock_guard<std::mutex> lock(m_clodDiskStreamingMutex);
		if (m_clodDiskStreamingRequests.empty()) {
			return;
		}

		const uint32_t queuedRequestCount = static_cast<uint32_t>(m_clodDiskStreamingRequests.size());
		const uint32_t queuedOrInFlightCount = static_cast<uint32_t>(m_clodDiskStreamingQueuedGroups.size());
		const uint32_t dispatchedOrInFlightCount =
			queuedOrInFlightCount > queuedRequestCount ? queuedOrInFlightCount - queuedRequestCount : 0u;
		const uint32_t adaptiveDispatchedTarget = CLodIoAdmissionTarget();
		if (dispatchedOrInFlightCount >= adaptiveDispatchedTarget) {
			return;
		}

		// Sort so highest-priority requests are at the back.
		std::sort(m_clodDiskStreamingRequests.begin(), m_clodDiskStreamingRequests.end(),
			[](const CLodDiskStreamingRequest& a, const CLodDiskStreamingRequest& b) {
				return a.priority < b.priority;
			});

		const uint32_t dispatchHeadroom = adaptiveDispatchedTarget - dispatchedOrInFlightCount;
		const uint32_t toDrain = std::min<uint32_t>(
			std::min<uint32_t>(CLodIoDispatchLimit(), dispatchHeadroom),
			static_cast<uint32_t>(m_clodDiskStreamingRequests.size()));
		if (toDrain == 0u) {
			return;
		}
		// Take from the back (highest priority).
		batch.reserve(toDrain);
		for (uint32_t i = 0; i < toDrain; ++i) {
			batch.push_back(std::move(m_clodDiskStreamingRequests[m_clodDiskStreamingRequests.size() - 1 - i]));
		}
		m_clodDiskStreamingRequests.resize(m_clodDiskStreamingRequests.size() - toDrain);
	}

	// Dispatch small request batches to amortize scheduler, result-lock, and
	// wake-up overhead. Requests are still ordered by coordinator priority
	// before admission, and the bounded batch size limits head-of-line delay.
	auto& scheduler = TaskSchedulerManager::GetInstance();
	const uint32_t taskBatchSize = CLodIoTaskBatchSize();
	for (size_t batchBegin = 0; batchBegin < batch.size(); batchBegin += taskBatchSize) {
		const size_t batchEnd = std::min(
			batchBegin + static_cast<size_t>(taskBatchSize), batch.size());
		std::vector<CLodDiskStreamingRequest> taskRequests;
		taskRequests.reserve(batchEnd - batchBegin);
		for (size_t requestIndex = batchBegin; requestIndex < batchEnd; ++requestIndex) {
			taskRequests.push_back(std::move(batch[requestIndex]));
		}
		scheduler.Submit(TaskLane::Streaming, TaskDomain::GeometryStreaming, "CLodDiskStreaming",
			[this, requests = std::move(taskRequests)]() mutable {
			std::vector<CLodDiskStreamingResult> completedResults;
			completedResults.reserve(requests.size());
			for (auto& request : requests) {
			CLodDiskStreamingResult result{};
			result.ioTaskQueuedNs = request.ioTaskQueuedNs;
			result.ioTaskStartedNs = CLodIoNowNs();
			result.groupGlobalIndex = request.groupGlobalIndex;
			result.cacheSource = request.cacheSource;
			result.segmentNeedsFetch = request.segmentNeedsFetch;
			result.meshPageIndices = request.meshPageIndices;
			result.generation = request.generation;
			const auto sharedState = request.sharedState;
			const auto* pageDiskLocators = sharedState != nullptr ? &sharedState->pageDiskLocators : nullptr;
			const uint32_t locatorCount = pageDiskLocators != nullptr ? static_cast<uint32_t>(pageDiskLocators->size()) : 0u;

			{
				ZoneScopedN("CLodDiskStreaming::ValidateInputs");
				if (pageDiskLocators == nullptr ||
					pageDiskLocators->empty() ||
					std::any_of(request.meshPageIndices.begin(), request.meshPageIndices.end(), [locatorCount](uint32_t pageIndex) { return pageIndex >= locatorCount; })) {
					result.success = false;
					result.ioTaskCompletedNs = CLodIoNowNs();
					completedResults.push_back(std::move(result));
					continue;
				}
			}

			struct TLContainerState {
				std::wstring containerFileName;
				std::string sourceIdentifier;
				std::ifstream file;
				uint32_t pageCount = 0;
				bool valid = false;
			};
			thread_local TLContainerState tls;
			auto ensureLegacyStreamOpen = [&]() -> bool {
				ZoneScopedN("CLodDiskStreaming::OpenLegacyStream");
				if (!tls.valid
					|| tls.containerFileName != request.cacheSource.containerFileName
					|| tls.sourceIdentifier != request.cacheSource.sourceIdentifier) {
					tls.file.close();
					tls.valid = false;
					tls.containerFileName = request.cacheSource.containerFileName;
					tls.sourceIdentifier = request.cacheSource.sourceIdentifier;
					tls.pageCount = 0;
					if (CLodCache::OpenContainerFile(request.cacheSource, tls.file, tls.pageCount)) {
						tls.valid = true;
					}
				}
				return tls.valid && tls.pageCount == locatorCount;
			};

			CLodCache::LoadedGroupPayload payload{};
			bool loaded = false;
			const std::wstring& cachedContainerPath = sharedState->resolvedContainerPath;
			std::wstring fallbackContainerPath;
			if (cachedContainerPath.empty() && !request.cacheSource.containerFileName.empty()) {
				ZoneScopedN("CLodDiskStreaming::ResolveContainerPathFallback");
				fallbackContainerPath = CLodCache::ResolveContainerPath(request.cacheSource);
			}
			const std::wstring& containerPath = cachedContainerPath.empty() ? fallbackContainerPath : cachedContainerPath;
			const bool clodDirectStorageEnabled = m_clodStreamingDirectStorageEnabled.load(std::memory_order_acquire);
			const bool clodGpuDirectStorageEnabled =
				clodDirectStorageEnabled &&
				m_clodFileReads != nullptr &&
				m_clodFileReads->CanReadToGpu() &&
				request.preAllocatedPages.size() == request.meshPageIndices.size();
			if (clodGpuDirectStorageEnabled && !containerPath.empty()) {
				ZoneScopedN("CLodDiskStreaming::PrepareGpuDirectStorage");
				if (request.prefetchedLayout.has_value() && request.prefetchedLayout->IsValid()) {
					result.groupChunkMetadata = request.prefetchedLayout->groupChunkMetadata;
					result.directStoragePageBlobSizes = request.prefetchedLayout->pageBlobSizes;
					result.directStoragePageBlobOffsets = request.prefetchedLayout->pageBlobOffsets;
					loaded = true;
				}

				if (!loaded) {
					CLodCache::GroupPayloadLayoutMetadata layout;
					loaded = CLodCache::GetMeshPagePayloadLayout(
						std::span<const ClusterLODGroupDiskLocator>(pageDiskLocators->data(), pageDiskLocators->size()),
						std::span<const uint32_t>(request.meshPageIndices.data(), request.meshPageIndices.size()),
						layout);
					if (loaded) {
						result.groupChunkMetadata = layout.groupChunkMetadata;
						result.directStoragePageBlobSizes = std::move(layout.pageBlobSizes);
						result.directStoragePageBlobOffsets = std::move(layout.pageBlobOffsets);
					}
				}
				if (loaded) {
					result.uploadPathLabel = "DirectStorageGpuDirect";
					result.directStorageGpuUploadPending = true;
					// Opening a file costs milliseconds and most meshes have their own container.
					// Do it here, so the launch on the streaming thread only finds the handle.
					if (CachePack::Entry packed{}; !CachePack::Find(containerPath, packed)) {
						ZoneScopedN("CLodDiskStreaming::PrimeDirectStorageFile");
						(void)m_clodFileReads->PrimeFile(containerPath);
					}
				}
				else {
					tls.file.clear();
					spdlog::debug(
						"CLod streaming: DirectStorage GPU upload prep fallback for group {}",
						request.groupGlobalIndex);
				}
			}

			if (!loaded &&
				request.deferCpuPayloadCopy &&
				!containerPath.empty()) {
				ZoneScopedN("CLodDiskStreaming::AcquireMappedPayloadViews");
				CLodCache::PagePayloadLayoutMetadata layout;
				std::shared_ptr<const CLodCache::MappedContainerLease>
					mappedContainer;
				{
					ZoneScopedN("CLodDiskStreaming::AcquireMappedPayloadViews::BuildLayout");
					loaded = CLodCache::GetMeshPagePayloadLayout(
						std::span<const ClusterLODGroupDiskLocator>(
							pageDiskLocators->data(),
							pageDiskLocators->size()),
						std::span<const uint32_t>(
							request.meshPageIndices.data(),
							request.meshPageIndices.size()),
						layout);
				}
				if (loaded) {
					ZoneScopedN("CLodDiskStreaming::AcquireMappedPayloadViews::AcquireLease");
					mappedContainer = sharedState->mappedContainerLease;
					if (mappedContainer == nullptr) {
						ZoneScopedN("CLodDiskStreaming::AcquireMappedPayloadViews::AcquireLeaseFallback");
						loaded = CLodCache::AcquireMappedContainer(
							containerPath,
							locatorCount,
							mappedContainer);
					}
				}
				if (loaded) {
					ZoneScopedN("CLodDiskStreaming::AcquireMappedPayloadViews::WarmRanges");
					ZoneValue(layout.pageBlobSizes.size());
					const bool recordWarmTiming =
						basic_telemetry::Enabled();
					if (recordWarmTiming) {
						basic_telemetry::AddCounter(
							"CLod.DiskStreaming.Prefetch.CandidatePages",
							layout.pageBlobSizes.size());
					}
					thread_local std::vector<uint64_t> warmOffsets;
					thread_local std::vector<uint32_t> warmSizes;
					thread_local std::vector<uint32_t> warmPageIndices;
					warmOffsets.clear();
					warmSizes.clear();
					warmPageIndices.clear();
					uint64_t alreadyWarmPageCount = 0u;
					{
						ZoneScopedN("CLodDiskStreaming::AcquireMappedPayloadViews::WarmRanges::SelectColdPages");
						warmOffsets.reserve(layout.pageBlobSizes.size());
						warmSizes.reserve(layout.pageBlobSizes.size());
						warmPageIndices.reserve(
							layout.pageBlobSizes.size());
						for (size_t pageOffset = 0;
							pageOffset < layout.pageBlobSizes.size();
							++pageOffset) {
							const uint32_t meshPageIndex =
								request.meshPageIndices[pageOffset];
							bool shouldWarm = true;
							if (sharedState->mappedPageWarmStates !=
									nullptr &&
								meshPageIndex <
									sharedState->
										mappedPageWarmStateCount) {
								uint8_t expected = 0u;
								shouldWarm =
									sharedState->
										mappedPageWarmStates[
											meshPageIndex]
											.compare_exchange_strong(
												expected,
												1u,
												std::memory_order_acq_rel,
												std::memory_order_acquire);
							}
							if (!shouldWarm) {
								++alreadyWarmPageCount;
								continue;
							}
							warmOffsets.push_back(
								layout.pageBlobOffsets[pageOffset]);
							warmSizes.push_back(
								layout.pageBlobSizes[pageOffset]);
							warmPageIndices.push_back(meshPageIndex);
						}
					}
					if (recordWarmTiming && alreadyWarmPageCount != 0u) {
						basic_telemetry::AddCounter(
							"CLod.DiskStreaming.Prefetch.AlreadyWarmPages",
							alreadyWarmPageCount);
					}
					if (!warmOffsets.empty()) {
						ZoneScopedN("CLodDiskStreaming::AcquireMappedPayloadViews::WarmRanges::PrefetchColdPages");
						const uint64_t warmStartNs = recordWarmTiming
							? basic_telemetry::NowNs()
							: 0u;
						if (recordWarmTiming) {
							basic_telemetry::AddCounter(
								"CLod.DiskStreaming.Prefetch.Calls");
							basic_telemetry::AddCounter(
								"CLod.DiskStreaming.Prefetch.ColdPages",
								warmOffsets.size());
							basic_telemetry::AddCounter(
								"CLod.DiskStreaming.Prefetch.ColdBytes",
								std::accumulate(
									warmSizes.begin(),
									warmSizes.end(),
									uint64_t{0u}));
						}
						const bool prefetched =
							mappedContainer->WarmBlobs(
								warmOffsets,
								warmSizes);
						if (recordWarmTiming) {
							basic_telemetry::Record(
								"CLod.DiskStreaming.PrefetchColdPages",
								basic_telemetry::NowNs() -
									warmStartNs);
							if (!prefetched) {
								basic_telemetry::AddCounter(
									"CLod.DiskStreaming.Prefetch.Failures");
							}
						}
						if (!prefetched &&
							sharedState->mappedPageWarmStates !=
								nullptr) {
							// This is a latency hint; the mapping remains
							// valid and can fault normally during upload.
							for (const uint32_t meshPageIndex :
								warmPageIndices) {
								if (meshPageIndex <
									sharedState->
										mappedPageWarmStateCount) {
									sharedState->
										mappedPageWarmStates[
											meshPageIndex]
											.store(
												0u,
												std::memory_order_release);
								}
							}
						}
					}
				}
				if (loaded) {
					ZoneScopedN("CLodDiskStreaming::AcquireMappedPayloadViews::PublishViews");
					result.mappedContainer = std::move(mappedContainer);
					result.mappedPageBlobSizes =
						std::move(layout.pageBlobSizes);
					result.mappedPageBlobOffsets =
						std::move(layout.pageBlobOffsets);
					result.uploadPathLabel =
						"MemoryMappedViewThenCpuUpload";
				}
			}

			if (!loaded && !containerPath.empty()) {
				ZoneScopedN("CLodDiskStreaming::LoadMappedCpu");
				loaded = CLodCache::LoadMeshPagesSelectiveMapped(
					containerPath,
					std::span<const ClusterLODGroupDiskLocator>(pageDiskLocators->data(), pageDiskLocators->size()),
					std::span<const uint32_t>(request.meshPageIndices.data(), request.meshPageIndices.size()),
					request.segmentNeedsFetch,
					payload);
				if (loaded) {
					result.uploadPathLabel = "MemoryMappedCpuReadThenCpuUpload";
				}
			}

			if (!loaded && clodDirectStorageEnabled) {
				std::string directStorageMessage;
				const std::optional<bool> systemMemoryLoaded = TryLoadPagesIntoMemoryThroughFileReads(
					m_clodFileReads,
					containerPath,
					std::span<const ClusterLODGroupDiskLocator>(pageDiskLocators->data(), pageDiskLocators->size()),
					std::span<const uint32_t>(request.meshPageIndices.data(), request.meshPageIndices.size()),
					request.segmentNeedsFetch,
					payload,
					directStorageMessage);
				if (systemMemoryLoaded.has_value()) {
					loaded = *systemMemoryLoaded;
					if (loaded) {
						result.uploadPathLabel = "DirectStorageSystemMemoryThenCpuUpload";
					}
					if (!loaded) {
						tls.file.clear();
						spdlog::debug(
							"CLod streaming: DirectStorage page read fallback for group {}: {}",
							request.groupGlobalIndex,
							directStorageMessage);
					}
				}
			}

			if (!loaded) {
				ZoneScopedN("CLodDiskStreaming::LoadLegacyStream");
				if (ensureLegacyStreamOpen()) {
					loaded = CLodCache::LoadMeshPagesSelective(
						tls.file,
						std::span<const ClusterLODGroupDiskLocator>(pageDiskLocators->data(), pageDiskLocators->size()),
						std::span<const uint32_t>(request.meshPageIndices.data(), request.meshPageIndices.size()),
						request.segmentNeedsFetch,
						payload);
				}
			}

			if (loaded) {
				if (!result.directStorageGpuUploadPending &&
					result.mappedContainer == nullptr) {
					result.groupChunkMetadata = payload.groupChunkMetadata;
					result.pageBlobs = std::move(payload.pageBlobs);
				}
				result.preAllocatedPages = std::move(request.preAllocatedPages);
				result.success = true;

				// Child layout prefetch is now handled on the main thread where
				// group -> mesh-page intervals are available.
			}
			else {
				result.success = false;
				tls.file.clear();
			}

			{
				ZoneScopedN("CLodDiskStreaming::PublishResult");
				result.ioTaskCompletedNs = CLodIoNowNs();
				completedResults.push_back(std::move(result));
			}
			}

			std::function<void()> wakeFn;
			{
				std::lock_guard<std::mutex> resultsLock(m_clodDiskStreamingResultsMutex);
				m_clodDiskStreamingResults.insert(
					m_clodDiskStreamingResults.end(),
					std::make_move_iterator(completedResults.begin()),
					std::make_move_iterator(completedResults.end()));
				wakeFn = m_clodStreamingWakeFn;
			}
			if (wakeFn) {
				wakeFn();
			}
		});
	}
}

void CLodDiskStreamingPipeline::ProcessIO() {
	ZoneScopedN("MeshManager::ProcessCLodDiskStreamingIO");

	// Dispatch pending IO requests across the task scheduler's IO workers.
	{
		ZoneScopedN("MeshManager::ProcessCLodDiskStreamingIO::DispatchBatch");
		DispatchBatch();
	}

	// Drain completed results into a local vector under the results lock.
	std::vector<CLodDiskStreamingResult> localResults;
	{
		ZoneScopedN("MeshManager::ProcessCLodDiskStreamingIO::DrainResults");
		std::lock_guard<std::mutex> resultsLock(m_clodDiskStreamingResultsMutex);
		if (!m_clodDiskStreamingResults.empty()) {
			localResults = std::move(m_clodDiskStreamingResults);
			m_clodDiskStreamingResults.clear();
		}
	}

	const uint64_t currentGeneration = m_clodDiskStreamingGeneration.load(std::memory_order_acquire);
	std::vector<CLodDiskStreamingCompletion> newCompletions;
	std::vector<uint32_t> finishedGroups;
	newCompletions.reserve(localResults.size() + m_clodPendingDirectStorageUploads.size());
	finishedGroups.reserve(localResults.size() + m_clodPendingDirectStorageUploads.size());

	{
		ZoneScopedN("MeshManager::ProcessCLodDiskStreamingIO::ApplyResults");
		for (auto& result : localResults) {
			// Reject stale results from a previous generation (pre-rebuild IO).
			if (result.generation != currentGeneration) {
				spdlog::info("CLod streaming: rejecting stale IO result for group {} (gen {} vs current {})",
					result.groupGlobalIndex, result.generation, currentGeneration);
				newCompletions.push_back({ result.groupGlobalIndex, false });
				finishedGroups.push_back(result.groupGlobalIndex);
				continue;
			}

			DiskStreamingApplyResult applyResult;
			{
				ZoneScopedN("MeshManager::ProcessCLodDiskStreamingIO::ApplyResults::ApplyOne");
				const auto residencyLock = m_storage.LockCLodResidency();
				CLodDiskStreamingCompletion completion{};
				applyResult = PrepareCompletedResult(result, result.preAllocatedPages, completion);
				if (applyResult == DiskStreamingApplyResult::Prepared) {
					newCompletions.push_back(std::move(completion));
				}
			}

			if (applyResult == DiskStreamingApplyResult::DeferredPendingUpload) {
				continue;
			}
			if (applyResult == DiskStreamingApplyResult::FailedPermanent) {
				newCompletions.push_back({ result.groupGlobalIndex, false });
			}
			finishedGroups.push_back(result.groupGlobalIndex);
		}
	}

	{
		ZoneScopedN("MeshManager::ProcessCLodDiskStreamingIO::FinalizeDirectStorageUploads");
		FinalizePendingUploads(currentGeneration, newCompletions, finishedGroups);
	}

	if (!finishedGroups.empty()) {
		ZoneScopedN("MeshManager::ProcessCLodDiskStreamingIO::ClearQueuedGroups");
		std::lock_guard<std::mutex> lock(m_clodDiskStreamingMutex);
		for (uint32_t groupGlobalIndex : finishedGroups) {
			m_clodDiskStreamingQueuedGroups.erase(groupGlobalIndex);
		}
	}

	if (!newCompletions.empty()) {
		ZoneScopedN("MeshManager::ProcessCLodDiskStreamingIO::PublishCompletions");
		std::lock_guard<std::mutex> resultsLock(m_clodDiskStreamingResultsMutex);
		for (auto& completion : newCompletions) {
			m_clodDiskStreamingCompletions.push_back(std::move(completion));
		}
	}

}

CLodDiskStreamingPipeline::DiskStreamingApplyResult CLodDiskStreamingPipeline::PrepareCompletedResult(
	CLodDiskStreamingResult& result,
	const std::vector<uint32_t>& preAllocatedPages,
	CLodDiskStreamingCompletion& outCompletion) {
	outCompletion = {};
	outCompletion.groupGlobalIndex = result.groupGlobalIndex;
	outCompletion.generation = result.generation;
	outCompletion.ioTaskQueuedNs = result.ioTaskQueuedNs;
	outCompletion.ioTaskStartedNs = result.ioTaskStartedNs;
	outCompletion.ioTaskCompletedNs = result.ioTaskCompletedNs;
	if (!result.success) {
		return DiskStreamingApplyResult::FailedPermanent;
	}

	CLodDiskCompletionTarget target;
	if (!m_storage.GetCLodCompletionTarget(result.groupGlobalIndex, target)) {
		return DiskStreamingApplyResult::FailedPermanent;
	}
	const uint32_t localIndex = target.groupLocalIndex;
	const std::shared_ptr<CLodMeshDiskSource>& sharedState = target.source;
	outCompletion.groupsBase = target.groupsBase;

	// Start with baseline chunk and apply any disk-delivered metadata overrides.
	ClusterLODGroupChunk chunk = target.baselineChunk;
	if (result.groupChunkMetadata.has_value()) {
		chunk = result.groupChunkMetadata.value();
	}

	PagePool* const pagePool = m_storage.GetCLodPagePool();
	const uint32_t sCount = static_cast<uint32_t>(result.meshPageIndices.size());
	if (result.directStorageGpuUploadPending) {
		if (preAllocatedPages.size() != sCount ||
			result.directStoragePageBlobSizes.size() != sCount ||
			result.directStoragePageBlobOffsets.size() != sCount ||
			(!result.segmentNeedsFetch.empty() && result.segmentNeedsFetch.size() != sCount)) {
			spdlog::error(
				"CLod streaming: DirectStorage GPU upload for group {} has mismatched page metadata (pages={}, allocs={}, sizes={}, offsets={}, fetchMask={})",
				result.groupGlobalIndex,
				sCount,
				preAllocatedPages.size(),
				result.directStoragePageBlobSizes.size(),
				result.directStoragePageBlobOffsets.size(),
				result.segmentNeedsFetch.size());
			return DiskStreamingApplyResult::FailedPermanent;
		}

		if (pagePool == nullptr) {
			spdlog::error(
				"CLod streaming: DirectStorage GPU upload for group {} has no page pool",
				result.groupGlobalIndex);
			return DiskStreamingApplyResult::FailedPermanent;
		}

		CLodPendingDirectStorageLaunch launch{};
		launch.groupGlobalIndex = result.groupGlobalIndex;
		launch.generation = result.generation;
		launch.cacheSource = result.cacheSource;
		launch.sharedState = sharedState;
		launch.groupLocalIndex = localIndex;
		launch.chunk = chunk;
		launch.meshPageIndices = result.meshPageIndices;
		launch.segmentNeedsFetch = result.segmentNeedsFetch;
		launch.pageIds = preAllocatedPages;
		launch.pageAllocations.resize(sCount);
		launch.pageMapEntries.resize(sCount);
		launch.uploadPathLabel = result.uploadPathLabel;
		launch.prefetchedChildLayouts = std::move(result.prefetchedChildLayouts);

		for (uint32_t ci = 0; ci < sCount; ++ci) {
			const uint32_t page = preAllocatedPages[ci];
			if (page >= pagePool->GetTotalPageCount()) {
				spdlog::error(
					"CLod streaming: DirectStorage GPU upload for group {} page {} targets invalid physical page {}",
					result.groupGlobalIndex,
					ci,
					page);
				return DiskStreamingApplyResult::FailedPermanent;
			}

			const PagePool::PageAllocation allocation{ page, 1u };
			launch.pageAllocations[ci] = allocation;
			launch.pageMapEntries[ci].slabDescriptorIndex = pagePool->GetSlabDescriptorIndex(allocation);
			launch.pageMapEntries[ci].slabByteOffset =
				static_cast<uint32_t>(pagePool->PageToSlabByteOffset(page));
			if (launch.pageMapEntries[ci].slabDescriptorIndex == 0u) {
				spdlog::error(
					"CLod streaming: DirectStorage GPU upload for group {} page {} has no valid slab descriptor",
					result.groupGlobalIndex,
					ci);
				return DiskStreamingApplyResult::FailedPermanent;
			}

			const bool needsFetch = result.segmentNeedsFetch.empty()
				|| ci >= static_cast<uint32_t>(result.segmentNeedsFetch.size())
				|| result.segmentNeedsFetch[ci];
			if (!needsFetch) {
				continue;
			}

			const uint32_t blobSize = result.directStoragePageBlobSizes[ci];
			if (blobSize == 0u || blobSize > pagePool->GetPageSize(page)) {
				spdlog::error(
					"CLod streaming: DirectStorage GPU upload for group {} page {} has invalid payload size {}",
					result.groupGlobalIndex,
					ci,
					blobSize);
				return DiskStreamingApplyResult::FailedPermanent;
			}

			const uint32_t slabIndex = pagePool->PageToSlabIndex(page);
			auto slab = pagePool->GetSlab(slabIndex);
			if (!slab) {
				spdlog::error(
					"CLod streaming: DirectStorage GPU upload for group {} page {} has no destination slab {}",
					result.groupGlobalIndex,
					ci,
					slabIndex);
				return DiskStreamingApplyResult::FailedPermanent;
			}

			org::modules::FileReadRegion copy{};
			copy.fileOffset = result.directStoragePageBlobOffsets[ci];
			copy.sizeBytes = blobSize;
			copy.destination = slab->GetAPIResource();
			copy.destinationOffset = pagePool->PageToSlabByteOffset(page);
			launch.copies.push_back(copy);
			++launch.fetchedPageCount;
			launch.totalBlobBytes += blobSize;
		}

		if (launch.fetchedPageCount == 0u) {
			outCompletion.groupGlobalIndex = result.groupGlobalIndex;
			outCompletion.success = true;
			outCompletion.payloadKind = CLodDiskStreamingPayloadKind::ReusedExistingPages;
			outCompletion.chunk = chunk;
			outCompletion.meshPageIndices = std::move(launch.meshPageIndices);
			outCompletion.segmentNeedsFetch = std::move(launch.segmentNeedsFetch);
			outCompletion.preAllocatedPages = std::move(launch.pageIds);
			outCompletion.pageAllocations = std::move(launch.pageAllocations);
			outCompletion.pageMapEntries = std::move(launch.pageMapEntries);
			outCompletion.generation = result.generation;
			outCompletion.totalStreamedBytes = 0u;
			outCompletion.fetchedPageCount = 0u;
			outCompletion.uploadPathLabel = "ReusedExistingPages";
			outCompletion.prefetchedChildLayouts = std::move(launch.prefetchedChildLayouts);
			return DiskStreamingApplyResult::Prepared;
		}

		std::lock_guard<std::mutex> lock(m_clodDiskStreamingResultsMutex);
		m_clodPendingDirectStorageLaunches.push_back(std::move(launch));
		return DiskStreamingApplyResult::DeferredPendingUpload;
	}

	if (result.mappedContainer != nullptr &&
		result.mappedPageBlobSizes.size() == sCount &&
		result.mappedPageBlobOffsets.size() == sCount) {
		size_t totalBlobBytes = 0u;
		uint32_t fetchedPageCount = 0u;
		for (uint32_t ci = 0; ci < sCount; ++ci) {
			const bool needsFetch =
				result.segmentNeedsFetch.empty() ||
				ci >= result.segmentNeedsFetch.size() ||
				result.segmentNeedsFetch[ci];
			if (needsFetch) {
				totalBlobBytes += result.mappedPageBlobSizes[ci];
				++fetchedPageCount;
			}
		}
		outCompletion.success = true;
		outCompletion.payloadKind =
			CLodDiskStreamingPayloadKind::CpuMappedPageViews;
		outCompletion.chunk = chunk;
		outCompletion.meshPageIndices =
			std::move(result.meshPageIndices);
		outCompletion.segmentNeedsFetch =
			std::move(result.segmentNeedsFetch);
		outCompletion.mappedContainer =
			std::move(result.mappedContainer);
		outCompletion.mappedPageBlobSizes =
			std::move(result.mappedPageBlobSizes);
		outCompletion.mappedPageBlobOffsets =
			std::move(result.mappedPageBlobOffsets);
		outCompletion.totalStreamedBytes =
			static_cast<uint64_t>(totalBlobBytes);
		outCompletion.fetchedPageCount = fetchedPageCount;
		outCompletion.uploadPathLabel =
			std::move(result.uploadPathLabel);
		outCompletion.prefetchedChildLayouts =
			std::move(result.prefetchedChildLayouts);
		return DiskStreamingApplyResult::Prepared;
	}

	if (result.pageBlobs.size() != sCount) {
		spdlog::error("CLod streaming: group {} (local {}) expected {} page blobs but got {}",
			result.groupGlobalIndex, localIndex, sCount, result.pageBlobs.size());
		return DiskStreamingApplyResult::FailedPermanent;
	}

	size_t totalBlobBytes = 0;
	uint32_t fetchedPageCount = 0;
	for (uint32_t ci = 0; ci < sCount; ++ci) {
		const bool needsFetch = result.segmentNeedsFetch.empty()
			|| ci >= static_cast<uint32_t>(result.segmentNeedsFetch.size())
			|| result.segmentNeedsFetch[ci];
		const size_t blobSize = result.pageBlobs[ci].size();
		if (needsFetch) {
			if (blobSize == 0u) {
				spdlog::error(
					"CLod streaming: group {} page {} was marked for fetch but has no payload bytes",
					result.groupGlobalIndex,
					ci);
				return DiskStreamingApplyResult::FailedPermanent;
			}
			++fetchedPageCount;
			totalBlobBytes += blobSize;
		}
	}

	spdlog::debug(
		"CLod streaming: group {} prepared via {} (fetchedPages={}/{}, bytes={}, reusedPages={})",
		result.groupGlobalIndex,
		fetchedPageCount == 0u ? "ReusedExistingPages" : result.uploadPathLabel.c_str(),
		fetchedPageCount,
		sCount,
		totalBlobBytes,
		sCount - fetchedPageCount);

	outCompletion.groupGlobalIndex = result.groupGlobalIndex;
	outCompletion.success = true;
	outCompletion.payloadKind = CLodDiskStreamingPayloadKind::CpuPageBlobs;
	outCompletion.chunk = chunk;
	outCompletion.meshPageIndices = result.meshPageIndices;
	outCompletion.segmentNeedsFetch = result.segmentNeedsFetch;
	outCompletion.pageBlobs = std::move(result.pageBlobs);
	outCompletion.totalStreamedBytes = static_cast<uint64_t>(totalBlobBytes);
	outCompletion.fetchedPageCount = fetchedPageCount;
	outCompletion.uploadPathLabel = result.uploadPathLabel;
	outCompletion.prefetchedChildLayouts = std::move(result.prefetchedChildLayouts);
	return DiskStreamingApplyResult::Prepared;
}

void CLodDiskStreamingPipeline::FinalizePendingUploads(
	uint64_t currentGeneration,
	std::vector<CLodDiskStreamingCompletion>& outCompletions,
	std::vector<uint32_t>& outFinishedGroups) {
	for (size_t uploadIndex = 0; uploadIndex < m_clodPendingDirectStorageUploads.size();) {
		auto& pendingUpload = m_clodPendingDirectStorageUploads[uploadIndex];

		auto finishUpload = [&](bool success) {
			CLodDiskStreamingCompletion completion{};
			completion.groupGlobalIndex = pendingUpload.groupGlobalIndex;
			completion.success = success;
			if (success) {
				completion.payloadKind = CLodDiskStreamingPayloadKind::GpuPagesReady;
				completion.chunk = pendingUpload.chunk;
				completion.meshPageIndices = pendingUpload.meshPageIndices;
				completion.preAllocatedPages = pendingUpload.pageIds;
				completion.segmentNeedsFetch = pendingUpload.segmentNeedsFetch;
				completion.pageAllocations = pendingUpload.pageAllocations;
				completion.pageMapEntries = pendingUpload.pageMapEntries;
				completion.generation = pendingUpload.generation;
				completion.totalStreamedBytes = pendingUpload.totalBlobBytes;
				completion.fetchedPageCount = pendingUpload.fetchedPageCount;
				completion.uploadPathLabel = pendingUpload.uploadPathLabel;
				completion.prefetchedChildLayouts = std::move(pendingUpload.prefetchedChildLayouts);
			}
			outCompletions.push_back(std::move(completion));
			outFinishedGroups.push_back(pendingUpload.groupGlobalIndex);
			if (uploadIndex + 1u < m_clodPendingDirectStorageUploads.size()) {
				m_clodPendingDirectStorageUploads[uploadIndex] = std::move(m_clodPendingDirectStorageUploads.back());
			}
			m_clodPendingDirectStorageUploads.pop_back();
		};

		const bool isStale = pendingUpload.generation != currentGeneration;
		const org::modules::FileReadStatus uploadStatus = m_clodFileReads->Poll(pendingUpload.uploadTicket);
		if (uploadStatus.state == org::modules::FileReadState::Pending) {
			++uploadIndex;
			continue;
		}

		if (isStale) {
			spdlog::info("CLod streaming: discarding stale DirectStorage upload for group {} after completion (gen {} vs current {})",
				pendingUpload.groupGlobalIndex,
				pendingUpload.generation,
				currentGeneration);
			finishUpload(false);
			continue;
		}

		if (uploadStatus.state != org::modules::FileReadState::Ready) {
			spdlog::error(
				"CLod streaming: DirectStorage page-pool upload failed for group {}: {}",
				pendingUpload.groupGlobalIndex,
				uploadStatus.message);
			finishUpload(false);
			continue;
		}

		finishUpload(true);
	}
}

void CLodDiskStreamingPipeline::DrainCompletions(std::vector<CLodDiskStreamingCompletion>& outCompletions) {
	std::lock_guard<std::mutex> resultsLock(m_clodDiskStreamingResultsMutex);
	outCompletions = std::move(m_clodDiskStreamingCompletions);
	m_clodDiskStreamingCompletions.clear();
}

bool CLodDiskStreamingPipeline::IsGroupQueued(uint32_t groupGlobalIndex) const {
	std::lock_guard<std::mutex> lock(m_clodDiskStreamingMutex);
	return m_clodDiskStreamingQueuedGroups.count(groupGlobalIndex) != 0;
}

bool CLodDiskStreamingPipeline::HasPendingGpuReadLaunches() const {
	std::lock_guard<std::mutex> lock(m_clodDiskStreamingResultsMutex);
	return !m_clodPendingDirectStorageLaunches.empty();
}

bool CLodDiskStreamingPipeline::HasPendingGpuReadUploads() const {
	std::lock_guard<std::mutex> lock(m_clodDiskStreamingResultsMutex);
	return !m_clodPendingDirectStorageUploads.empty();
}

std::pair<std::size_t, std::size_t> CLodDiskStreamingPipeline::GetPendingGpuReadCounts() const {
	std::lock_guard<std::mutex> lock(m_clodDiskStreamingResultsMutex);
	return { m_clodPendingDirectStorageLaunches.size(), m_clodPendingDirectStorageUploads.size() };
}

void CLodDiskStreamingPipeline::SetWakeFunction(std::function<void()> fn) {
	std::lock_guard<std::mutex> lock(m_clodDiskStreamingResultsMutex);
	m_clodStreamingWakeFn = std::move(fn);
}

bool CLodDiskStreamingPipeline::LaunchPendingGpuReads(rhi::Timeline waitTimeline, uint64_t waitValue) {
	if (m_clodFileReads == nullptr || !waitTimeline.IsValid() || waitValue == 0 || !m_clodDirectStorageCompletionFenceHandle.IsValid()) {
		return false;
	}

	std::vector<CLodPendingDirectStorageLaunch> launches;
	{
		std::lock_guard<std::mutex> lock(m_clodDiskStreamingResultsMutex);
		if (m_clodPendingDirectStorageLaunches.empty()) {
			return false;
		}
		launches = std::move(m_clodPendingDirectStorageLaunches);
		m_clodPendingDirectStorageLaunches.clear();
	}
	std::vector<CLodPendingDirectStorageUpload> activeUploads;
	std::vector<CLodDiskStreamingCompletion> failedCompletions;
	std::vector<uint32_t> failedGroups;
	activeUploads.reserve(launches.size());
	failedCompletions.reserve(launches.size());
	failedGroups.reserve(launches.size());

	// One submission per launch: a per-group Submit, status array and event cost far more than the copies' bookkeeping.
	std::vector<std::wstring> paths;
	std::vector<org::modules::FileReadBatchEntry> entries;
	paths.reserve(launches.size());
	entries.reserve(launches.size());
	for (auto& launch : launches) {
		paths.push_back(launch.sharedState != nullptr && !launch.sharedState->resolvedContainerPath.empty()
			? launch.sharedState->resolvedContainerPath
			: CLodCache::ResolveContainerPath(launch.cacheSource));
		if (CachePack::Entry packed{}; CachePack::Find(paths.back(), packed)) {
			paths.back() = CachePack::PackFilePath();
			for (auto& copy : launch.copies) {
				copy.fileOffset += packed.offset;
			}
		}
		entries.push_back({ paths.back(), launch.copies });
	}
	const uint64_t completionValue =
		m_clodDirectStorageCompletionFenceCounter.fetch_add(1, std::memory_order_relaxed) + 1;
	std::string directStorageMessage;
	std::vector<bool> accepted;
	const org::modules::FileReadTicket batchTicket =
		m_clodFileReads->SubmitGpuReads(
			entries,
			org::modules::FileReadFencePoint{ waitTimeline, waitValue },
			org::modules::FileReadFencePoint{ m_clodDirectStorageCompletionFenceHandle, completionValue },
			accepted,
			&directStorageMessage);

	for (size_t launchIndex = 0; launchIndex < launches.size(); ++launchIndex) {
		auto& launch = launches[launchIndex];
		if (!batchTicket.IsValid() || launchIndex >= accepted.size() || !accepted[launchIndex]) {
			spdlog::error(
				"CLod streaming: DirectStorage Queue3 page-pool launch failed for group {}: {}",
				launch.groupGlobalIndex,
				directStorageMessage);
			failedCompletions.push_back({ launch.groupGlobalIndex, false });
			failedGroups.push_back(launch.groupGlobalIndex);
			continue;
		}

		CLodPendingDirectStorageUpload pendingUpload{};
		pendingUpload.groupGlobalIndex = launch.groupGlobalIndex;
		pendingUpload.generation = launch.generation;
		pendingUpload.sharedState = std::move(launch.sharedState);
		pendingUpload.groupLocalIndex = launch.groupLocalIndex;
		pendingUpload.chunk = launch.chunk;
		pendingUpload.pageAllocations = std::move(launch.pageAllocations);
		pendingUpload.pageMapEntries = std::move(launch.pageMapEntries);
		pendingUpload.meshPageIndices = std::move(launch.meshPageIndices);
		pendingUpload.segmentNeedsFetch = std::move(launch.segmentNeedsFetch);
		pendingUpload.fetchedPageCount = launch.fetchedPageCount;
		pendingUpload.totalBlobBytes = launch.totalBlobBytes;
		pendingUpload.uploadPathLabel = std::move(launch.uploadPathLabel);
		pendingUpload.uploadTicket = batchTicket;
		pendingUpload.pageIds = std::move(launch.pageIds);
		pendingUpload.prefetchedChildLayouts = std::move(launch.prefetchedChildLayouts);
		activeUploads.push_back(std::move(pendingUpload));
	}

	{
		std::lock_guard<std::mutex> lock(m_clodDiskStreamingResultsMutex);
		m_clodPendingDirectStorageUploads.insert(
			m_clodPendingDirectStorageUploads.end(),
			std::make_move_iterator(activeUploads.begin()),
			std::make_move_iterator(activeUploads.end()));
		m_clodDiskStreamingCompletions.insert(
			m_clodDiskStreamingCompletions.end(),
			failedCompletions.begin(),
			failedCompletions.end());
	}
	if (!failedGroups.empty()) {
		std::lock_guard<std::mutex> lock(m_clodDiskStreamingMutex);
		for (uint32_t group : failedGroups) {
			m_clodDiskStreamingQueuedGroups.erase(group);
		}
	}
	return true;
}

bool CLodDiskStreamingPipeline::Queue(uint32_t groupGlobalIndex, const std::vector<bool>& segmentNeedsFetch, const std::vector<uint32_t>& preAllocatedPages, uint32_t priority, const CLodCache::GroupPayloadLayoutMetadata* prefetchedLayout) {
	CLodGroupDiskIOBatchRequest request{};
	request.groupGlobalIndex = groupGlobalIndex;
	request.segmentNeedsFetch = segmentNeedsFetch;
	request.preAllocatedPages = preAllocatedPages;
	request.priority = priority;
	if (prefetchedLayout != nullptr && prefetchedLayout->IsValid()) {
		request.prefetchedLayout = *prefetchedLayout;
	}

	std::vector<CLodGroupDiskIOBatchRequest> requests;
	requests.push_back(std::move(request));
	std::vector<bool> queuedByRequest;
	QueueBatch(requests, &queuedByRequest);
	return !queuedByRequest.empty() && queuedByRequest[0];
}

uint32_t CLodDiskStreamingPipeline::QueueBatch(const std::vector<CLodGroupDiskIOBatchRequest>& requests, std::vector<bool>* outQueuedByRequest) {
	struct PreparedRequest {
		uint32_t sourceIndex = 0u;
		CLodDiskStreamingRequest request;
	};

	if (outQueuedByRequest != nullptr) {
		outQueuedByRequest->assign(requests.size(), false);
	}

	std::vector<PreparedRequest> prepared;
	prepared.reserve(requests.size());

	for (uint32_t requestIndex = 0; requestIndex < static_cast<uint32_t>(requests.size()); ++requestIndex) {
		const auto& batchRequest = requests[requestIndex];
		CLodDiskReadGroup group;
		if (!m_storage.ResolveCLodDiskReadGroup(batchRequest.groupGlobalIndex, group)) {
			continue;
		}
		std::vector<uint32_t>& meshPageIndices = group.meshPageIndices;
		if ((!batchRequest.segmentNeedsFetch.empty() && batchRequest.segmentNeedsFetch.size() != meshPageIndices.size()) ||
			(!batchRequest.preAllocatedPages.empty() && batchRequest.preAllocatedPages.size() != meshPageIndices.size())) {
			spdlog::warn(
				"CLod streaming: refusing to queue group {} because request page arrays do not cover all group pages",
				batchRequest.groupGlobalIndex);
			continue;
		}

		PreparedRequest preparedRequest{};
		preparedRequest.sourceIndex = requestIndex;
		preparedRequest.request.groupGlobalIndex = batchRequest.groupGlobalIndex;
		preparedRequest.request.groupLocalIndex = group.groupLocalIndex;
		preparedRequest.request.groupsBase = group.groupsBase;
		preparedRequest.request.cacheSource = group.source->cacheSource;
		preparedRequest.request.sharedState = std::move(group.source);
		preparedRequest.request.pageMapBase = group.pageMapBase;
		preparedRequest.request.pageCount = static_cast<uint32_t>(meshPageIndices.size());
		preparedRequest.request.meshPageIndices = std::move(meshPageIndices);
		if (batchRequest.prefetchedLayout.has_value() && batchRequest.prefetchedLayout->IsValid()) {
			preparedRequest.request.prefetchedLayout = batchRequest.prefetchedLayout;
		}
		preparedRequest.request.segmentNeedsFetch = batchRequest.segmentNeedsFetch;
		preparedRequest.request.preAllocatedPages = batchRequest.preAllocatedPages;
		preparedRequest.request.childLayoutPrefetchGroups = batchRequest.childLayoutPrefetchGroups;
		preparedRequest.request.deferCpuPayloadCopy =
			batchRequest.deferCpuPayloadCopy;
		preparedRequest.request.generation = m_clodDiskStreamingGeneration.load(std::memory_order_acquire);
		preparedRequest.request.priority = batchRequest.priority;
		preparedRequest.request.ioTaskQueuedNs = CLodIoNowNs();
		prepared.push_back(std::move(preparedRequest));
	}

	uint32_t queuedCount = 0u;
	if (!prepared.empty()) {
		std::lock_guard<std::mutex> lock(m_clodDiskStreamingMutex);
		for (auto& preparedRequest : prepared) {
			const uint32_t groupGlobalIndex = preparedRequest.request.groupGlobalIndex;
			// The set holds every queued or in-flight group: only a group in it can be in the pending queue, so a new
			// group skips the scan of that queue.
			auto queuedIt = m_clodDiskStreamingRequests.end();
			if (m_clodDiskStreamingQueuedGroups.contains(groupGlobalIndex)) {
				queuedIt = std::find_if(
					m_clodDiskStreamingRequests.begin(),
					m_clodDiskStreamingRequests.end(),
					[groupGlobalIndex](const CLodDiskStreamingRequest& request) {
						return request.groupGlobalIndex == groupGlobalIndex;
					});
			}
			if (queuedIt != m_clodDiskStreamingRequests.end()) {
				if (preparedRequest.request.priority >= queuedIt->priority) {
					*queuedIt = std::move(preparedRequest.request);
				} else {
					queuedIt->priority = std::max(queuedIt->priority, preparedRequest.request.priority);
				}
				if (outQueuedByRequest != nullptr) {
					(*outQueuedByRequest)[preparedRequest.sourceIndex] = true;
				}
				continue;
			}

			const auto [_, inserted] = m_clodDiskStreamingQueuedGroups.insert(groupGlobalIndex);
			if (outQueuedByRequest != nullptr) {
				(*outQueuedByRequest)[preparedRequest.sourceIndex] = true;
			}
			if (inserted) {
				m_clodDiskStreamingRequests.push_back(std::move(preparedRequest.request));
				++queuedCount;
			}
		}
	}

	return queuedCount;
}

void CLodDiskStreamingPipeline::FillDebugStats(CLodStreamingDebugStats& stats) const {
	stats.ioAdmissionTarget = CLodIoAdmissionTarget();
	stats.ioWorkerCount = TaskSchedulerManager::GetInstance().BlockingThreadCount();
	stats.ioTaskBatchSize = CLodIoTaskBatchSize();
	{
		std::lock_guard<std::mutex> lock(m_clodDiskStreamingMutex);
		stats.queuedRequests = static_cast<uint32_t>(m_clodDiskStreamingRequests.size());
		stats.queuedOrInFlightGroups = static_cast<uint32_t>(m_clodDiskStreamingQueuedGroups.size());
		stats.dispatchedOrInFlightGroups =
			stats.queuedOrInFlightGroups > stats.queuedRequests
				? stats.queuedOrInFlightGroups - stats.queuedRequests
				: 0u;
	}
	{
		std::lock_guard<std::mutex> lock(m_clodDiskStreamingResultsMutex);
		stats.completedResults = static_cast<uint32_t>(m_clodDiskStreamingResults.size());
		stats.pendingDirectStorageLaunches = static_cast<uint32_t>(m_clodPendingDirectStorageLaunches.size());
		stats.pendingDirectStorageUploads = static_cast<uint32_t>(m_clodPendingDirectStorageUploads.size());

		auto getCompletedResultSizeBytes = [](const CLodDiskStreamingResult& result) -> uint64_t {
			uint64_t total = 0;
			if (result.directStorageGpuUploadPending) {
				for (uint32_t i = 0; i < static_cast<uint32_t>(result.directStoragePageBlobSizes.size()); ++i) {
					const bool needsFetch = result.segmentNeedsFetch.empty()
						|| i >= static_cast<uint32_t>(result.segmentNeedsFetch.size())
						|| result.segmentNeedsFetch[i];
					if (needsFetch) {
						total += static_cast<uint64_t>(result.directStoragePageBlobSizes[i]);
					}
				}
			} else {
				for (const auto& blob : result.pageBlobs) {
					total += static_cast<uint64_t>(blob.size());
				}
			}
			return total;
		};
		for (const auto& result : m_clodDiskStreamingResults) {
			stats.completedResultBytes += getCompletedResultSizeBytes(result);
		}
	}
}

} // namespace br::render
