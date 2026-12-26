#include "Assets/Textures/Streaming/MaterialTextureTransferService.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <format>
#include <stdexcept>

#include <DirectXTex.h>
#include <rhi_conversions_dx12.h>
#include <rhi_interop.h>

#include <BasicTelemetry/Tracy.h>
#include <ORGModuleServices/PathText.h>
#include <spdlog/spdlog.h>

#include "Runtime/Device/DeviceManager.h"
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include "Resources/PixelBuffer.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/ResourceStateTracker.h"
#include "rhi_helpers.h"

namespace {
	std::vector<rhi::helpers::SubresourceData> BuildSubresources(
		const org::TextureDescription& description,
		const TextureFactory::TextureInitialData& initialData,
		uint32_t mipLevels,
		uint32_t arraySlices)
	{
		const uint32_t count = mipLevels * arraySlices;
		std::vector<rhi::helpers::SubresourceData> result(count);
		for (uint32_t i = 0; i < count && i < initialData.subresources.size(); ++i) {
			const auto& bytes = initialData.subresources[i];
			if (!bytes || i >= description.imageDimensions.size()) continue;
			const auto& dimensions = description.imageDimensions[i];
			if (bytes->size() < dimensions.slicePitch) {
				throw std::runtime_error("material texture subresource is smaller than its declared slice pitch");
			}
			result[i] = {
				.pData = bytes->data(),
				.rowPitch = static_cast<uint32_t>(dimensions.rowPitch),
				.slicePitch = static_cast<uint32_t>(dimensions.slicePitch),
			};
		}
		return result;
	}
}

void MaterialTextureTransferService::SaveReadbackToDds(InFlightBatch::ReadbackCompletion completion)
{
	void* mapped = nullptr;
	completion.buffer->GetAPIResource().Map(&mapped);
	if (!mapped) return;
	DirectX::ScratchImage image;
	const auto dxgiFormat = rhi::ToDxgi(completion.format);
	if (FAILED(image.Initialize2D(dxgiFormat, completion.width, completion.height, 1, completion.mipLevels))) {
		completion.buffer->GetAPIResource().Unmap(0, 0);
		return;
	}
	for (uint32_t mip = 0; mip < completion.mipLevels; ++mip) {
		const auto& footprint = completion.footprints[mip];
		const auto* destination = image.GetImage(mip, 0, 0);
		if (!destination || destination->rowPitch == 0) {
			completion.buffer->GetAPIResource().Unmap(0, 0);
			spdlog::error("Material texture external readback has an invalid destination image at mip {}.", mip);
			return;
		}
		const auto blockInfo = rhi::GetBlockInfo(completion.format);
		const size_t rows = blockInfo.isCompressed
			? (std::max)(size_t{1}, (destination->height + blockInfo.blockHeight - 1u) / blockInfo.blockHeight)
			: destination->height;
		// D3D12's copyable-footprint size does not include unused row-pitch
		// padding after the final row.  Validate the bytes that we actually
		// copy rather than requiring a fully padded final row.
		const uint64_t sourceEnd = footprint.offset +
			static_cast<uint64_t>(footprint.rowPitch) * (rows - 1u) + destination->rowPitch;
		if (footprint.rowPitch < destination->rowPitch || sourceEnd > completion.bufferSize) {
			completion.buffer->GetAPIResource().Unmap(0, 0);
			spdlog::error(
				"Material texture external readback footprint is invalid at mip {}: offset={} rowPitch={} rows={} "
				"destinationRowPitch={} bufferSize={}.",
				mip, footprint.offset, footprint.rowPitch, rows, destination->rowPitch, completion.bufferSize);
			return;
		}
		const auto* source = static_cast<const uint8_t*>(mapped) + footprint.offset;
		for (size_t row = 0; row < rows; ++row) {
			std::memcpy(
				destination->pixels + row * destination->rowPitch,
				source + row * footprint.rowPitch,
				destination->rowPitch);
		}
	}
	completion.buffer->GetAPIResource().Unmap(0, 0);
	const HRESULT result = DirectX::SaveToDDSFile(
		image.GetImages(), image.GetImageCount(), image.GetMetadata(),
		DirectX::DDS_FLAGS_NONE, completion.outputFile.c_str());
	if (FAILED(result)) {
		spdlog::error("Material texture external readback failed to save '{}'.", org::PathText(completion.outputFile));
	}
	if (completion.callback) completion.callback();
}

