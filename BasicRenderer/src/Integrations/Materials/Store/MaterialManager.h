#pragma once

#include <array>
#include <optional>
#include <atomic>
#include <memory>
#include <mutex>
#include <chrono>
#include <functional>
#include <cstring>
#include <string>
#include <unordered_set>

#include <tbb/concurrent_queue.h>


#include "BasicRenderer/Assets/Material.h"
#include <BasicRenderer/Streaming/MaterialRequests.h>
#include <BasicRenderer/Diagnostics/MaterialTextureStreamingStats.h>
#include "Interfaces/IResourceProvider.h"
#include <BasicRenderer/Extensions/Resources/DynamicStructuredBuffer.h>
#include <BasicRenderer/Extensions/IndirectCommand.h>
#include "Assets/Textures/Streaming/ITextureStreamingFeedbackService.h"
#include "Integrations/Materials/Evaluation/MaterialCompileFlagsSlotRegistry.h"
#include "Integrations/Materials/Store/MaterialStateArtifacts.h"
#include <Materials/SlabProgramRegistry.h>
#include <Materials/MaterialBindingSpans.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"
#include <BasicRenderer/Extensions/Resources/PublishedStateResourceResolver.h>
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include <SlabCore/MaterialCoverage.h>

namespace org::runtime {
class IUploadService;
class IDescriptorService;
}
namespace org { class DynamicGloballyIndexedResource; }
namespace br::render { class RendererStateRequestService; }

class TextureFactory;
class TextureStreamingManager;
namespace org { class CopyPass; }

// Manages buffers for per-material-compile-flag work (e.g., visibility buffer per-material)
class MaterialManager : public org::IResourceProvider, public ITextureStreamingFeedbackService {
public:
	~MaterialManager();
	static std::unique_ptr<MaterialManager> CreateUnique() {
		return std::unique_ptr<MaterialManager>(new MaterialManager());
	}
	unsigned int AcquireCompileFlagsSlot(MaterialCompileFlags flags, unsigned int count = 1u);
	bool ReleaseCompileFlagsSlot(MaterialCompileFlags flags, unsigned int count = 1u);
	bool TryGetCompileFlagsSlot(MaterialCompileFlags flags, unsigned int& slot) const;
	unsigned int GetMaterialSlot(unsigned int materialID, std::optional<PerMaterialCB> data = std::nullopt);
	unsigned int AcquireRasterBucket(MaterialRasterFlags rasterFlags, unsigned int count = 1u);
	void ReleaseRasterBucket(MaterialRasterFlags rasterFlags);

