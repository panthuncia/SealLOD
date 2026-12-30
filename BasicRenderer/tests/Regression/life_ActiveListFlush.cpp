// The active skinned placements: a publication worker appends to the list while the render thread flushes the staged ranges.
// Without a common lock the flush takes the vector of staged ranges while the worker grows it, which frees a block twice, and reads the
// CPU shadow while the worker replaces it.
//
// CPU only, no device: SortedUnsignedIntBuffer is compiled here with a backing that is only a size and grows at once.
// Returns 0 pass, 1 the bug is present (it may also crash), 2 a broken control.
#include <BasicRenderer/Extensions/Buffers/StructuredBackingFlags.h>
#include "Render/Runtime/IUploadPolicyService.h"
#include "Render/Runtime/IUploadService.h"
#include "Render/Runtime/UploadPolicyServiceAccess.h"
#include "Resources/GPUBacking/GpuBufferBacking.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/Buffers/DynamicBufferBase.h"
#include "Interfaces/IHasMemoryMetadata.h"
#include "Runtime/Device/DeviceManager.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <exception>
#include <mutex>
#include <optional>
#include <spdlog/spdlog.h>
#include <thread>
#include <utility>
#include <vector>

// Everything above keeps its names. The buffer below gets its own and stands on a backing that is only a size.
namespace org {
struct LifeNoBacking {
	void SetName(const char*) {}
	template<class... Args> static std::unique_ptr<LifeNoBacking> CreateUnique(Args&&...) { return std::make_unique<LifeNoBacking>(); }
};
struct LifeResizeResult {
	std::unique_ptr<LifeNoBacking> backing;
	std::exception_ptr exception;
	uint64_t byteSize = 0;
};
// Ready as soon as it is asked for.
class LifeResizeState {
public:
	void Request(const AsyncBufferBackingResizeRequest& request) {
		std::scoped_lock lock(m_mutex);
		m_bytes = (std::max)(m_bytes, static_cast<uint64_t>(request.byteSize));
	}
	std::optional<LifeResizeResult> ConsumeReady(bool) {
		std::scoped_lock lock(m_mutex);
		if (m_bytes == 0) return std::nullopt;
		return LifeResizeResult{ std::make_unique<LifeNoBacking>(), nullptr, std::exchange(m_bytes, 0) };
	}
	bool HasPending() const {
		std::scoped_lock lock(m_mutex);
		return m_bytes != 0;
	}
private:
	mutable std::mutex m_mutex;
	uint64_t m_bytes = 0;
};
}
#define AsyncBufferBackingResizeState LifeResizeState
#define SortedUnsignedIntBuffer LifeSortedBuffer
#define GpuBufferBacking LifeNoBacking
#define SetBacking(backing, bytes) (m_bufferSize = (bytes), (void)(backing))
#define SetDescriptorRequirements(requirements) (void)(requirements)
#include <BasicRenderer/Extensions/Buffers/SortedUnsignedIntBuffer.h>
#include "Runtime/Resources/Buffers/SortedUnsignedIntBuffer.cpp"

namespace {

using Entry = SortedUnsignedIntBuffer::ActiveDrawSetEntry;
constexpr uint32_t kFirstCapacity = 64, kMostEntries = 1u << 15, kPerAppend = 3, kAppends = 8000;
constexpr int kRounds = 60;

// What a GPU buffer would hold.
class MirrorUploads final : public org::runtime::IUploadService {
public:
	std::vector<std::byte> bytes = std::vector<std::byte>(kMostEntries * 2 * sizeof(Entry));

	void UploadData(const void* data, size_t size, org::runtime::UploadTarget, size_t offset, const char*, int) override {
		std::memcpy(bytes.data() + offset, data, size);
	}
	void PostTextureSubresources(org::runtime::UploadTarget, rhi::Format, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
		std::shared_ptr<const std::vector<rhi::helpers::SubresourceData>>, std::shared_ptr<const void>, const char*, int) override {}
	void Initialize() override {}
	void SetUploadResolveContext(org::runtime::UploadResolveContext) override {}
	std::shared_ptr<org::RenderPass> GetUploadPass() const override { return nullptr; }
	void UploadTextureSubresources(org::runtime::UploadTarget, rhi::Format, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
		const rhi::helpers::SubresourceData*, uint32_t, const char*, int) override {}
	void QueueResourceCopy(const std::shared_ptr<org::Resource>&, const std::shared_ptr<org::Resource>&, size_t) override {}
	void ProcessDeferredReleases(uint32_t) override {}
	std::shared_ptr<org::TrackedUploadTicket> QueueTrackedStreamingUploadSegments(std::span<const org::StreamingUploadSegment>, size_t,
		org::WorkerOwnedDestination, size_t) override { return nullptr; }
	void Cleanup() override {}
};

size_t WrongRows(const SortedUnsignedIntBuffer& list, const MirrorUploads& uploads) {
	const auto entries = list.SnapshotActiveEntries();
	size_t wrong = 0;
	for (size_t i = 0; i < entries.size(); ++i) wrong += std::memcmp(&entries[i], uploads.bytes.data() + i * sizeof(Entry), sizeof(Entry)) != 0;
	return wrong;
}

} // namespace

int main() {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	const auto uploads = std::make_shared<MirrorUploads>();
	const auto policy = org::runtime::CreateDefaultUploadPolicyService(uploads);
	org::runtime::SetActiveUploadPolicyService(policy.get());
	auto list = SortedUnsignedIntBuffer::CreateActiveDrawSetShared(kFirstCapacity, "active");

	list->AppendActiveEntries({ { 1, 1 }, { 2, 1 } });
	const size_t before = WrongRows(*list, *uploads);
	policy->FlushAll();
	if (before != 2 || WrongRows(*list, *uploads) != 0) {
		std::puts("CONTROL broken: an append isn't staged until the flush");
		return 2;
	}
	std::puts("CONTROL ok");

	int frames = 0;
	size_t wrong = 0, entriesAtEnd = 0;
	for (int round = 0; round < kRounds; ++round) {
		list = SortedUnsignedIntBuffer::CreateActiveDrawSetShared(kFirstCapacity, "active");
		std::atomic<bool> flushing = false, appended = false;
		std::thread worker([&] {
			while (!flushing) std::this_thread::yield();
			std::vector<Entry> entries(kPerAppend);
			for (uint32_t i = 0; i < kAppends; ++i) {
				for (uint32_t k = 0; k < kPerAppend; ++k) entries[k] = { i * kPerAppend + k, i + 2 };
				list->AppendActiveEntries(entries);
			}
			appended = true;
		});
		const auto frame = [&] {
			{
				org::BufferBase::ScopedBackingMutation frameBoundary;
				if (list->HasPendingBackingResize()) (void)list->PublishPendingBackingResize(false);
			}
			org::runtime::BeginUploadPolicyFrame();
			org::runtime::FlushUploadPolicies();
			++frames;
		};
		while (!appended) {
			flushing = true;
			frame();
		}
		worker.join();
		frame();
		frame();
		wrong += WrongRows(*list, *uploads);
		entriesAtEnd = list->Size();
	}
	list.reset();
	org::runtime::SetActiveUploadPolicyService(nullptr);

	std::printf("%d rounds, %d frames, %zu entries each, %zu rows never uploaded\n", kRounds, frames, entriesAtEnd, wrong);
	const bool good = wrong == 0 && entriesAtEnd == size_t(kAppends) * kPerAppend;
	std::puts(good ? "PASS" : "BUG: rows that a worker staged were lost");
	return good ? 0 : 1;
}