void MaterialTextureTransferService::RequestReadback(
	const std::shared_ptr<org::PixelBuffer>& image,
	std::wstring outputFile,
	std::function<void()> callback)
{
	if (!image) return;
	{
		std::scoped_lock lock(m_mutex);
		m_pendingReadbacks.push_back({image, std::move(outputFile), std::move(callback)});
	}
	Pump();
}

void MaterialTextureTransferService::Initialize()
{
	BT_ZONE_SCOPE("MaterialTextureTransferService::Initialize");
	std::scoped_lock lock(m_mutex);
	if (m_initialized) return;
	auto& manager = DeviceManager::GetInstance();
	m_device = manager.GetDevice();
	m_graphicsQueue = manager.GetGraphicsQueue();
	m_timeline = std::make_shared<rhi::TimelinePtr>();
	if (!m_device.IsValid() || !m_graphicsQueue.IsValid() ||
		rhi::Failed(m_device.CreateTimeline(*m_timeline, 0, "MaterialTextureTransfers"))) {
		m_timeline.reset();
		throw std::runtime_error("failed to initialize material texture transfer service");
	}
	m_taskScope = TaskSchedulerManager::GetInstance().CreateScope("MaterialTextureTransferService");
	m_pump.Configure(
		[this](br::SerializedTaskPump::Task task) {
			return TaskSchedulerManager::GetInstance().Submit(
				m_taskScope, TaskLane::Streaming, TaskDomain::TextureControl,
				"MaterialTextureTransferService::PumpWorker",
				[task = std::move(task)](const br::TaskContext& context) mutable {
					if (!context.StopRequested()) task();
				});
		},
		[this] { PumpWorker(); },
		[this] { RejectPendingWork(); });
	m_shuttingDown.store(false, std::memory_order_release);
	{
		std::scoped_lock lifeLock(m_life->mutex);
		m_life->service = this;
	}
	m_initialized = true;
}

void MaterialTextureTransferService::Shutdown()
{
	BT_ZONE_SCOPE("MaterialTextureTransferService::Shutdown");
	m_shuttingDown.store(true, std::memory_order_release);
	{
		std::scoped_lock lifeLock(m_life->mutex);
		m_life->service = nullptr;
	}
	m_pump.Stop();
	if (m_taskScope.Valid()) m_taskScope.CancelAndWait();
	uint64_t waitValue = 0;
	{
		std::scoped_lock lock(m_mutex);
		if (!m_initialized) return;
		waitValue = m_nextFenceValue;
	}
	if (waitValue != 0 && m_timeline && *m_timeline) (void)(*m_timeline)->HostWait(waitValue);
	ReapCompleted();
	std::scoped_lock lock(m_mutex);
	m_pending.clear();
	m_pendingReadbacks.clear();
	m_inFlight.clear();
	m_records.clear();
	if (m_timeline) m_timeline->Reset();
	m_timeline.reset();
	m_device = {};
	m_graphicsQueue = {};
	m_initialized = false;
}

