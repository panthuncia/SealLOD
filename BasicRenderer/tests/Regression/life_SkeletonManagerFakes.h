#pragma once
// Buffers without a device for life_SkeletonManagerThreads.cpp, which compiles its own copy of SkeletonManager.cpp against them.
// Like the real buffers' owner tables, they are not safe to call from two threads at once: the manager must see to that.
// The real headers come first, so that only what is included after this file sees the replaced names.
#include <ORGModuleServices/Buffers/DynamicBuffer.h>
#include <BasicRenderer/Extensions/Buffers/DynamicBuffer.h>
#include <BasicRenderer/Extensions/Resources/DynamicStructuredBuffer.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace life {

inline std::atomic<int> badBufferCalls = 0; // A range freed twice, a row past the end, or two calls on one buffer at once.

class Entered {
public:
	explicit Entered(std::atomic<int>& inside) : m_inside(inside) { if (m_inside.fetch_add(1) != 0) ++badBufferCalls; }
	~Entered() { m_inside.fetch_sub(1); }
private:
	std::atomic<int>& m_inside;
};

class FakeResource : public org::Resource, public org::IHasMemoryMetadata {
public:
	rhi::Resource GetAPIResource() override { return {}; }
	rhi::BarrierBatch GetEnhancedBarrierGroup(org::RangeSpec, rhi::ResourceAccessType, rhi::ResourceAccessType, rhi::ResourceLayout,
		rhi::ResourceLayout, rhi::ResourceSyncState, rhi::ResourceSyncState) override { return {}; }
	org::SymbolicTracker* GetStateTracker() override { return nullptr; }
protected:
	std::atomic<int> m_inside = 0;
private:
	void ApplyMetadataComponentBundle(const org::EntityComponentBundle&) override {}
};

} // namespace life

namespace org {

class LifeFakeDynamicBuffer final : public life::FakeResource {
public:
	static std::shared_ptr<LifeFakeDynamicBuffer> CreateShared(size_t, size_t = 64, std::string = "", bool = false, bool = false) {
		return std::make_shared<LifeFakeDynamicBuffer>();
	}
	std::unique_ptr<BufferView> Allocate(size_t size, size_t elementSize) {
		life::Entered entered(m_inside);
		size_t offset = 0; // First fit.
		for (const auto& [begin, bytes] : m_ranges) {
			if (begin - offset >= size) break;
			offset = begin + bytes;
		}
		m_ranges.emplace(offset, size);
		return BufferView::CreateUnique({}, offset, size, elementSize);
	}
	std::unique_ptr<BufferView> AddData(const void*, size_t size, size_t elementSize) { return Allocate(size, elementSize); }
	void Deallocate(const BufferView* view) {
		life::Entered entered(m_inside);
		if (m_ranges.erase(view->GetOffset()) != 1) ++life::badBufferCalls;
	}
	size_t Ranges() const { return m_ranges.size(); }

	void EnableVersionedGraphJournal() {}
	void SetVersionedGraphExclusive(bool) {}
	void SetVersionedGraphBackingPool(const std::shared_ptr<const org::services::BackingPool>&) {}
	org::services::BufferJournal::Capture CaptureVersionedGraphState() const { return {}; }
	template<class Version> void AcknowledgeVersionedGraphState(const Version&) {}
	std::vector<std::byte> CaptureCpuShadowBytes() const { return {}; }

private:
	std::map<size_t, size_t> m_ranges;
};

} // namespace org

template<class T>
class LifeFakeStructuredBuffer final : public life::FakeResource {
public:
	static std::shared_ptr<LifeFakeStructuredBuffer> CreateShared(uint32_t capacity, std::string = "", bool = false) {
		auto made = std::make_shared<LifeFakeStructuredBuffer>();
		made->m_rows.resize(capacity);
		return made;
	}
	const T& operator[](uint32_t index) const { return m_rows.at(index); }
	void UpdateAt(uint32_t index, const T& row) {
		life::Entered entered(m_inside);
		if (index < m_rows.size()) m_rows[index] = row;
		else ++life::badBufferCalls;
	}
	void EnsureSize(size_t count) {
		life::Entered entered(m_inside);
		if (m_rows.size() < count) m_rows.resize(count);
	}
	std::vector<std::byte> CaptureCpuShadowBytes() const { return {}; }

private:
	std::vector<T> m_rows;
};

#define DynamicBuffer LifeFakeDynamicBuffer
#define DynamicStructuredBuffer LifeFakeStructuredBuffer
#define SkeletonManager LifeSkeletonManager // The library has the real one.
