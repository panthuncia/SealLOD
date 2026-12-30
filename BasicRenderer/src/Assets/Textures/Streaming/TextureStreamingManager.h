#pragma once

#include <BasicRenderer/Runtime/VideoMemory.h>
#include <chrono>
#include <cstddef>
#include <atomic>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <tbb/concurrent_queue.h>

#include "Interfaces/IResourceProvider.h"
#include <BasicRenderer/Streaming/ArtifactTypes.h>
#include "Assets/Textures/Streaming/TextureImageTableArtifacts.h"
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Extensions/Resources/DynamicStructuredBuffer.h>
#include "BasicRenderer/Assets/Texture.h"
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <BasicRenderer/Streaming/SerializedTaskPump.h>
#include "Assets/Textures/Streaming/TextureStreamingPolicy.h"
#include "Runtime/Publication/StateBuildRetry.h"

class TextureFactory;
namespace br::render {
class RendererStateRequestService;
struct TextureTransferArtifact;
}
namespace org { class CopyPass; }
namespace org { class Buffer; }
class MaterialTextureTransferService;
namespace br::render { struct TexturePipelineServices; }
class PublishedStateResourceResolver;

namespace org::runtime {
class IUploadService;
class IDescriptorService;
}

#include <BasicRenderer/Diagnostics/MaterialTextureStreamingStats.h>

struct TextureStreamingBindingOptions {
	bool seedCurrentBinding = true;
	// Exact graph versions are reserved for consumers which embed a concrete
	// descriptor in an immutable transaction (terrain and pinned resources).
	// Materials resolve stable IDs through the mutable image table instead.
	bool requiresExactGraphPublication = true;
	bool alphaTested = false;
	bool allowIdleCoarsening = true;
	uint32_t maximumResidentTopMip = (std::numeric_limits<uint32_t>::max)();
};

namespace org { class ExternalClient; }

class TextureStreamingManager : public org::IResourceProvider {
public:
	using BindingChangedCallback = std::function<void(TextureAsset&)>;

	static std::unique_ptr<TextureStreamingManager> CreateUnique() {
		return std::unique_ptr<TextureStreamingManager>(new TextureStreamingManager());
	}
	~TextureStreamingManager();

	void Initialize(TextureFactory& textureFactory, uint32_t framesInFlight);
	void SetRendererStateRequestService(br::render::RendererStateRequestService* service,
		std::shared_ptr<org::runtime::IUploadService> uploads = {});
	void SetDescriptorService(std::shared_ptr<org::runtime::IDescriptorService> descriptors) {
		m_descriptorService = std::move(descriptors);
	}
	void Shutdown();
	void EnqueueFrameTick(uint64_t frameIndex);
	void EnqueueTextureUploadAdvance(const std::shared_ptr<TextureAsset>& texture, const char* reason = "external");
	// Binding adoption and image-table publication are owned by the streaming
	// worker and the state graph; the renderer thread only observes the
	// published texture-image fragment through its lease.
	void AcknowledgePublishedImageTable(
		const std::shared_ptr<const br::render::PublishedRendererState>& published);
	std::shared_ptr<org::Resource> ResolvePublishedImageTableResourceForDiagnostics() const;
	// The descriptor index of the image table `published` selects (its fallback without one). The frame writes it into the
	// per-frame buffer (PerFrameCB::textureImageTableDescriptorIndex), which is where shaders read the table: its resolver is
	// late bound (PublishedStateResourceResolver::MakeLateBound), so a publication does not change the graph's bindings and
	// kept recordings stay current (M6 step 5). BASICRENDERER_TEXTURE_TABLE_LATE_BOUND=0 binds it as before.
	uint32_t PublishedImageTableDescriptorIndex(
		const std::shared_ptr<const br::render::PublishedRendererState>& published) const;
	std::shared_ptr<org::Resource> PublishedImageTableReadbackAnchorForDiagnostics() const;
	bool RequestExternalMaterialTextureReadback(
		const std::shared_ptr<org::PixelBuffer>& image,
		std::wstring outputFile,
		std::function<void()> callback);
	uint64_t RegisterTextureBinding(
		const std::shared_ptr<TextureAsset>& texture,
		BindingChangedCallback onBindingChanged,
		std::string debugLabel = {},
		TextureStreamingBindingOptions options = {});
	void UnregisterTextureBinding(uint64_t bindingID);
	void UnregisterTextureBindings(const std::vector<uint64_t>& bindingIDs);