std::shared_ptr<const br::render::TextureTransferArtifact>
MaterialTextureTransferService::EnsureTransferRecordLocked(
	const std::shared_ptr<org::PixelBuffer>& image)
{
	if (!image) return {};
	const auto id = image->GetGlobalResourceID();
	if (const auto found = m_records.find(id); found != m_records.end()) {
		return found->second.artifact;
	}
	auto transfer = std::make_shared<TransferState>();
	auto submissions = std::make_shared<br::render::GpuSubmissionSet>();
	auto timeline = m_timeline;
	br::render::GpuQueueSubmission queueSubmission{ timeline, 0 };
	queueSubmission.currentValue = [transfer] {
		return transfer->fenceValue.load(std::memory_order_acquire);
	};
	submissions->submissions.push_back(std::move(queueSubmission));
	submissions->isSubmitted = [transfer] {
		return transfer->state.load(std::memory_order_acquire) != State::Pending;
	};
	submissions->isComplete = [transfer, timeline] {
		const auto state = transfer->state.load(std::memory_order_acquire);
		if (state == State::Failed || state == State::Ready) return true;
		const auto value = transfer->fenceValue.load(std::memory_order_acquire);
		return state == State::InFlight && value != 0 && timeline && *timeline &&
			(*timeline)->GetCompletedValue() >= value;
	};
	submissions->isFailed = [transfer] {
		return transfer->state.load(std::memory_order_acquire) == State::Failed;
	};
	submissions->failure = [transfer] {
		std::lock_guard lock(transfer->callbackMutex);
		return transfer->error.empty() ? std::string{ "material texture transfer failed" }
			: transfer->error;
	};
	submissions->subscribe = [transfer](std::function<void()> callback) {
		if (!callback) return;
		bool invoke = false;
		{
			std::lock_guard lock(transfer->callbackMutex);
			if (transfer->state.load(std::memory_order_acquire) == State::Pending) {
				transfer->callbacks.push_back(std::move(callback));
			} else {
				invoke = true;
			}
		}
		if (invoke) callback();
	};
	auto artifact = std::make_shared<br::render::TextureTransferArtifact>();
	artifact->generation = id;
	artifact->gpuSubmissions = std::move(submissions);
	m_records.emplace(id, Record{ State::Pending, 0, transfer, artifact, image });
	return artifact;
}

void MaterialTextureTransferService::PublishTransferState(
	const std::shared_ptr<TransferState>& transfer, State state,
	std::uint64_t fenceValue, std::string error)
{
	if (!transfer) return;
	std::vector<std::function<void()>> callbacks;
	{
		std::lock_guard lock(transfer->callbackMutex);
		if (fenceValue != 0) transfer->fenceValue.store(fenceValue, std::memory_order_release);
		transfer->error = std::move(error);
		transfer->state.store(state, std::memory_order_release);
		callbacks.swap(transfer->callbacks);
	}
	for (auto& callback : callbacks) if (callback) callback();
}

std::shared_ptr<const br::render::TextureTransferArtifact>
MaterialTextureTransferService::EnqueueUpload(
	const std::shared_ptr<org::PixelBuffer>& image,
	org::TextureDescription description,
	TextureFactory::TextureInitialData initialData)
{
	BT_ZONE_SCOPE("MaterialTextureTransferService::EnqueueUpload");
	if (!image || initialData.Empty()) return {};
	std::shared_ptr<const br::render::TextureTransferArtifact> artifact;
	{
		std::scoped_lock lock(m_mutex);
		const bool existed = m_records.contains(image->GetGlobalResourceID());
		artifact = EnsureTransferRecordLocked(image);
		if (!existed) {
			image->SetGraphOwnership(org::Resource::GraphOwnership::ExternalImmutableShaderResource);
			m_pending.push_back({image, std::move(description), std::move(initialData), true});
			BT_PLOT("MaterialTextureTransfer.Pending", static_cast<int64_t>(m_pending.size()));
		}
	}
	Pump();
	return artifact;
}

std::shared_ptr<const br::render::TextureTransferArtifact>
MaterialTextureTransferService::EnsureShaderReady(const std::shared_ptr<org::PixelBuffer>& image)
{
	BT_ZONE_SCOPE("MaterialTextureTransferService::EnsureShaderReady");
	if (!image) return {};
	std::shared_ptr<const br::render::TextureTransferArtifact> artifact;
	{
		std::scoped_lock lock(m_mutex);
		// A job-processed image already has its record (AdoptJobProcessed): its graph hands it to shader-resource state.
		const bool existed = m_records.contains(image->GetGlobalResourceID());
		artifact = EnsureTransferRecordLocked(image);
		if (!existed) {
			image->SetGraphOwnership(org::Resource::GraphOwnership::ExternalImmutableShaderResource);
			m_pending.push_back({image, image->GetDescription(), {}, false});
		}
	}
	Pump();
	return artifact;
}

