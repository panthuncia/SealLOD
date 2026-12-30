#pragma once

#include <ORGMaterials/ProviderLibrary.h>
#include <array>
#include <map>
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
#include <BasicRenderer/Extensions/IndirectCommand.h>
#include "Assets/Textures/Streaming/ITextureStreamingFeedbackService.h"
#include "Integrations/Materials/Evaluation/MaterialBinRegistry.h"
#include "Integrations/Materials/Store/MaterialStateArtifacts.h"
#include <ORGMaterials/MaterialBindingSpans.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Runtime/Publication/StateBuildRetry.h"
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"
#include <BasicRenderer/Extensions/Resources/PublishedStateResourceResolver.h>
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "Integrations/Materials/Programs/BrPaletteDisplacement.h"
#include <ORGMaterials/Graph/MaterialCoverage.h>
#include <ORGMaterials/Graph/MaterialRow.h>

namespace org::runtime {
class IUploadService;
class IDescriptorService;
}
namespace org { class DynamicGloballyIndexedResource; }
namespace br::render { class RendererStateRequestService; }
namespace org::materials { class Module; }

class TextureFactory;
class TextureStreamingManager;
namespace org { class CopyPass; }

// The material store: the material rows and their tables, the material evaluation bins and raster buckets, and texture streaming.
class MaterialManager : public org::IResourceProvider, public ITextureStreamingFeedbackService {
public:
	~MaterialManager();
	static std::unique_ptr<MaterialManager> CreateUnique() {
		return std::unique_ptr<MaterialManager>(new MaterialManager());
	}
	// Material evaluation bins (MaterialBinKeys.h): program bins, and terrain's, which rows acquire as they land.
	unsigned int AcquireBin(br::render::MaterialBinKey key, unsigned int count = 1u);
	bool ReleaseBin(br::render::MaterialBinKey key, unsigned int count = 1u);
	bool TryGetBin(br::render::MaterialBinKey key, unsigned int& slot) const;
	unsigned int GetMaterialSlot(unsigned int materialID, std::optional<MaterialData> data = std::nullopt);
	unsigned int AcquireRasterBucket(MaterialRasterFlags rasterFlags, unsigned int count = 1u);
	void ReleaseRasterBucket(MaterialRasterFlags rasterFlags);
	// The material row a hierarchy root's bounds read its displacement from: the largest of these rows' (each palette row that may
	// displace, with the largest scale its clusters are placed with), as each goes live. One unscaled row is its own; otherwise a
	// row of no material, which roots with the same rows share until each has released it.
	unsigned int AcquirePaletteDisplacementRow(const std::vector<std::pair<uint32_t, float>>& rowScales);
	// Gives back what AcquirePaletteDisplacementRow returned. A material's own row is left to its usage count.
	void ReleasePaletteDisplacementRow(unsigned int row);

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
	// A row artifact's acceptance: applies it, or retires it quietly when a newer source revision of the row was applied first
	// (superseded: true, and the material is dirtied again). False when it is refused.
	bool ApplyMaterialRowArtifact(const br::render::MaterialRowArtifact& row);
	// Dirties a material by id from any thread (as MarkMaterialDirty).
	void RedirtyMaterial(uint32_t materialID);
	void DecrementMaterialUsageCount(const Material& material);
	void InitializeTextureStreaming(TextureFactory& textureFactory, uint32_t framesInFlight);
	void ShutdownTextureStreaming();
	/** @brief Renderer shutdown: joins the acceptance tasks and accepts no more. They use the request service and the module
	 * publications, which the renderer frees before this manager. */
	void StopAcceptance();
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
	// Binds every material in use named binding.material to an instance of a compiled program (Materials_Program_Bins.md):
	// their pixels are evaluated in the program's bin once its pipeline is built. Posted to the acceptance domain, where `done`
	// runs with an error, or empty. A binding with a baked coverage mask (class 2, OP6.2b) uploads the mask first and binds once
	// it is shader-ready, so no frame renders the program without its coverage; its rows' alpha tests then read the mask.
	// An opaque program drops its rows' alpha tests. The phases stay the material's: a program that blends on a material that does
	// not, or the reverse, is bound with a warning.
	void BindMaterialProgram(br::render::MaterialProgramBinding binding, std::function<void(std::string)> done);
	// Any thread (diagnostics): unbinds the content programs of every material in use named `name` ("*": every material), as a
	// retirement would, without retiring the material. Its rows render through their variant until they land again (an edit).
	// `done` runs on the acceptance domain with the number of materials unbound.
	void UnbindContentPrograms(std::string name, std::function<void(std::size_t)> done);
	// Any thread: sets (value) or clears (nullopt) a per-frame dynamic value (material.*) of every material in use named `name`
	// ("*": every material); `slot` is the declaration name with or without its "material." prefix
	// (BrMaterialProgramTable::SetDynamicValue). A material that goes out of use loses its values. `done` runs on the acceptance
	// domain with the number of materials changed.
	void SetDynamicMaterialValue(std::string name, std::string slot, std::optional<std::array<float, 4>> value, std::function<void(std::size_t)> done);
	// Any thread: sets (value) or clears (nullopt) a per-instance value (instance.*) of each object in `objectIds` (stable scene
	// ids); `slot` is the declaration name with or without its "instance." prefix (BrMaterialProgramTable::SetInstanceValue).
	// `done` runs on the acceptance domain with the number of objects changed.
	void SetInstanceMaterialValue(std::vector<uint64_t> objectIds, std::string slot, std::optional<std::array<float, 4>> value,
		std::function<void(std::size_t)> done);
	// Materials whose drawn shape follows time or changed, by material id (BrMaterialShapes.h). Its State is taken by one reader.
	std::shared_ptr<br::render::BrMaterialShapes> MaterialShapes() const { return m_materialShapes; }
	// Called from a commit when they changed, with the displacement bound of every material row that displaces, object units; palettes'
	// displacement rows included (AcquirePaletteDisplacementRow). Null: none. Returns once a running call has.
	using DisplacementBoundsObserver = std::function<void(std::span<const std::pair<uint32_t, float>>)>;
	void SetDisplacementBoundsObserver(DisplacementBoundsObserver observer);
	// The post of the material program storage a published state names (0: none).
	std::uint64_t ProgramStoragePost(const br::render::PublishedRendererState* state) const;
	// Any thread: sets (binding) or clears (null) the overlay opt-in of each object (its stable scene id, with the material ids
	// its mesh instances draw; BrMaterialProgramTable::SetInstanceOverlay). `done` runs on the acceptance domain with the number
	// of objects changed (0 when the binding's source is not registered).
	void SetInstanceMaterialOverlay(std::vector<std::pair<uint64_t, std::vector<uint32_t>>> objects,
		std::shared_ptr<const ::org::materials::OverlayBinding> binding, std::function<void(std::size_t)> done);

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
	// The materials module, which makes the classification buffers (primary and ray hits) and grows them with the bins. Until it
	// is set no bin is published.
	void SetMaterialsModule(std::shared_ptr<::org::materials::Module> module);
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
	// Row progress for DescribeSnapshotCommit: requests the graph took, rows applied, refused and superseded, the last row requested.
	std::atomic_uint64_t m_rowRequestsAccepted{ 0 };
	std::atomic_uint64_t m_rowsApplied{ 0 };
	std::atomic_uint64_t m_rowsRefused{ 0 };
	std::atomic_uint64_t m_rowsSuperseded{ 0 }; // row artifacts retired because a newer revision applied first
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
	// function (terrain's: the terrain program, OP7.2), compiles it and binds its row to the program's bin; a row with no program
	// of its own renders through the proxy (stage 14b). ApplyMaterialRowArtifactLocked offers every row that lands (stage 2c);
	// the conversion and compile run on workers and the bind on the acceptance domain (stage 2d).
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
		// A terrain row's instance values (br::materials::TerrainGraphArguments), from its host row.
		uint32_t terrainSet = 0;
		uint32_t terrainSampleFlags = 0;
		float terrainDisplacementMin = 0.0f; // both 0: the row does not displace
		float terrainDisplacementMax = 0.0f;
		// A graph-sourced row's source (OP9.5: a glTF material), when `source` is null.
		std::shared_ptr<const MaterialGraphSource> graphSource;
	};
	struct ContentCompileResult;
	bool ContentRowCurrent(const ContentCompileJob& job);
	// D38: a job's normal channels from its normal texture's real format (two-channel maps decode with reconstructed Z).
	static void NormalizeContentNormalChannels(ContentCompileJob& job);
	void EnqueueContentCompile(ContentCompileJob job);
	void RunContentCompileWorker(const br::TaskContext& context);
	static ContentCompileResult CompileContentProgram(ContentCompileJob job);
	void ApplyContentCompileResult(const ContentCompileResult& result);
	void ApplyContentCoverage(const ContentCompileResult& result);
	// Late provider registration (OP8.2; ORGMaterials/ProviderLibrary.h): a row whose program left provider names unbound is noted
	// with its job; a registration of one of them (the module registry's listener) recompiles exactly those rows.
	void RecompileForProviders(const std::vector<std::string>& registered);
	::org::materials::ProviderDependents m_providerDependents;
	std::unordered_map<uint32_t, ContentCompileJob> m_providerWaitingJobs; // by material slot (acceptance domain)
	uint64_t m_providerListener = 0;
	tbb::concurrent_queue<ContentCompileJob> m_contentCompileJobs;
	std::atomic<uint32_t> m_contentCompileWorkers{ 0 };
	void LogContentProgramStats(bool force);
	void EnsureMaterialBufferCapacity(unsigned int requiredSlots);
	void EnsureBinBufferCapacity(unsigned int requiredSlots);
	std::vector<std::shared_ptr<org::Resource>> CollectActiveMaterialTextureResources() const;
	std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::Resource>, org::ResourceIdentifier::Hasher> m_resources;
	// Compiled program bins, their instances and the record pool (acceptance domain).
	std::unique_ptr<br::render::BrMaterialProgramTable> m_programTable;
	std::shared_ptr<br::render::BrMaterialShapes> m_materialShapes = std::make_shared<br::render::BrMaterialShapes>();
	void PublishMaterialShapes(br::render::MaterialShapeChanges changes); // by material row
	std::mutex m_displacementBoundsObserverMutex;
	DisplacementBoundsObserver m_displacementBoundsObserver;
	// Content programs (acceptance domain): generated sources by program hash, and what the conversions met.
	std::unordered_map<uint64_t, org::materials::graph::GeneratedProgram> m_contentSources;
	struct ContentProgramStats {
		uint32_t bound = 0;          // rows bound (or rebound) to a program
		uint32_t gapRows = 0;        // rows the library does not cover yet
		uint32_t failedRows = 0;     // rows whose program did not compile or bind
		uint32_t noDescription = 0;  // materials made without a description
		// Coverage rows (Materials_Cutover.md stage 10), per bind: the program's coverage is exact (class 0 or 1) or the class 1
		// projection (class 2 or 3); it differs from the description's (counted only: the row's micromaps are baked from the row
		// itself since OP6.2); a read whose texture the row cannot name (the row keeps the description's); a read of a UV set
		// other than 0.
		uint32_t coverageExact = 0, coverageProjected = 0, coverageDiffers = 0, coverageUnresolved = 0, coverageUvSet = 0;
		// Bound programs by coverage class (Materials_Overhaul_Plan.md §5.4): 0 opaque, 1 canonical, 2 bakeable, 3 programmable.
		std::array<uint32_t, 4> coverageClasses{};
		// Rows whose coverage is a baked mask (class 2 through a scripted binding, OP6.2b), and class 2 rows with none: content
		// (no importer emits class 2, and no content path bakes a mask: Materials_Cutover.md W14) or a binding without one. Those
		// run as the class 1 projection and log an error.
		uint32_t coverageMasks = 0, coverageMasksMissing = 0;
		// Variant keys the program's metadata gives otherwise than the material's (alpha test, two-sided). The CLod raster flags in
		// the coverage row take the program's; the raster bucket keeps the material's.
		uint32_t keyAlphaTest = 0, keyTwoSided = 0;
		std::unordered_map<uint32_t, uint32_t> gaps; // gap bit -> rows
		std::unordered_map<uint32_t, uint32_t> approximations; // approximation bit -> rows bound without the feature (stage 14a)
		uint64_t compileMicroseconds = 0;
		uint32_t providerRecompiles = 0; // rows recompiled because a provider of a name they left unbound registered (OP8.2)
	} m_contentProgramStats;
	std::chrono::steady_clock::time_point m_lastContentProgramLog{};
	std::array<uint32_t, 23> m_lastContentProgramKey{};
	std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::IResourceResolver>, org::ResourceIdentifier::Hasher> m_resolvers;
	std::array<std::shared_ptr<PublishedStateResourceResolver>, 2> m_materialTableResolvers;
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
	MaterialBinRegistry m_binRegistry;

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
	// The queued resets of (re)allocated slots alone (m_slotsNeedingSignatureReset): takes no lock and runs no mutation, so a row
	// can apply it under the registry lock before it writes its slot. A slot past the journaled rows gets a zero row: the tables
	// are published only at the extent of the allocated slots, and a slot may never get a row of its own.
	void DrainSlotSignatureResets();

	// Grows under m_registryMutex; the acceptance domain reads it without.
	std::atomic<unsigned int> m_materialSlotsUsed{ 0u };
	std::uint64_t m_journaledMaterialRows = 0; // the journals' extent; acceptance domain
	std::vector<unsigned int> m_freeMaterialSlots;
	std::vector<unsigned int> m_materialUsageCounts = { };
	std::unordered_map<std::uint32_t, std::uint64_t> m_pendingMaterialUsageCounts;
	std::unordered_set<std::uint32_t> m_materialReservationOwnedIDs;
	std::unordered_map <unsigned int, unsigned int> m_materialIDSlotMapping;
	struct MaterialGpuUploadSignature {
		MaterialData materialData = {};
		std::vector<::org::materials::MaterialBindingSpanEntry> bindings; // unsorted (BuildMaterialBindingEntries)
		bool valid = false;
		// The material's technique (OP6.5): its raster flags and whether it blends, for the program key (UpdateRowRasterKeys).
		uint32_t techniqueRasterFlags = 0;
		bool techniqueBlend = false;
		uint32_t descriptionCoverageUvSet = 0; // DescriptionCoverageUvSet of the row's description
		uint32_t descriptionCoverageOpacityChannel = 0; // DescriptionCoverageOpacityChannel of the row's description
	};
	std::vector<MaterialGpuUploadSignature> m_materialUploadSignatures;
	void JournalMaterialRow(unsigned int materialSlot);
	// Registry lock already held. GetMaterialSlot used to re-enter the one
	// recursive mutex from callers that held it; the registry lock is not
	// recursive, so nesting is expressed by calling this directly.
	unsigned int GetMaterialSlotLocked(unsigned int materialID,
		std::optional<MaterialData> data = std::nullopt);
	// Registry lock already held. A freed slot, or a new one.
	unsigned int AllocateMaterialSlotLocked();
	struct PaletteDisplacementRow {
		unsigned int slot = 0;
		unsigned int uses = 0;
	};
	std::map<br::render::PaletteRowScales, PaletteDisplacementRow> m_paletteDisplacementRows; // under m_registryMutex
	std::unordered_map<unsigned int, br::render::PaletteRowScales> m_paletteDisplacementRowKeys; // by slot, under m_registryMutex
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
	// Coverage rows (Materials_Cutover.md stage 10): JournalMaterialRow writes each slot's from its program's coverage, kept here
	// from the bind (a role's texture asset per read), else from the description's row. Acceptance domain.
	br::render::VersionedGpuBufferJournal m_materialCoverageJournal{ sizeof(PerMaterialCoverageCB) };
	struct SlotCoverage {
		bool bound = false;
		org::materials::graph::CoverageRow row;
		std::array<std::shared_ptr<TextureAsset>, org::materials::graph::kMaxCoverageReads> textures;
		bool alphaTest = false; // the program's raster flags
		bool twoSided = false;
		uint32_t ommIdentity = 0; // the row's opacity micromaps (MaterialCoverageOmmIdentity), 0 for none
		bool mask = false; // textures[0] is a baked coverage mask (OP6.2b): resident, not streamed, so its read names no streaming id
		// The bound program's coverage is programmable (class 3): ray hits run the program (OP6.3c), so the row has no micromaps,
		// whether it is bound (content) or keeps the description's row (a scripted bind).
		bool programmable = false;
		// The program's raster key may replace the material's (OP6.5): a bound program that neither blends, displaces nor has
		// programmable coverage (those draw in buckets of their own).
		bool keyEligible = false;
		// What rays let through the bound program's material when it transmits (D168; SlabCore DeriveRayThrough).
		org::materials::graph::MaterialRayThrough rayThrough;
	};
	std::vector<SlotCoverage> m_slotCoverage;
	// Each slot's journaled row has CLOD_RASTER_FLAG_RAY_TRANSLUCENT, and how many do (D173: BrMaterialRayTranslucentRows).
	std::vector<uint8_t> m_slotRayTranslucent;
	int64_t m_rayTranslucentRows = 0;
	void SetSlotCoverage(unsigned int materialSlot, SlotCoverage coverage);
	// The program table's raster key for the slot (OP6.5): the program's (alphaTest, twoSided) when they give other raster flags
	// than the material's technique, else none.
	void UpdateRowRasterKeys(unsigned int materialSlot);
	PerMaterialCoverageCB BuildCoverageRow(unsigned int materialSlot, const MaterialData& base, bool* differs = nullptr) const;
	PerMaterialCoverageCB BuildCoverageRowBase(unsigned int materialSlot, const MaterialData& base, bool* differs) const;
	// Written by the registry when it grows, read by the acceptance domain when
	// it journals a row. Monotonic, so an atomic scalar is the whole contract.
	std::atomic<unsigned int> m_materialBufferCapacity{ 0u };

	static constexpr unsigned int kBufferGrowthSize = 100;
	static constexpr unsigned int kInitialMaterialBufferCapacity = 4096;

	// Material raster flags to raster bin mapping
	std::unordered_map<uint32_t, unsigned int> m_rasterFlagToBucketMapping;
	std::vector<MaterialRasterFlags> m_bucketToRasterFlagMapping;
	std::vector<unsigned int> m_rasterBucketUsageCounts;
	unsigned int m_rasterBucketsUsed = 0;
	std::vector<unsigned int> m_freeRasterBuckets;

	// The classification buffers are the materials module's (MaterialsModule.h: Published, grown by a new version). A material
	// state names no more bins than the module's posted versions hold, and requires the module publication root that posted them
	// (m_binCapacityRoot), so a frame that binds the state binds buffers that hold its bins.
	std::shared_ptr<::org::materials::Module> m_materialsModule;
	std::atomic<uint64_t> m_binCapacityRoot{ 0 };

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
	TextureFactory* m_textureFactory = nullptr; // set by InitializeTextureStreaming
	// Coverage masks (OP6.2b): a scripted binding's mask, uploaded through the material transfer service; the binding waits here
	// (any thread) until the mask is shader-ready, checked each ProcessPendingMaterialUpdates.
	struct MaskedProgramBind {
		br::render::MaterialProgramBinding binding;
		std::shared_ptr<TextureAsset> mask;
		std::function<void(std::string)> done;
	};
	std::mutex m_maskedBindMutex;
	std::vector<MaskedProgramBind> m_maskedBindsWaiting;
	std::shared_ptr<TextureAsset> CreateCoverageMaskTexture(const org::materials::graph::CoverageMask& mask, const std::string& name);
	void ApplyMaterialProgramBind(const br::render::MaterialProgramBinding& binding, const std::shared_ptr<TextureAsset>& mask,
		const std::function<void(std::string)>& done);
	void RedirtyAllMaterials();
	std::atomic_uint64_t m_materialRowsRevision{ 1 };
	bool m_materialGraphActive = false;
	std::uint64_t m_activeMaterialPublishedRevision = 0;
	std::uint64_t m_acknowledgedMaterialPublishedRevision = 0;
	std::array<std::shared_ptr<org::Resource>, 2> m_materialStartupFallbacks;
	std::uint64_t m_materialStateFingerprint = 0;
	std::uint64_t m_pendingMaterialStateFingerprint = 0;
	std::uint32_t m_materialStateStableFrames = 0;
	std::uint32_t m_materialStateDirtyFrames = 0;
	// Since when the table capture has been deferred in a row (rows and slots disagree), and when that was last logged.
	std::chrono::steady_clock::time_point m_materialCaptureDeferredSince{};
	std::chrono::steady_clock::time_point m_materialCaptureDeferredLogged{};
	std::uint64_t m_materialStateRevision = 0;
	br::render::ArtifactVersionHandle m_materialStateHandle{};
	br::render::StateBuildRetry m_materialStateRetry;
	std::array<std::unique_ptr<br::render::VersionedBufferFamily>, 2> m_materialBufferFamilies;
	std::uint64_t m_materialTableHandleRowsRevision = 0;
	std::array<br::render::ArtifactVersionHandle, 2> m_materialTableHandles{};
	std::unordered_set<uint64_t> m_traceReadbackResourceIDs;
	std::weak_ptr<TextureAsset> m_traceBaseColorTexture;
	bool m_traceLateReadbackRequested = false;
};