	// Footprints a client measured per streamed texture, (streaming texture id, log2 UV per pixel): the compiled material
	// programs' footprint feedback (BrMaterialPrograms.h). They join the next policy tick's demand as a material's footprint
	// does. Any thread.
	void ReportTextureFootprints(std::span<const std::pair<uint32_t, float>> footprints);

	// Copies the feedback buffer into a free readback slot through `client` (ITextureStreamingFeedbackService).
	void SubmitTextureStreamingFeedbackReadback(org::ExternalClient& client, uint32_t queueSlot);
	MaterialTextureStreamingStats GetTextureStreamingStats(const std::vector<std::shared_ptr<org::Resource>>& activeTextureResources,
		uint64_t* sequence = nullptr) const;
	// Advances whenever the streaming worker publishes new stats; callers cache on it.
	uint64_t PublishedStatsSequence() const noexcept;
	MaterialTextureStreamingReadinessStats GetTextureStreamingReadinessStats() const;

	std::shared_ptr<org::Resource> ProvideResource(org::ResourceIdentifier const& key) override;
	std::vector<org::ResourceIdentifier> GetSupportedKeys() override;
	std::vector<org::ResourceIdentifier> GetSupportedResolverKeys() override;
	std::shared_ptr<org::IResourceResolver> ProvideResolver(org::ResourceIdentifier const& key) override;

private:
	TextureStreamingManager();
	void ScheduleDrain();
	void Drain();

	struct TextureBindingOwner {
		uint64_t bindingID = 0;
		uint32_t streamingTextureID = 0;
		std::weak_ptr<TextureAsset> texture;
		std::string debugLabel;
		TextureStreamingBindingOptions options{};
	};
	struct WorkerCommand {
		enum class Kind : uint8_t { Register, Unregister, MarkDirty, FrameTick, Load } kind = Kind::FrameTick;
		uint64_t bindingID = 0;
		uint64_t frameIndex = 0;
		std::shared_ptr<TextureAsset> texture;
		std::string debugLabel;
		TextureStreamingBindingOptions options{};
		bool needsUploadAdvance = false;
		std::string reason;
	};
	struct PendingBindingChange {
		uint32_t streamingTextureID = 0;
		uint64_t bindingRevision = 0;
		uint64_t streamingStateRevision = 0;
		std::chrono::steady_clock::time_point queuedAt{};
		std::shared_ptr<TextureAsset> texture;
		std::shared_ptr<org::PixelBuffer> previousImage;
		std::shared_ptr<org::PixelBuffer> newImage;
		TextureStreamingGPUInfo metadata{};
		std::shared_ptr<const br::render::TextureTransferArtifact> transfer;
		bool graphRequested = false;
		bool graphReady = false;
		br::render::ArtifactVersionID graphVersion{};
	};
	void ApplyRegisterCommand(WorkerCommand&& command);
	void ApplyUnregisterCommand(uint64_t bindingID);
	void QueueBindingChanged(TextureAsset& texture, std::shared_ptr<org::PixelBuffer> previousImage);
	void FinishBindingMailboxRequest(uint32_t streamingTextureID, const std::shared_ptr<TextureAsset>& texture);
	void QueueCommand(WorkerCommand&& command);
	void EnqueueTextureMetadataRefresh(const std::shared_ptr<TextureAsset>& texture, const char* reason);
	void PollCompletedReadbackSlots(uint64_t& lastProcessedFence);
	void EnsureTextureUploadAdvanced(const std::shared_ptr<TextureAsset>& texture, TextureFactory& textureFactory);
	void FlushDirtyTextureMetadata(const std::shared_ptr<TextureAsset>& texture);
	void MarkTextureStreamingMetadataDirty(const std::shared_ptr<TextureAsset>& texture, bool needsUploadAdvance = false, const char* reason = "unknown");
	void ProcessPendingTextureUpdates(uint64_t frameIndex, TextureFactory& textureFactory);
	// Starts the residency job of a texture pipeline texture (and, for the first texture of
	// its cache key, its processed texture) unless one is in flight; false when the graph
	// refused it. Its completion advances the texture (AdvanceCompletedPipelineResidencies).
	bool RequestPipelineResidency(const std::shared_ptr<TextureAsset>& texture);
public:
	// A stall diagnostic: where a pipeline texture's residency and its processed texture stand in the state graph.
	std::string DescribePipelineTexture(uint32_t streamingTextureID);
private:
	void AdvanceCompletedPipelineResidencies(TextureFactory& textureFactory);
	// br::textures::LoadTexture: loads a texture no binding tracks, then runs ready.
	void LoadPipelineTexture(const std::shared_ptr<TextureAsset>& texture, std::function<void(bool)> ready);
	void ApplyLoadCommand(const std::shared_ptr<TextureAsset>& texture);
	void FinishPipelineLoad(uint32_t streamingTextureID, bool loaded);