std::shared_ptr<const br::render::TextureTransferArtifact> MaterialTextureTransferService::AdoptJobProcessed(
	const std::shared_ptr<org::PixelBuffer>& image,
	const std::function<bool(std::function<void()>)>& whenReady)
{
	BT_ZONE_SCOPE("MaterialTextureTransferService::AdoptJobProcessed");
	if (!image) return {};
	std::shared_ptr<const br::render::TextureTransferArtifact> artifact;
	{
		std::scoped_lock lock(m_mutex);
		artifact = EnsureTransferRecordLocked(image);
	}
	std::weak_ptr<org::PixelBuffer> weak = image;
	auto complete = [life = m_life, weak] {
		const auto texture = weak.lock();
		if (!texture) return;
		std::scoped_lock lifeLock(life->mutex);
		if (life->service) life->service->CompleteJobProcessed(texture);
	};
	if (!whenReady || !whenReady(complete)) complete();
	return artifact;
}

void MaterialTextureTransferService::CompleteJobProcessed(const std::shared_ptr<org::PixelBuffer>& image)
{
	std::shared_ptr<TransferState> transfer;
	{
		std::scoped_lock lock(m_mutex);
		const auto record = m_records.find(image->GetGlobalResourceID());
		if (record == m_records.end() || record->second.state != State::Pending) return;
		record->second.state = State::Ready;
		transfer = record->second.transferState;
	}
	image->SetGraphOwnership(org::Resource::GraphOwnership::ExternalImmutableShaderResource);
	org::RangeSpec whole{};
	image->GetStateTracker()->Reset(
		whole,
		org::ResourceState{
			rhi::ResourceAccessType::ShaderResource,
			rhi::ResourceLayout::ShaderResource,
			rhi::ResourceSyncState::AllShading});
	PublishTransferState(transfer, State::Ready);
}

rhi::TextureBarrier MaterialTextureTransferService::MakeWholeTextureBarrier(
	const org::PixelBuffer& image,
	rhi::ResourceAccessType beforeAccess,
	rhi::ResourceAccessType afterAccess,
	rhi::ResourceLayout beforeLayout,
	rhi::ResourceLayout afterLayout,
	rhi::ResourceSyncState beforeSync,
	rhi::ResourceSyncState afterSync)
{
	rhi::TextureBarrier barrier{};
	barrier.texture = const_cast<org::PixelBuffer&>(image).GetAPIResource().GetHandle();
	barrier.range = {0, image.GetMipLevels(), 0, image.GetArraySize()};
	barrier.beforeAccess = beforeAccess;
	barrier.afterAccess = afterAccess;
	barrier.beforeLayout = beforeLayout;
	barrier.afterLayout = afterLayout;
	barrier.beforeSync = beforeSync;
	barrier.afterSync = afterSync;
	return barrier;
}

void MaterialTextureTransferService::SweepExpiredRecordsLocked(
	std::vector<std::shared_ptr<TransferState>>& abandoned)
{
	if (m_records.size() < m_recordSweepThreshold) return;
	for (auto record = m_records.begin(); record != m_records.end();) {
		if (!record->second.image.expired()) {
			++record;
			continue;
		}
		// Queued and in-flight work holds the image strongly, so only a cancelled
		// job-processed image can die unfinished. Nothing may wait on it forever.
		if (record->second.state != State::Ready && record->second.state != State::Failed) {
			abandoned.push_back(record->second.transferState);
		}
		record = m_records.erase(record);
	}
	m_recordSweepThreshold = (std::max)(kMinimumRecordSweepThreshold, m_records.size() * 2u);
	BT_PLOT("MaterialTextureTransfer.Records", static_cast<int64_t>(m_records.size()));
}