	unsigned int IncrementMaterialUsageCount(Material& material,
		bool refreshTextureBindings = false, unsigned int count = 1u);
	br::render::MaterialUsageCapture CaptureMaterialUsage(
		Material& material, unsigned int count, bool refreshTextureBindings);
	std::shared_ptr<const br::render::MaterialUsageReservation> ReserveMaterialUsage(
		const std::vector<br::render::MaterialUsageCapture>& captures);
	void RegisterMaterialSource(const std::shared_ptr<Material>& material);
	// Appends the texture display gates (see TextureDisplayGateAddress) a renderable
	// drawn with this material must wait for: every streamed texture it samples must
	// be bound to a real image, coverage-preserving if the material is alpha-tested,
	// or have explicitly failed. Duplicates already in the list are skipped.
	static void AppendTextureDisplayRequirements(
		const Material& material, std::vector<br::render::ArtifactRequirement>& requirements);
	bool ApplyMaterialRowArtifact(const br::render::MaterialRowArtifact& row);
	void DecrementMaterialUsageCount(const Material& material);
	void InitializeTextureStreaming(TextureFactory& textureFactory, uint32_t framesInFlight);
	void ShutdownTextureStreaming();
	void BeginTextureStreamingFeedbackFrame(uint64_t frameIndex);
	void ProcessPendingMaterialUpdates(uint64_t frameIndex);
	void AcknowledgePublishedTextureImageTable(
		const std::shared_ptr<const br::render::PublishedRendererState>& published);
	void SubmitTextureStreamingFeedbackReadback(org::ExternalClient& client, uint32_t queueSlot) override;
	void SetTextureStreamingFeedbackSuppressed(bool suppressed) { m_textureStreamingFeedbackSuppressed = suppressed; }
	MaterialTextureStreamingStats GetMaterialTextureStreamingStats() const;
	// Rows the material tables can hold; every published material index is below it.
	unsigned int GetMaterialBufferCapacity() const { return m_materialBufferCapacity.load(std::memory_order_acquire); }
	MaterialTextureStreamingReadinessStats GetMaterialTextureStreamingReadinessStats() const;
	void RegisterStreamingTexture(const std::shared_ptr<TextureAsset>& texture, TextureFactory& textureFactory);
	TextureStreamingManager* GetTextureStreamingManager() const { return m_textureStreamingManager.get(); }
	// Slab programs named by the journaled slab rows (P3.2).
	const ::materials::SlabProgramRegistry& SlabPrograms() const { return m_slabPrograms; }
	// The binding span table's rows (P3.3).
	::materials::MaterialBindingSpanAllocatorStats BindingSpanStats() const { return m_bindingSpans.Stats(); }
	using RequestTextureReadbackFn =
		std::function<void(std::shared_ptr<org::PixelBuffer>, std::wstring, std::function<void()>)>;
	void SetRequestTextureReadbackFn(RequestTextureReadbackFn fn) {
		m_requestTextureReadback = std::move(fn);
	}

	void UpdateMaterialDataBuffer(Material& material);
	void MarkMaterialDirty(Material& material);
	// Sets the base colour of every material in use named `name` (the material.set command). Posted to the acceptance
	// domain, where `done` runs with the number of materials changed; their rows are flushed with the next dirty flush.
	void EditMaterialBaseColor(std::string name, DirectX::XMFLOAT3 color, std::function<void(std::size_t)> done);
	// The descriptions of every material in use (Material::ToCacheDescription), for slab.report. Posted to the acceptance
	// domain, where `done` runs with them.
	void CollectActiveMaterialDescriptions(std::function<void(std::vector<MaterialDescription>)> done);
	// Binds every material in use named binding.material to an instance of a compiled program (Materials_Program_Bins.md):
	// their pixels are evaluated in the program's bin once its pipeline is built. Posted to the acceptance domain, where `done`
	// runs with an error, or empty.
	void BindMaterialProgram(br::render::MaterialProgramBinding binding, std::function<void(std::string)> done);
	// Any thread (diagnostics): unbinds the content programs of every material in use named `name` ("*": every material), as a
	// retirement would, without retiring the material. Its rows render through their variant until they land again (an edit).
	// `done` runs on the acceptance domain with the number of materials unbound.
	void UnbindContentPrograms(std::string name, std::function<void(std::size_t)> done);
	// Any thread: sets (value) or clears (nullopt) a per-frame dynamic value (material.*) of every material in use named `name`
	// ("*": every material); `slot` is the declaration name with or without its "material." prefix
	// (BrMaterialProgramTable::SetDynamicValue). `done` runs on the acceptance domain with the number of materials changed.
	void SetDynamicMaterialValue(std::string name, std::string slot, std::optional<std::array<float, 4>> value, std::function<void(std::size_t)> done);
	// Any thread: sets (value) or clears (nullopt) a per-instance value (instance.*) of each object in `objectIds` (stable scene
	// ids); `slot` is the declaration name with or without its "instance." prefix (BrMaterialProgramTable::SetInstanceValue).
	// `done` runs on the acceptance domain with the number of objects changed.
	void SetInstanceMaterialValue(std::vector<uint64_t> objectIds, std::string slot, std::optional<std::array<float, 4>> value,
		std::function<void(std::size_t)> done);