	void BeginTextureStreamingFeedbackFrame(uint64_t frameIndex);
	// The residency policy (BasicRenderer/docs/texture-streaming.md): each texture's demand from its materials' footprints and its own
	// requests, the budget's pull-back, then the upgrades and downgrades that follow. Worker drain only.
	void RunResidencyPolicyTick(uint64_t frameIndex);
	struct TexturePolicyState;
	uint32_t CoarsestAllowedTopMip(uint32_t streamingTextureID, const TextureAsset& texture, uint32_t totalMipCount) const;
	void RefreshPolicyBytes(TexturePolicyState& policy, const TextureAsset& texture, const TextureStreamingState& state) const;
	bool ReadTextureStreamingAllowance(uint64_t& allowance);
	bool UpdateTextureStreamingMetadata(const std::shared_ptr<TextureAsset>& texture);
	void NotifyBindingChanged(TextureAsset& texture);
	void TrackTexture(const std::shared_ptr<TextureAsset>& texture);
	void RecordTextureDirtyReason(const char* reason);
	void QueueTextureImageTableMetadata(const std::shared_ptr<TextureAsset>& texture);
	void FlushPendingTextureImageTableMetadata();
	// Lets go of the images of destroyed textures, a share of the rows per drain. A published table owns the images of its own
	// rows, so an image stays until the last frame that reads such a table has retired.
	void RetireDeadTextureImageRows();
	void AppendTextureDisplayGates(const TextureAsset& texture,
		const TextureAsset::PublishedBindingSnapshot& published,
		std::vector<br::render::ArtifactIntent>& intents);
	void SubmitTextureDisplayGates(std::vector<br::render::ArtifactIntent> gates);
	void PublishTextureImageTable();
	MaterialTextureStreamingStats BuildTextureStreamingStats() const;

	std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::Resource>, org::ResourceIdentifier::Hasher> m_resources;
	std::shared_ptr<DynamicStructuredBuffer<TextureStreamingGPUInfo>> m_textureStreamingMetadataBuffer;
	std::shared_ptr<PublishedStateResourceResolver> m_textureImageTableResolver;
	br::render::VersionedGpuBufferJournal m_textureImageTableJournal{ sizeof(TextureStreamingGPUInfo) };
	std::shared_ptr<br::render::VersionedBufferFamily> m_textureImageTableFamily;
	std::shared_ptr<const org::BindingTableVersion> m_textureImageBindings;
	// The texture of each written row, and where the next sweep for destroyed ones starts. Worker drain only.
	std::vector<std::pair<std::uint32_t, std::weak_ptr<TextureAsset>>> m_textureImageRowOwners;
	std::size_t m_textureImageRowSweep = 0;
	std::mutex m_pendingTextureImageTableMetadataMutex;
	std::vector<std::weak_ptr<TextureAsset>> m_pendingTextureImageTableMetadata;
	std::unordered_set<std::uint32_t> m_pendingTextureImageTableMetadataIDs;
	std::uint64_t m_textureImageTableEpoch = 0;
	// Display gates already requested per streaming texture, one bit per
	// br::render::TextureDisplayQuality. Worker drain only.
	static constexpr std::uint8_t kAllTextureDisplayGates = 0b11u;
	std::unordered_map<std::uint32_t, std::uint8_t> m_textureDisplayGatesRequested;
	std::uint64_t m_textureDisplayGateRevision = 0;
	std::uint64_t m_textureImageTableLogicalExtent = 1;
	bool m_textureImageTableDirty = false;
	br::render::ArtifactVersionHandle m_textureImageTableHandle;
	// Set while the newest submitted table root has not reached UploadSubmitted;
	// cleared by that root's awaiter so the worker never polls the graph.
	std::atomic<bool> m_textureImageTableBuildInFlight{ false };
	// How that root ended, for the next drain: 1 built, 2 failed. Set before the flag above is cleared.
	std::atomic<int> m_textureImageTableOutcome{ 0 };
	br::render::StateBuildRetry m_textureImageTableRetry;
	// Takes the outcome up. After a failure the rows go under a new epoch, and the drain runs again once the wait is over.
	void ObserveTextureImageTableOutcome();
	std::mutex m_textureImageTableAwaiterMutex;
	br::render::ArtifactAwaiter m_textureImageTableAwaiter;
	std::uint32_t m_framesInFlight = 1;
	std::uint64_t m_lastTextureImageTableAdmissionRetirementEpoch = 0;
	std::atomic<std::uint64_t> m_textureImageTableAcknowledgedEpoch{ 0 };
	std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_textureStreamingFeedbackBuffer;
	// The image-table journal, hold chunks and bootstrap metadata buffer have a
	// single writer: the serialized worker drain (m_commandPump).
	std::unordered_map<uint64_t, std::weak_ptr<TextureAsset>> m_textureAssetsByImageResourceID;
	std::unordered_map<uint32_t, std::weak_ptr<TextureAsset>> m_streamingTexturesByID;
	std::unordered_map<uint32_t, uint64_t> m_textureStreamingMetadataRevisions;
	std::vector<uint32_t> m_activeTextureStreamingFeedbackIDs;
	std::unordered_set<uint32_t> m_activeTextureStreamingFeedbackIDSet;
	mutable std::mutex m_activeFeedbackMutex;
	mutable std::mutex m_textureStreamingFeedbackMutex;
	std::vector<std::pair<uint32_t, uint32_t>> m_pendingTextureStreamingFeedback;
	std::vector<std::pair<uint32_t, float>> m_pendingTextureFootprints;             // (streaming texture id, footprint)

