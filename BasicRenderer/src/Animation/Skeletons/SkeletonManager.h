#pragma once

#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>

#include <array>
#include <atomic>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Resources/ResourceIdentifier.h"
#include "Resources/Resource.h"
#include "Interfaces/IResourceResolver.h"
#include "Interfaces/IResourceProvider.h"
#include "Render/Runtime/IUploadService.h"
#include "Render/Runtime/UploadTypes.h"
#include "BasicRenderer/Extensions/Buffers/DynamicBuffer.h"
#include <BasicRenderer/Extensions/Resources/DynamicStructuredBuffer.h>
#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include "BasicRenderer/Extensions/WindPaletteService.h"
#include <BasicRenderer/Assets/ClusterLODTypes.h>
#include "Utilities/RunAllocator.h"

class Skeleton; // base skeleton asset or instance
namespace org { class BufferView; }
namespace org::runtime { class IUploadService; }

// The template publication lane acquires and releases the instances of wind types while the render thread acquires, releases and
// uploads those of posed objects. Every method takes m_mutex for the records and holds it only briefly: never across a ParallelFor,
// whose caller may run a task that takes it as well.
class SkeletonManager : public org::IResourceProvider, public br::render::IWindPaletteService {
public:
	using TransientWindRegion = br::render::TransientWindRegion;
	struct ActiveInstanceView {
		std::shared_ptr<Skeleton> baseSkeleton;
		uint32_t instanceSlot = 0xFFFFFFFFu;
		uint32_t transformOffsetMatrices = 0u;
		uint32_t inverseSkinOffsetMatrices = 0u;
		uint32_t boneCount = 0u;
	};

    static std::unique_ptr<SkeletonManager> CreateUnique(std::shared_ptr<org::runtime::IUploadService> uploadService = {},
        uint32_t transientWindMatrixCapacity = 0) {
        return std::unique_ptr<SkeletonManager>(new SkeletonManager(
            std::move(uploadService), transientWindMatrixCapacity));
    }
    static std::shared_ptr<SkeletonManager> CreateShared(std::shared_ptr<org::runtime::IUploadService> uploadService = {},
        uint32_t transientWindMatrixCapacity = 0) {
        return std::shared_ptr<SkeletonManager>(new SkeletonManager(
            std::move(uploadService), transientWindMatrixCapacity));
    }
    ~SkeletonManager();

    // Called when a renderable becomes active/inactive and references a skinning instance.
    // Multiple renderables may call Acquire/Release for the same instance. Any thread. Whoever acquired an instance keeps it alive
    // until its release has returned. The instances of one renderable get neighbouring slots in their order, the first of which is
    // returned; an instance belongs to one such run, and whoever acquires it again names the whole run. Each is released by itself.
    uint32_t AcquireSkinningInstances(std::span<const std::shared_ptr<Skeleton>> skinningInstances);
    void     ReleaseSkinningInstance(Skeleton* skinningInstance);
    // The row of the inverse bind matrix buffer that holds the transform, for SkinnedAssemblyPlacementGPU::slotTransformIndex. Equal
    // transforms share one; every acquisition is given back.
    uint32_t AcquireSlotTransform(const org::clod::ClusterLODAssemblyTransform& toRoot);
    void     ReleaseSlotTransform(uint32_t index);
    std::weak_ptr<std::atomic_bool> GetLifetimeToken() const noexcept { return m_lifetimeToken; }
    void SetUploadService(std::shared_ptr<org::runtime::IUploadService> uploadService);

    // Tick animations for all active skeletons
    void TickAnimations(float elapsedSeconds);
	// Advances palette history once per rendered frame. CPU-driven instances
	// collapse previous to current until a new pose is uploaded; procedural wind
	// flips between its two fixed-capacity matrix regions.
	void BeginFrame(uint64_t frameNumber);

    // Upload pose for a specific instance (or call UpdateAllDirtyInstances once per frame).
    void UpdateInstanceTransforms(Skeleton& skinningInstance);
    void UpdateAllDirtyInstances();
	std::vector<ActiveInstanceView> GetActiveInstanceViews() const;
	uint64_t GetActiveInstanceRevision() const noexcept { return m_activeInstanceRevision.load(std::memory_order_acquire); }
    std::vector<std::shared_ptr<const std::vector<std::byte>>> CapturePoseTableImages() const;
    // Journal capture of the immutable inverse-bind table for the posted pose
    // publication; no CPU copy and no hash.
    br::render::VersionedGpuBufferJournal::Capture CaptureInverseBindGraphState() const;
    void AcknowledgeInverseBindGraphState(
        const std::shared_ptr<const br::render::PublishedGpuBufferVersion>& version);
    // The inverse-bind family's pool: acknowledgement keeps the journal's writes back to its trim floor.
    void SetInverseBindBackingPool(const std::shared_ptr<const br::render::VersionedGpuBufferBackingPool>& pool);
	TransientWindRegion ReserveTransientWindRegion(uint32_t matrixCapacity) override;
	void EnsureTransientWindInstanceSlots(uint32_t drawRecordCapacity) override;
	void SetWindReach(uint32_t instanceSlot, float reach) override;
	bool FindSlotTransform(uint32_t index, org::clod::ClusterLODAssemblyTransform& toRoot) const override;