	std::shared_ptr<org::Resource> ProvideResource(org::ResourceIdentifier const& key) override;
	std::vector<org::ResourceIdentifier> GetSupportedKeys() override;
	std::vector<org::ResourceIdentifier> GetSupportedResolverKeys() override;
	std::shared_ptr<org::IResourceResolver> ProvideResolver(org::ResourceIdentifier const& key) override;

	std::uint64_t CommitGpuVisibleSnapshot(bool forceGraphSnapshot = false);
	void ScheduleGpuVisibleSnapshotCommit(bool forceGraphSnapshot = false);
	// For the renderer's publication-stall log: commit attempts so far, whether one is queued, and the desired revision.
	std::string DescribeSnapshotCommit() const;
	void NoteRowRefused(const br::render::MaterialRowArtifact& row, const char* reason);
	std::uint64_t DesiredPublishedStateRevision() const noexcept { return m_materialStateRevision; }
	br::render::ArtifactVersionID DesiredPublishedStateVersion() const noexcept {
		return m_materialStateHandle.version;
	}
	br::render::ArtifactVersionHandle DesiredPublishedStateHandle() const {
		return m_materialStateHandle;
	}
	bool TryActivatePublishedMaterialState(
		const std::shared_ptr<const br::render::PublishedRendererState>& published);
	void SetRendererStateServices(br::render::RendererStateRequestService* requests,
		std::shared_ptr<org::runtime::IUploadService> uploads);
	void SetDescriptorService(std::shared_ptr<org::runtime::IDescriptorService> descriptors);
	// The neutral textures a material binds for a texture without a published image (see MaterialTextureFallbacks).
	// Unset until InitializeTextureStreaming creates them.
	MaterialTextureFallbacks TextureFallbacks() const;
	// These read registry state, so they take the registry lock. They are not
	// on any hot path (the raster-bucket tables are touched at material
	// admission), which is why they are not served from a published snapshot.
	unsigned int GetRasterBucketCount() const;
	unsigned int GetRasterBucketForFlags(MaterialRasterFlags rasterFlags) const;
	MaterialRasterFlags GetRasterFlagsForBucket(unsigned int bucketIndex) const;
	bool RequestExternalMaterialTextureReadback(
		const std::shared_ptr<org::PixelBuffer>& image,
		std::wstring outputFile,
		std::function<void()> callback);
private:
	MaterialManager();
	TaskScope m_snapshotCommitScope;
	std::atomic_bool m_snapshotCommitScheduled{ false };
	std::atomic_uint64_t m_snapshotCommitAttempts{ 0 };
	// Row progress for DescribeSnapshotCommit: requests the graph took, rows applied, rows refused, the last row requested.
	std::atomic_uint64_t m_rowRequestsAccepted{ 0 };
	std::atomic_uint64_t m_rowsApplied{ 0 };
	std::atomic_uint64_t m_rowsRefused{ 0 };
	std::atomic_uint32_t m_lastRequestedRowMaterial{ 0 };
	// Dirty-material rows are rebuilt and journaled on the serialized material
	// acceptance domain, never on the renderer thread.
	std::atomic_bool m_dirtyMaterialFlushScheduled{ false };
	void ScheduleDirtyMaterialFlush();
	void FlushDirtyMaterials();
	std::atomic_bool m_forceSnapshotCommit{ false };
	std::uint64_t m_materialRowsAppliedSinceGraphSnapshot = 0;
	void UpdateMaterialTextureUsage(const Material& material, int delta);
	void RefreshMaterialTextureUsage(const Material& material);
	void TrackMaterialTextureAssets(const Material& material, int delta);
	void TrackMaterialTextureAssets(std::uint32_t materialID,
		const std::vector<std::shared_ptr<TextureAsset>>& textureAssets,
		bool alphaTested, int delta);
	// Untracking reads the stored binding IDs, so it needs no asset list. The
	// delta form used to be called with a freshly collected one that it ignored.
	void UntrackMaterialTextureAssets(std::uint32_t materialID);
	bool MaterialTextureAssetBindingsChanged(const Material& material) const;
	bool MaterialTextureAssetBindingsChanged(const Material& material,
		const std::vector<std::shared_ptr<TextureAsset>>& textureAssets) const;
	void FlushDirtyMaterial(Material& material, bool refreshTextureBindings = false);
	// Content programs (docs/material/Materials_Cutover.md stage 2): converts the material's description through the library
	// function, compiles it and binds its row to the program's bin; a description the library does not cover stays on its
	// variant's bin. A no-op unless BR_MATERIAL_PROGRAMS is on (the default). ApplyMaterialRowArtifactLocked offers every row that
	// lands (stage 2c); the conversion and compile run on workers and the bind on the acceptance domain (stage 2d).
	void OfferRowToContentPrograms(const br::render::MaterialRowArtifact& row);
	// Returns a retired material's slot to the free list; called after its retirement ran (stage 2d).
	void ReleaseRetiredMaterialSlot(unsigned int materialSlot);
	// A row offered to programs: converted and compiled on workers, bound back on the acceptance domain (stage 2d).
	struct ContentCompileJob {
		uint32_t materialID = 0;
		uint32_t slot = 0;
		uint64_t revision = 0;
		std::string name;
		std::shared_ptr<const MaterialDescription> source;
	};
	struct ContentCompileResult;
	bool ContentRowCurrent(const ContentCompileJob& job);
	void EnqueueContentCompile(ContentCompileJob job);
	void RunContentCompileWorker(const br::TaskContext& context);
	static ContentCompileResult CompileContentProgram(ContentCompileJob job);
	void ApplyContentCompileResult(const ContentCompileResult& result);
	void ApplyContentCoverage(const ContentCompileResult& result);
	tbb::concurrent_queue<ContentCompileJob> m_contentCompileJobs;
	std::atomic<uint32_t> m_contentCompileWorkers{ 0 };
	void LogContentProgramStats(bool force);
	void EnsureMaterialBufferCapacity(unsigned int requiredSlots);
	void EnsureCompileFlagsBufferCapacity(unsigned int requiredSlots);
	std::vector<std::shared_ptr<org::Resource>> CollectActiveMaterialTextureResources() const;
	std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::Resource>, org::ResourceIdentifier::Hasher> m_resources;
	// Compiled program bins, their instances and the record pool (acceptance domain).
	std::unique_ptr<br::render::BrMaterialProgramTable> m_programTable;
	// Content programs (acceptance domain): generated sources by program hash, and what the conversions met.
	std::unordered_map<uint64_t, slab::mg::GeneratedProgram> m_contentSources;
	struct ContentProgramStats {
		uint32_t bound = 0;          // rows bound (or rebound) to a program
		uint32_t gapRows = 0;        // rows the library does not cover yet
		uint32_t failedRows = 0;     // rows whose program did not compile or bind
		uint32_t noDescription = 0;  // materials made without a description
		// Coverage rows (Materials_Cutover.md stage 10), per bind: the program's coverage is exact (class 0 or 1) or the class 1
		// projection (class 2 or 3, until OP6); it differs from the description's (the row then drops its micromaps); a read
		// whose texture the row cannot name (the row keeps the description's); a read of a UV set other than 0 (alpha tests
		// take UV set 0).
		uint32_t coverageExact = 0, coverageProjected = 0, coverageDiffers = 0, coverageUnresolved = 0, coverageUvSet = 0;
		// Variant keys the program's metadata gives otherwise than the material's (alpha test, two-sided). The CLod raster flags in
		// the coverage row take the program's; the raster bucket keeps the material's.
		uint32_t keyAlphaTest = 0, keyTwoSided = 0;
		std::unordered_map<uint32_t, uint32_t> gaps; // gap bit -> rows
		std::unordered_map<uint32_t, uint32_t> approximations; // approximation bit -> rows bound without the feature (stage 14a)
		uint64_t compileMicroseconds = 0;
	} m_contentProgramStats;
	std::chrono::steady_clock::time_point m_lastContentProgramLog{};
	std::array<uint32_t, 17> m_lastContentProgramKey{};
	std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::IResourceResolver>, org::ResourceIdentifier::Hasher> m_resolvers;
	std::array<std::shared_ptr<PublishedStateResourceResolver>, 6> m_materialTableResolvers;
	std::unordered_map<uint32_t, std::vector<std::shared_ptr<org::Resource>>> m_trackedMaterialTextures;
	std::atomic<uint64_t> m_trackedTexturesRevision{ 1 };
	// Debug statistics: rebuilt off-thread when their inputs change; the owner
	// thread only copies the latest result.
	mutable std::mutex m_streamingStatsMutex;
	mutable MaterialTextureStreamingStats m_cachedStreamingStats;
	mutable uint64_t m_cachedStreamingStatsTrackedRevision = 0;
	mutable uint64_t m_cachedStreamingStatsPublishedSequence = 0;
	mutable bool m_cachedStreamingStatsValid = false;
	mutable std::atomic_bool m_streamingStatsRefreshScheduled{ false };
	mutable std::atomic<std::chrono::steady_clock::rep> m_lastStreamingStatsRefresh{ 0 };
	void ScheduleStreamingStatsRefresh() const;
	std::unordered_map<uint32_t, Material*> m_activeMaterialsByID;
	std::unordered_map<uint32_t, std::weak_ptr<Material>> m_ingestedMaterialSourcesByID;
	std::unordered_map<uint32_t, std::vector<uint64_t>> m_materialTextureStreamingBindingIDs;
	std::unordered_map<uint32_t, std::vector<uint32_t>> m_materialTextureStreamingTextureIDs;
	std::unordered_map<uint32_t, std::uint64_t> m_materialRowSourceRevisions;
	std::shared_ptr<void> m_reservationLifetime = std::make_shared<int>(0);
	bool m_textureStreamingFeedbackSuppressed = false;
	MaterialCompileFlagsSlotRegistry m_compileFlagsRegistry;