	// Worker drain only: what feedback reported since the last tick.
	std::unordered_map<uint32_t, uint32_t> m_textureTopSinceTick;
	std::unordered_map<uint32_t, float> m_textureFootprintSinceTick; // ReportTextureFootprints since the last tick
	// Readiness. Each windowed texture's demand as the last tick saw it; the textures a report since
	// that tick asks more of (both under m_textureStreamingFeedbackMutex); and the textures on screen short of their wanted
	// window at the last tick (in flight or not started).
	struct TickDemand {
		float heldFootprint = std::numeric_limits<float>::infinity();
		uint32_t largest = 1;
		uint32_t coarsest = 0;
		uint32_t resident = 0;
	};
	std::unordered_map<uint32_t, TickDemand> m_tickDemand;
	std::unordered_set<uint32_t> m_unconsumedDemand;
	std::atomic<uint32_t> m_shortVisibleTextures{ 0 };
	struct TexturePolicyState {
		float heldFootprint = std::numeric_limits<float>::infinity();  // the last report, held kHoldTicks
		uint32_t age = br::texturestreaming::kHoldTicks;               // ticks since that report
		br::texturestreaming::Pace pace{};
		uint32_t pendingTop = br::texturestreaming::kNoWindow;         // asked for, not resident yet
		uint32_t pendingTicks = 0;
		uint32_t loadFailures = 0;                                     // window changes failed in a row
		uint32_t retryTicks = 0;                                       // ticks until the next one may start
		uint32_t wantedTop = 0;                                        // the last tick's choice, for the stats
		bool visible = false;
		// Bytes of the window from each top, for the shape they were computed for.
		uint32_t bytesWidth = 0, bytesHeight = 0, bytesMips = 0;
		rhi::Format bytesFormat = rhi::Format::Unknown;
		std::vector<uint64_t> bytesFrom;
	};
	std::unordered_map<uint32_t, TexturePolicyState> m_texturePolicy;
	br::texturestreaming::Pullback m_pullback{};
	std::shared_ptr<org::services::memory::MemoryShares::Client> m_memoryClient; // of br::VideoMemoryShares()
	std::chrono::steady_clock::time_point m_lastPolicyTick{};
	TextureStreamingBudgetStats m_budgetStats{};  // the last tick's, published with the stats
	std::vector<uint32_t> m_dirtyTextureStreamingIDs;
	std::unordered_set<uint32_t> m_dirtyTextureStreamingIDSet;
	std::vector<uint32_t> m_texturesNeedingUploadAdvance;
	std::unordered_set<uint32_t> m_texturesNeedingUploadAdvanceSet;
	std::unordered_map<uint64_t, TextureBindingOwner> m_bindingsByID;
	std::unordered_map<uint32_t, std::vector<uint64_t>> m_bindingIDsByStreamingTextureID;
	std::unordered_map<uint32_t, uint32_t> m_alphaTestedBindingCountsByStreamingTextureID;
	std::unordered_map<uint32_t, uint32_t> m_idleCoarseningDisabledBindingCountsByStreamingTextureID;
	std::unordered_map<uint32_t, std::map<uint32_t, uint32_t>> m_maximumResidentTopMipBindingCountsByStreamingTextureID;
	std::atomic<uint64_t> m_nextBindingID{1u};
	TextureFactory* m_textureFactory = nullptr;
	br::render::RendererStateRequestService* m_rendererStateRequests = nullptr;
	std::shared_ptr<org::runtime::IUploadService> m_uploadService;
	std::shared_ptr<org::runtime::IDescriptorService> m_descriptorService;
	std::shared_ptr<br::render::TexturePipelineServices> m_pipelineServices;
	std::mutex m_pipelineMutex;
	std::unordered_set<uint32_t> m_pipelineResidenciesInFlight;
	std::unordered_map<uint32_t, uint64_t> m_pipelineProcessedKeyHashes;  // under m_pipelineMutex; for DescribePipelineTexture
	struct CompletedPipelineResidency {
		uint32_t streamingTextureID = 0;
		std::string failure;  // empty when the image was made resident
	};
	std::vector<CompletedPipelineResidency> m_completedPipelineResidencies;
	std::unordered_map<uint32_t, br::render::ArtifactAwaiter> m_pipelineResidencyAwaiters;
	std::unordered_map<uint64_t, br::render::ArtifactAwaiter> m_pipelineProcessedAwaiters;
	std::unordered_map<uint32_t, uint64_t> m_pipelineResidencyRevisions;  // worker drain only
	std::unordered_map<uint32_t, std::vector<std::function<void(bool)>>> m_pipelineLoadCallbacks;  // m_pipelineMutex
	std::mutex m_graphBindingAwaiterMutex;
	std::unordered_map<uint32_t, br::render::ArtifactAwaiter> m_graphBindingAwaiters;
	std::mutex m_bindingMailboxMutex;
	std::unordered_set<uint32_t> m_activeBindingMailboxRequests;
	std::unordered_set<uint32_t> m_dirtyBindingMailboxes;
	std::unique_ptr<MaterialTextureTransferService> m_materialTextureTransfers;
	TaskScope m_taskScope;
	std::mutex m_workerCommandMutex;
	std::deque<WorkerCommand> m_workerCommands;
	br::SerializedTaskPump m_commandPump;
	std::atomic<bool> m_workerQuit{false};
	uint64_t m_lastProcessedReadbackFence = 0;
	std::atomic<bool> m_initialized{false};
	struct ReadbackSlot {
		std::shared_ptr<org::Buffer> staging;
		std::vector<uint32_t> activeStreamingTextureIDs;
		uint64_t capacityBytes = 0;
		uint64_t copyBytes = 0;
		uint64_t fenceValue = 0;
		// Set when the copy failed on the submission thread (ExternalClient::Signal::failed): its fence value is reached anyway.
		std::shared_ptr<const std::atomic<bool>> failed;
		bool inFlight = false;
	};
	struct ReadbackCallbackState {
		std::mutex mutex;
		TextureStreamingManager* owner = nullptr;
	};
	std::shared_ptr<ReadbackCallbackState> m_readbackCallbackState =
		std::make_shared<ReadbackCallbackState>();
	rhi::TimelinePtr m_readbackFencePtr;
	rhi::Timeline m_readbackFence;
	std::atomic<uint64_t> m_readbackFenceCounter{0};
	std::mutex m_readbackSlotMutex;
	std::vector<ReadbackSlot> m_readbackSlots;
	uint32_t m_readbackSlotCursor = 0;
	mutable std::mutex m_statsMutex;
	MaterialTextureStreamingStats m_publishedStats;
	uint64_t m_publishedStatsSequence = 1;
	std::chrono::steady_clock::time_point m_lastStatsBuild{}; // serialized drain only
	std::chrono::steady_clock::time_point m_lastTextureUpdateStatsLog = {};
	uint64_t m_textureDirtyReasonFeedback = 0;
	uint64_t m_textureDirtyReasonIdleCoarsen = 0;
	uint64_t m_textureDirtyReasonTrackBinding = 0;
	uint64_t m_textureDirtyReasonUploadStateRevision = 0;
	uint64_t m_textureDirtyReasonUploadPending = 0;
	uint64_t m_textureDirtyReasonOther = 0;
	std::atomic<uint64_t> m_textureBindingRefreshCount{0};
	uint64_t m_textureBindingChangedWithoutOwnerCount = 0;
};