void MaterialTextureTransferService::ReapCompleted()
{
	struct ReadyTransfer {
		std::shared_ptr<org::PixelBuffer> image;
		std::shared_ptr<TransferState> transfer;
		std::uint64_t fenceValue = 0;
	};
	std::vector<ReadyTransfer> readyTransfers;
	std::vector<InFlightBatch::ReadbackCompletion> completedReadbacks;
	std::vector<std::shared_ptr<TransferState>> abandonedTransfers;
	{
		std::scoped_lock lock(m_mutex);
		if (!m_timeline || !*m_timeline) return;
		const uint64_t completed = (*m_timeline)->GetCompletedValue();
		for (size_t i = 0; i < m_inFlight.size();) {
			auto& batch = m_inFlight[i];
			if (completed < batch.fenceValue) {
				++i;
				continue;
			}
			for (const auto& image : batch.images) {
				if (!image) continue;
				const uint64_t id = image->GetGlobalResourceID();
				auto record = m_records.find(id);
				if (record == m_records.end() || record->second.fenceValue != batch.fenceValue) continue;
				record->second.state = State::Ready;
				readyTransfers.push_back({image, record->second.transferState, record->second.fenceValue});
			}
			for (auto& readback : batch.readbacks) {
				completedReadbacks.push_back(std::move(readback));
			}
			m_inFlight[i] = std::move(m_inFlight.back());
			m_inFlight.pop_back();
		}
		SweepExpiredRecordsLocked(abandonedTransfers);
	}
	for (const auto& transfer : abandonedTransfers) {
		PublishTransferState(transfer, State::Failed, 0, "image released before its transfer completed");
	}
	for (auto& ready : readyTransfers) {
		org::RangeSpec whole{};
		ready.image->GetStateTracker()->Reset(
			whole,
			org::ResourceState{
				rhi::ResourceAccessType::ShaderResource,
				rhi::ResourceLayout::ShaderResource,
				rhi::ResourceSyncState::AllShading});
		PublishTransferState(ready.transfer, State::Ready, ready.fenceValue);
	}
	for (auto& readback : completedReadbacks) {
			TaskSchedulerManager::GetInstance().Submit(
				TaskLane::Background,
				TaskDomain::Cleanup,
				"MaterialTextureTransferService::SaveReadback",
				[completion = std::move(readback)]() mutable { SaveReadbackToDds(std::move(completion)); });
	}
}

void MaterialTextureTransferService::Pump()
{
	BT_ZONE_SCOPE("MaterialTextureTransferService::Pump");
	if (m_shuttingDown.load(std::memory_order_acquire)) return;
	(void)m_pump.Notify();
}

void MaterialTextureTransferService::RejectPendingWork()
{
	std::vector<std::shared_ptr<TransferState>> transfers;
	{
		std::scoped_lock lock(m_mutex);
		for (const auto& request : m_pending) {
			if (!request.image) continue;
			const auto found = m_records.find(request.image->GetGlobalResourceID());
			if (found != m_records.end()) {
				found->second.state = State::Failed;
				transfers.push_back(found->second.transferState);
			}
		}
		m_pending.clear();
		m_pendingReadbacks.clear();
	}
	for (const auto& transfer : transfers) {
		PublishTransferState(transfer, State::Failed, 0, "transfer worker rejected by scheduler");
	}
}