	// Two ownership domains, not one lock.
	//
	// The slot registry below (ID->slot mapping, free list, usage counts,
	// compile-flag slots, raster buckets) is guarded by m_registryMutex. Import
	// workers need a slot the moment they ask for one, so this stays
	// synchronous; the rule is that a registry critical section never builds
	// constant buffers, journals a row, registers a texture binding or submits
	// to the state graph.
	//
	// Everything else (dirty set, upload signatures, row revisions, journals,
	// the active/ingested material maps, texture tracking) is authoring state
	// owned exclusively by TaskDomain::MaterialAcceptance, which has limit 1.
	// It takes no lock at all. Off-domain writers post a mutation instead; see
	// PostMaterialMutation. Read AssertOnMaterialAcceptance as documentation of
	// which functions rely on that ownership.
	mutable std::mutex m_registryMutex;
	// Authoring mutations posted by threads that do not own the acceptance
	// domain. Drained at the head of every acceptance task, in post order.
	tbb::concurrent_queue<std::function<void()>> m_postedMaterialMutations;
	void PostMaterialMutation(std::function<void()> mutation);
	void DrainPostedMaterialMutations();

	unsigned int m_materialSlotsUsed = 0;
	std::vector<unsigned int> m_freeMaterialSlots;
	std::vector<unsigned int> m_materialUsageCounts = { };
	std::unordered_map<std::uint32_t, std::uint64_t> m_pendingMaterialUsageCounts;
	std::unordered_set<std::uint32_t> m_materialReservationOwnedIDs;
	std::unordered_map <unsigned int, unsigned int> m_materialIDSlotMapping;
	struct MaterialGpuUploadSignature {
		PerMaterialCB materialData = {};
		PerMaterialEvalCB evalData = {};
		PerMaterialOpenPBRCB openPBRData = {};
		PerMaterialSlabCB slabData = {}; // programId 0: JournalMaterialRow binds it
		std::vector<::materials::MaterialBindingSpanEntry> bindings; // unsorted; JournalMaterialRow places the span
		bool valid = false;
	};
	std::vector<MaterialGpuUploadSignature> m_materialUploadSignatures;
	void JournalMaterialRow(unsigned int materialSlot);
	// Registry lock already held. GetMaterialSlot used to re-enter the one
	// recursive mutex from callers that held it; the registry lock is not
	// recursive, so nesting is expressed by calling this directly.
	unsigned int GetMaterialSlotLocked(unsigned int materialID,
		std::optional<PerMaterialCB> data = std::nullopt);
	// Registry lock already held.
	unsigned int GetRasterBucketForFlagsLocked(MaterialRasterFlags rasterFlags) const;
	// Registry lock already held. The usage reservation's commit applies rows
	// while it holds that lock, so it cannot go through the public entry point.
	bool ApplyMaterialRowArtifactLocked(const br::render::MaterialRowArtifact& row);
	// Slots the registry (re)allocated whose upload signature the acceptance
	// domain must clear before it trusts it. A recycled slot would otherwise
	// inherit the previous material's row. Deliberately a lock-free queue: the
	// drain must never need m_registryMutex, because it runs at points that may
	// already hold it and applies mutations that take it themselves.
	tbb::concurrent_queue<unsigned int> m_slotsNeedingSignatureReset;
	br::render::VersionedGpuBufferJournal m_materialBaseJournal{ sizeof(PerMaterialCB) };
	br::render::VersionedGpuBufferJournal m_materialEvalJournal{ sizeof(PerMaterialEvalCB) };
	br::render::VersionedGpuBufferJournal m_materialOpenPbrJournal{ sizeof(PerMaterialOpenPBRCB) };
	br::render::VersionedGpuBufferJournal m_materialSlabJournal{ sizeof(PerMaterialSlabCB) };
	// Coverage rows (Materials_Cutover.md stage 10): JournalMaterialRow writes each slot's from its program's coverage, kept here
	// from the bind (a role's texture asset per read), else from the description's row. Acceptance domain.
	br::render::VersionedGpuBufferJournal m_materialCoverageJournal{ sizeof(PerMaterialCoverageCB) };
	struct SlotCoverage {
		bool bound = false;
		slab::mg::CoverageRow row;
		std::array<std::shared_ptr<TextureAsset>, slab::mg::kMaxCoverageReads> textures;
		bool alphaTest = false; // the program's raster flags
		bool twoSided = false;
	};
	std::vector<SlotCoverage> m_slotCoverage;
	void SetSlotCoverage(unsigned int materialSlot, SlotCoverage coverage);
	PerMaterialCoverageCB BuildCoverageRow(unsigned int materialSlot, const PerMaterialCB& base, bool* differs = nullptr) const;
	::materials::SlabProgramRegistry m_slabPrograms;
	// Binding spans (P3.3): one shared table of MaterialBindingSpanEntry rows, written before the rows that name them and
	// captured after them, so a published row never names a span its table version lacks. Per-slot state is kept apart
	// from the upload signature, which a recycled slot resets without journaling.
	br::render::VersionedGpuBufferJournal m_materialBindingSpanJournal{ sizeof(::materials::MaterialBindingSpanEntry) };
	::materials::MaterialBindingSpanAllocator m_bindingSpans;
	struct SlotBindingSpan { std::uint32_t offset = 0; ::materials::MaterialBindingSpan span; };
	std::vector<SlotBindingSpan> m_slotBindingSpans;
	std::uint64_t m_bindingSpanCapacity = 1024;
	// Written by the registry when it grows, read by the acceptance domain when
	// it journals a row. Monotonic, so an atomic scalar is the whole contract.
	std::atomic<unsigned int> m_materialBufferCapacity{ 0u };