    // IResourceProvider
    std::shared_ptr<org::Resource> ProvideResource(org::ResourceIdentifier const& key) override;
    std::vector<org::ResourceIdentifier> GetSupportedKeys() override;
    std::vector<org::ResourceIdentifier> GetSupportedResolverKeys() override;
    std::shared_ptr<org::IResourceResolver> ProvideResolver(org::ResourceIdentifier const& key) override;

private:
    explicit SkeletonManager(std::shared_ptr<org::runtime::IUploadService> uploadService,
        uint32_t transientWindMatrixCapacity);
    org::runtime::IUploadService& UploadService() const;

    struct BaseRecord {
        std::unique_ptr<org::BufferView> invBindView;
        uint32_t boneCount = 0;
        uint32_t refCount = 0;
        // cached matrix offset (index, not bytes)
        uint32_t invBindOffsetMatrices = 0;
    };

    struct InstanceRecord {
        std::unique_ptr<org::BufferView> transformsView;
        std::unique_ptr<org::BufferView> inverseSkinView;
        uint32_t boneCount = 0;
        uint32_t refCount = 0;

        uint32_t instanceSlot = 0xFFFFFFFF;
        bool dirty = true;

        const Skeleton* base = nullptr;

        uint32_t transformOffsetMatrices = 0;
		uint32_t previousTransformOffsetMatrices = 0;
		uint32_t transformOffsetsMatrices[2]{};
		uint32_t currentTransformIndex = 0;
		bool hasTransformHistory = false;
        uint32_t invBindOffsetMatrices = 0;
        uint32_t inverseSkinOffsetMatrices = 0;
    };

private:
    // Each expects m_mutex to be held, as AcquireBase and what follows it.
    void RebuildIterationList();

    // Global packed buffers
    std::shared_ptr<org::DynamicBuffer> m_inverseBindMatrices;  // float4x4[]
    std::shared_ptr<org::DynamicBuffer> m_boneTransforms;       // float4x4[]
    std::shared_ptr<org::DynamicBuffer> m_inverseSkinMatrices;  // float4x4[]
	std::shared_ptr<DynamicStructuredBuffer<SkinningInstanceGPUInfo>> m_instanceInfo; // slot -> offsets/count
	std::unique_ptr<org::BufferView> m_transientWindTransformsView;
	std::unique_ptr<org::BufferView> m_transientWindInverseSkinView;
	TransientWindRegion m_transientWindRegion{};
	uint32_t m_transientWindAllocationBaseMatrices = 0;
	uint64_t m_lastBegunFrame = std::numeric_limits<uint64_t>::max();
	std::atomic<uint64_t> m_activeInstanceRevision{ 0 };

    // Resource provider map
    std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::Resource>, org::ResourceIdentifier::Hasher> m_resources;
    std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::IResourceResolver>, org::ResourceIdentifier::Hasher> m_resolvers;
    std::shared_ptr<std::atomic_bool> m_lifetimeToken;
    std::shared_ptr<org::runtime::IUploadService> m_uploadService;

    // The records, the lists and scratch below them that name instances, the slots, m_instanceInfo's rows and the wind region.
    mutable std::mutex m_mutex;

    // Records
    std::unordered_map<const Skeleton*, BaseRecord>    m_bases;
    std::unordered_map<const Skeleton*, InstanceRecord> m_instances;

    // The instances whose palette the CPU makes. Procedural wind makes its own on the GPU, so a skeleton it moves leaves the list
    // once its rest pose was uploaded: a forest costs the CPU nothing in a frame.
    struct InstanceEntry {
        Skeleton* skeleton;
        InstanceRecord* record;
    };
    std::vector<InstanceEntry> m_iterationList;
    bool m_iterationListDirty = true;
    // Instances whose palette was uploaded last frame: the only ones whose
    // previous/current offsets need resynchronising in BeginFrame.
    std::vector<const Skeleton*> m_uploadedLastFrame;
    // Render thread only, like the matrix scratch.
    std::vector<std::shared_ptr<Skeleton>> m_animatedScratch;
    std::vector<DirectX::XMMATRIX> m_skinScratch;
    std::vector<DirectX::XMMATRIX> m_inverseSkinScratch;
    std::vector<org::runtime::UploadRegion> m_uploadRegionScratch;

    RunAllocator m_instanceSlots;

    struct SlotTransformRecord {
        std::unique_ptr<org::BufferView> view;
        uint32_t refCount = 0;
    };
    using SlotTransformKey = std::array<float, 12>;
    std::map<SlotTransformKey, SlotTransformRecord> m_slotTransforms;
    std::unordered_map<uint32_t, SlotTransformKey> m_slotTransformKeys; // by row

private:
    BaseRecord& AcquireBase(const std::shared_ptr<Skeleton>& baseSkeleton);
    void           ReleaseBase(const Skeleton* baseSkeleton);

    void           AddInstance(const std::shared_ptr<Skeleton>& skinningInstance, uint32_t instanceSlot);

    static constexpr uint32_t kInvalidSlot = 0xFFFFFFFF;
};