void MaterialTextureTransferService::PumpWorker()
{
	BT_ZONE_SCOPE("MaterialTextureTransferService::PumpWorker");
	std::vector<Request> requests;
	std::vector<ReadbackRequest> readbacks;
	{
		BT_ZONE_SCOPE("MaterialTextureTransferService::PumpWorker::Detach");
		{
			std::scoped_lock lock(m_mutex);
			if (!m_initialized) return;
		}
		ReapCompleted();
		std::scoped_lock lock(m_mutex);
		if (m_pending.empty() && m_pendingReadbacks.empty()) return;
		requests.swap(m_pending);
		readbacks.swap(m_pendingReadbacks);
	}
	// Staging allocation, command recording and queue submission are deliberately
	// outside m_mutex. EnsureShaderReady only needs the record table and must not
	// queue behind an unrelated upload batch.
	auto failTransfer = [this](const std::shared_ptr<org::PixelBuffer>& image, std::string error) {
		if (!image) return;
		std::shared_ptr<TransferState> transfer;
		{
			std::scoped_lock lock(m_mutex);
			auto& record = m_records[image->GetGlobalResourceID()];
			record.state = State::Failed;
			transfer = record.transferState;
		}
		PublishTransferState(transfer, State::Failed, 0, std::move(error));
	};
	InFlightBatch batch{};
	if (rhi::Failed(m_device.CreateCommandAllocator(rhi::QueueKind::Graphics, batch.allocator)) ||
		rhi::Failed(m_device.CreateCommandList(rhi::QueueKind::Graphics, batch.allocator.Get(), batch.commandList))) {
		for (const auto& request : requests) {
			failTransfer(request.image, "failed to create transfer command list");
		}
		spdlog::error("MaterialTextureTransferService: failed to create graphics command list");
		return;
	}

	for (auto& request : requests) {
		if (!request.image || !request.image->HasValidBackingResource()) {
			if (request.image) failTransfer(request.image, "invalid texture transfer resource");
			continue;
		}
		try {
			if (request.upload) {
				if (request.description.imageDimensions.empty() || request.initialData.Empty()) {
					throw std::runtime_error("material texture upload has no subresource data");
				}
				rhi::VulkanDeviceInfo vulkanDeviceInfo{};
				const bool vulkanImageStartsUndefined = rhi::QueryNativeDevice(
					m_device,
					rhi::RHI_IID_VK_DEVICE,
					&vulkanDeviceInfo,
					sizeof(vulkanDeviceInfo));
				auto toCopy = MakeWholeTextureBarrier(
					*request.image,
					vulkanImageStartsUndefined ? rhi::ResourceAccessType::None : rhi::ResourceAccessType::Common,
					rhi::ResourceAccessType::CopyDest,
					vulkanImageStartsUndefined ? rhi::ResourceLayout::Undefined : rhi::ResourceLayout::Common,
					rhi::ResourceLayout::CopyDest,
					vulkanImageStartsUndefined ? rhi::ResourceSyncState::None : rhi::ResourceSyncState::All,
					rhi::ResourceSyncState::Copy);
				rhi::BarrierBatch barriers{};
				barriers.textures = {&toCopy, 1};
				batch.commandList->Barriers(barriers);

				const uint32_t mipLevels = request.image->GetMipLevels();
				const uint32_t arraySlices = request.image->GetArraySize();
				auto subresources = BuildSubresources(request.description, request.initialData, mipLevels, arraySlices);
				auto destination = request.image->GetAPIResource();
				auto staging = rhi::helpers::UpdateTextureSubresources(
					m_device,
					batch.commandList.Get(),
					destination,
					request.description.format,
					request.description.imageDimensions[0].width,
					request.description.imageDimensions[0].height,
					1,
					mipLevels,
					arraySlices,
					{subresources.data(), static_cast<uint32_t>(subresources.size())});
				if (!staging) {
					throw std::runtime_error("material texture staging allocation failed");
				}
				batch.stagingResources.push_back(std::move(staging));
			}

			auto toShader = MakeWholeTextureBarrier(
				*request.image,
				request.upload ? rhi::ResourceAccessType::CopyDest : rhi::ResourceAccessType::Common,
				rhi::ResourceAccessType::ShaderResource,
				request.upload ? rhi::ResourceLayout::CopyDest : rhi::ResourceLayout::Common,
				rhi::ResourceLayout::ShaderResource,
				request.upload ? rhi::ResourceSyncState::Copy : rhi::ResourceSyncState::All,
				rhi::ResourceSyncState::AllShading);
			rhi::BarrierBatch barriers{};
			barriers.textures = {&toShader, 1};
			batch.commandList->Barriers(barriers);
			batch.images.push_back(request.image);
		}
		catch (const std::exception& ex) {
			failTransfer(request.image, ex.what());
			spdlog::error("Material texture transfer recording failed for '{}' id={}: {}",
				request.image->GetName(), request.image->GetGlobalResourceID(), ex.what());
		}
	}

	for (auto& request : readbacks) {
		if (!request.image || !request.image->HasValidBackingResource()) continue;
		bool ready = false;
		{
			std::scoped_lock lock(m_mutex);
			const auto record = m_records.find(request.image->GetGlobalResourceID());
			ready = record != m_records.end() && record->second.state == State::Ready;
			if (!ready) m_pendingReadbacks.push_back(std::move(request));
		}
		if (!ready) {
			continue;
		}
		const uint32_t mipLevels = request.image->GetMipLevels();
		std::vector<rhi::CopyableFootprint> footprints(mipLevels);
		rhi::FootprintRangeDesc range{};
		range.texture = request.image->GetAPIResource().GetHandle();
		range.mipCount = mipLevels;
		range.arraySize = 1;
		const auto footprintInfo = m_device.GetCopyableFootprints(
			range, footprints.data(), static_cast<uint32_t>(footprints.size()));
		if (footprintInfo.count != mipLevels || footprintInfo.totalBytes == 0) continue;
		auto buffer = org::Buffer::CreateShared(rhi::ContentLifetime::Transient, rhi::HeapType::Readback, footprintInfo.totalBytes);
		buffer->SetName("External material texture readback");
		auto toCopy = MakeWholeTextureBarrier(
			*request.image,
			rhi::ResourceAccessType::ShaderResource, rhi::ResourceAccessType::CopySource,
			rhi::ResourceLayout::ShaderResource, rhi::ResourceLayout::CopySource,
			rhi::ResourceSyncState::AllShading, rhi::ResourceSyncState::Copy);
		rhi::BarrierBatch before{};
		before.textures = {&toCopy, 1};
		batch.commandList->Barriers(before);
		for (uint32_t mip = 0; mip < mipLevels; ++mip) {
			rhi::BufferTextureCopyFootprint copy{};
			copy.texture = request.image->GetAPIResource().GetHandle();
			copy.buffer = buffer->GetAPIResource().GetHandle();
			copy.mip = mip;
			copy.footprint = footprints[mip];
			batch.commandList->CopyTextureToBuffer(copy);
		}
		auto toShader = MakeWholeTextureBarrier(
			*request.image,
			rhi::ResourceAccessType::CopySource, rhi::ResourceAccessType::ShaderResource,
			rhi::ResourceLayout::CopySource, rhi::ResourceLayout::ShaderResource,
			rhi::ResourceSyncState::Copy, rhi::ResourceSyncState::AllShading);
		rhi::BarrierBatch after{};
		after.textures = {&toShader, 1};
		batch.commandList->Barriers(after);
		batch.readbacks.push_back({
			.buffer = std::move(buffer),
			.footprints = std::move(footprints),
			.width = request.image->GetWidth(),
			.height = request.image->GetHeight(),
			.mipLevels = mipLevels,
			.format = request.image->GetFormat(),
			.bufferSize = footprintInfo.totalBytes,
			.outputFile = std::move(request.outputFile),
			.callback = std::move(request.callback)});
	}

	if (batch.images.empty() && batch.readbacks.empty()) return;
	batch.commandList->End();
	{
		std::scoped_lock lock(m_mutex);
		batch.fenceValue = ++m_nextFenceValue;
	}
	auto commandList = batch.commandList.Get();
	if (rhi::Failed(m_graphicsQueue.Submit({&commandList, 1}))) {
		for (const auto& image : batch.images) {
			failTransfer(image, "graphics submission failed");
		}
		spdlog::error("MaterialTextureTransferService: graphics submission failed");
		return;
	}
	if (!m_timeline || !*m_timeline ||
		rhi::Failed(m_graphicsQueue.Signal({(*m_timeline)->GetHandle(), batch.fenceValue}))) {
		// Submission already transferred ownership to the queue.  Keep every
		// allocation alive and force completion before marking the ticket failed. The frame host's submission thread goes first,
		// so nothing it holds reaches the queue during the wait.
		DeviceManager::GetInstance().DrainSubmissions("MaterialTextureTransferService WaitIdle");
		(void)m_device.WaitIdle();
		for (const auto& image : batch.images) {
			failTransfer(image, "completion signal failed");
		}
		spdlog::error("MaterialTextureTransferService: completion signal failed; graphics queue was drained safely");
		return;
	}
	const auto submittedFenceValue = batch.fenceValue;
	std::vector<std::shared_ptr<TransferState>> submittedTransfers;
	{
		std::scoped_lock lock(m_mutex);
		for (const auto& image : batch.images) {
			auto& record = m_records[image->GetGlobalResourceID()];
			record.state = State::InFlight;
			record.fenceValue = batch.fenceValue;
			submittedTransfers.push_back(record.transferState);
		}
		m_inFlight.push_back(std::move(batch));
	}
	for (const auto& transfer : submittedTransfers) {
		PublishTransferState(transfer, State::InFlight, submittedFenceValue);
	}
	// Completion is itself mailbox work. It must not depend on an unrelated
	// future upload happening to pump the service again.
	auto timeline = m_timeline;
	const bool completionScheduled = TaskSchedulerManager::GetInstance().SubmitBlockingIo(
		m_taskScope, TaskDomain::TextureProcessing,
		"MaterialTextureTransferService::AwaitCompletion",
		[timeline, submittedFenceValue](const br::TaskContext& context) {
			if (!context.StopRequested() && timeline && *timeline) {
				(void)(*timeline)->HostWait(submittedFenceValue);
			}
		},
		TaskLane::Streaming,
		[this](const br::TaskContext& context) {
			if (!context.StopRequested()) Pump();
		});
	if (!completionScheduled && !m_shuttingDown.load(std::memory_order_acquire)) {
		spdlog::error("MaterialTextureTransferService: failed to schedule completion notification");
	}
	BT_PLOT("MaterialTextureTransfer.Submitted", static_cast<int64_t>(submittedTransfers.size()));
}