	static constexpr unsigned int kBufferGrowthSize = 100;
	static constexpr unsigned int kInitialMaterialBufferCapacity = 4096;

	static constexpr unsigned int kScanBlockSize = 1024;

	// Material raster flags to raster bin mapping
	std::unordered_map<uint32_t, unsigned int> m_rasterFlagToBucketMapping;
	std::vector<MaterialRasterFlags> m_bucketToRasterFlagMapping;
	std::vector<unsigned int> m_rasterBucketUsageCounts;
	unsigned int m_rasterBucketsUsed = 0;
	std::vector<unsigned int> m_freeRasterBuckets;

	// Visibility buffer
	std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_materialPixelCountBuffer;
	std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_materialOffsetBuffer;
	std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_materialWriteCursorBuffer;
	std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_blockSumsBuffer;
	std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_scannedBlockSumsBuffer;
	std::shared_ptr<DynamicStructuredBuffer<MaterialEvaluationIndirectCommand>> m_materialEvaluationCommandBuffer;
	// The hit classification's per-bin buffers (stage 7: BrMaterialEvaluation.h MakeBrMaterialHitEvaluationOptions), registered
	// under BrRayHitResourceName and sized with the ones above.
	struct HitClassificationBuffers {
		std::shared_ptr<DynamicStructuredBuffer<uint32_t>> pixelCounts, offsets, writeCursors, blockSums, scannedBlockSums, recordBases;
		std::shared_ptr<DynamicStructuredBuffer<MaterialEvaluationIndirectCommand>> commands;
	} m_hitBins;