bool MaterialTextureTransferService::IsShaderReady(const std::shared_ptr<org::PixelBuffer>& image) const
{
	if (!image) return false;
	std::unique_lock lock(m_mutex, std::try_to_lock);
	if (!lock.owns_lock()) return false;
	const auto it = m_records.find(image->GetGlobalResourceID());
	return it != m_records.end() && it->second.state == State::Ready;
}

std::shared_ptr<const br::render::GpuSubmissionSet>
MaterialTextureTransferService::ShaderReadySubmission(
	const std::shared_ptr<org::PixelBuffer>& image) const
{
	if (!image) return {};
	std::unique_lock lock(m_mutex, std::try_to_lock);
	if (!lock.owns_lock()) return {};
	const auto found = m_records.find(image->GetGlobalResourceID());
	if (found == m_records.end() ||
		(found->second.state != State::InFlight && found->second.state != State::Ready) ||
		found->second.fenceValue == 0 || !m_timeline || !*m_timeline) return {};
	auto timeline = m_timeline;
	const auto value = found->second.fenceValue;
	auto result = std::make_shared<br::render::GpuSubmissionSet>();
	result->submissions.push_back({ timeline, value });
	result->isComplete = [timeline, value] {
		return timeline && *timeline && (*timeline)->GetCompletedValue() >= value;
	};
	result->describe = [value] {
		return std::format("material-texture-transfer value={}", value);
	};
	return result;
}

bool MaterialTextureTransferService::HasFailed(const std::shared_ptr<org::PixelBuffer>& image) const
{
	if (!image) return true;
	std::unique_lock lock(m_mutex, std::try_to_lock);
	if (!lock.owns_lock()) return false;
	const auto it = m_records.find(image->GetGlobalResourceID());
	return it != m_records.end() && it->second.state == State::Failed;
}