	std::unique_ptr<TextureStreamingManager> m_textureStreamingManager;
	std::vector<uint32_t> m_dirtyMaterialIDs;
	std::unordered_set<uint32_t> m_dirtyMaterialIDSet;
	std::chrono::steady_clock::time_point m_lastMaterialUpdateStatsLog = {};
	RequestTextureReadbackFn m_requestTextureReadback;
	br::render::RendererStateRequestService* m_rendererStateRequests = nullptr;
	std::shared_ptr<org::runtime::IUploadService> m_uploadService;
	std::shared_ptr<org::runtime::IDescriptorService> m_descriptorService;
	static constexpr uint64_t kNoTextureFallbacks = ~0ull;
	// White in the low half, flat normal in the high half; written once, read by material flushes on any thread.
	std::atomic<uint64_t> m_textureFallbackIndices{ kNoTextureFallbacks };
	std::shared_ptr<org::PixelBuffer> m_whiteFallbackTexture;
	std::shared_ptr<org::PixelBuffer> m_flatNormalFallbackTexture;
	void CreateTextureFallbacks(TextureFactory& textureFactory);
	void RedirtyAllMaterials();
	std::atomic_uint64_t m_materialRowsRevision{ 1 };
	bool m_materialGraphActive = false;
	std::uint64_t m_activeMaterialPublishedRevision = 0;
	std::uint64_t m_acknowledgedMaterialPublishedRevision = 0;
	std::array<std::shared_ptr<org::Resource>, 6> m_materialStartupFallbacks;
	std::uint64_t m_materialStateFingerprint = 0;
	std::uint64_t m_pendingMaterialStateFingerprint = 0;
	std::uint32_t m_materialStateStableFrames = 0;
	std::uint32_t m_materialStateDirtyFrames = 0;
	// Since when the table capture has been deferred in a row (rows and slots disagree), and when that was last logged.
	std::chrono::steady_clock::time_point m_materialCaptureDeferredSince{};
	std::chrono::steady_clock::time_point m_materialCaptureDeferredLogged{};
	std::uint64_t m_materialStateRevision = 0;
	br::render::ArtifactVersionHandle m_materialStateHandle{};
	std::array<std::unique_ptr<br::render::VersionedBufferFamily>, 6> m_materialBufferFamilies;
	std::uint64_t m_materialTableHandleRowsRevision = 0;
	std::array<br::render::ArtifactVersionHandle, 6> m_materialTableHandles{};
	std::unordered_set<uint64_t> m_traceReadbackResourceIDs;
	std::weak_ptr<TextureAsset> m_traceBaseColorTexture;
	bool m_traceLateReadbackRequested = false;
};
