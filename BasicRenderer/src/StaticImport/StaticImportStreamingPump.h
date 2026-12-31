#pragma once

// The static-import streaming pump.
//
// The publish side of static streaming: it drains the ready diffs, template requests
// and removals that the worker pool produces, trims them against the groups still
// desired, and applies the result to the scene. UpdateStaticStreaming is the per-frame
// entry point.

#include <algorithm>
#include <BasicRenderer/Streaming/ObjectRequests.h>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <BasicRenderer/Streaming/StaticObjectRequestService.h>
#include <BasicTelemetry/Tracy.h>

#include <BasicRenderer/StaticImport/StaticImportShared.h>

#include <BasicRenderer/StaticImport/Advanced/StaticImportSupport.h>
#include <BasicRenderer/StaticImport/Advanced/StaticImportCapacityBroker.h>
#include <BasicRenderer/StaticImport/Advanced/StaticImportIdentity.h>
#include <BasicRenderer/StaticImport/Advanced/StaticImportMessages.h>
#include <BasicRenderer/StaticImport/StaticStreamCounters.h>
#include "StaticImport/StaticImportCoordinator.h"
#include "StaticImport/StaticImportDrainScheduler.h"
#include "StaticImport/StaticGroupLifecycleStore.h"
#include "StaticImport/StaticImportPipelineState.h"
#include "StaticImport/StaticImportWorkBus.h"
#include "StaticImport/StaticStreamingContext.h"

namespace br::staticimport
{


	class StaticImportStreamingPump
	{
	public:
		struct Hooks
		{
			std::function<std::size_t()> liveStaticObjectCount;
			// The host's object counters, reported in the periodic status log.
			std::function<StaticHostObjectCounters()> hostObjectCounters;
		};

		// Collaborators arrive at construction: there is no window in which this
		// object exists unbound, and a missing one is a compile error.
		StaticImportStreamingPump(const StaticStreamingContext& ctx, StaticImportCoordinator& coordinator, StaticGroupLifecycleStore& lifecycle, StaticImportCapacityBroker& capacity, Hooks hooks);

		StaticStreamBudget MakeStaticStreamBudget() const;

		bool DirectStaticImportAvailable() const
		{
			return _shared->hasSceneIngestionServices &&
				_shared->sceneIngestionServices.objects != nullptr &&
				_shared->sceneIngestionServices.meshes != nullptr &&
				_shared->sceneIngestionServices.materials != nullptr &&
				_shared->sceneIngestionServices.assetRequests != nullptr;
		}

		// Replaces the registered extensions. Only while the pipeline has not started.
		void SetExtensions(std::span<br::staticimport::IStaticImportExtension* const> extensions);

		// Its geometry takes some frames to come in, and nothing else tells when it is there.
		static constexpr std::chrono::milliseconds kWaitingTemplatePoll{ 5 };
		void ScheduleStaticTemplatePublicationRetry(std::chrono::milliseconds delay = std::chrono::milliseconds(50));

		void UpdateStaticStreaming();

		// Gives back what the templates in staticTemplateReleases hold. On the template publication lane, like the next.
		void ReleaseTemplates();

		void DrainTemplateRequests(const StaticStreamBudget& budget);

		// The templates that waited for their geometry and have it now. True while others wait: call again soon.
		bool PublishWaitingTemplates();

		StaticImportServiceStats GetStatsSnapshot() const;

		std::uint64_t StaticPreparationQueueDepth() const;

		br::render::ObjectStorageStats CaptureObjectManagerStats() const
		{
			if (!_shared->hasSceneIngestionServices || !_shared->sceneIngestionServices.objects) {
				return {};
			}
			return _shared->sceneIngestionServices.objects->GetStats();
		}

	private:
		// Every extension's IsMaterialReadyForTemplatePublication.
		bool IsMaterialReadyForTemplatePublication(const Material& material) const;

		void FlushDirectStaticWorkloadCountUpdates( const std::unordered_map<DrawWorkloadKey, std::uint32_t, DrawWorkloadKey::Hasher>& dirtyWorkloadSpans);

		// Drops the batch's imports whose group is no longer desired at their revision
		// (host imports and host groups ask their owners). Returns whether any remain.
		bool TrimPreparedBatchToDesiredGroups( PreparedDirectStaticImportBatch& batch, const StaticDesiredGroupRevisions& desiredGroups, std::uint64_t generation, std::vector<StaticImportGroupAck>* droppedAcks) const;

		// Every extension's IsHostGroupCurrent for a prepared host-resident group.
		[[nodiscard]] bool IsHostGroupCurrent(const PreparedDirectStaticImport& prepared) const;

		void CompleteStaticTemplateArtifacts(StaticTemplateRefsPublished packet);

		void QueueMaterializedDecisionCleanup(std::list<StaticImportMaterializedPublishDecision>& decisions);

		bool FlushGroupAckBacklog();

		void QueueStaticImportGroupAckForCoordinator(StaticImportGroupAck ack)
		{
			if (ack.unpublished.empty() &&
				ack.requeue.empty() && ack.dropped.empty()) {
				return;
			}
			_importState->staticImportGroupAckBacklog.push_back(std::move(ack));
			(void)FlushGroupAckBacklog();
		}

		bool FlushTransactionMaterializeBacklog();

		bool QueueStaticImportTransactionMaterializeJob(StaticImportTransactionPrepareJob job)
		{
			_importState->staticImportTransactionMaterializeBacklog.push_back(std::move(job));
			(void)FlushTransactionMaterializeBacklog();
			return true;
		}

		void EnsureWorkersStarted();

		void UpdateStaticStreamingDirectImportService(std::chrono::steady_clock::time_point updateBegin);

		void DrainReadyDiffs( std::size_t& applied, std::size_t& pendingOrSkipped, std::size_t& upsertsThisFrame, const StaticStreamBudget& budget, std::unordered_map<DrawWorkloadKey, std::uint32_t, DrawWorkloadKey::Hasher>* dirtyWorkloadSpans = nullptr);

		void LogStaticStreamStatus();
		void LogStaticPublicationAdmissionStall(std::chrono::steady_clock::time_point now);

		// The draw records' required geometry coverage last seen; a rise wakes the coordinator.
		std::uint64_t _observedRequiredGeometryCoverage = 0;
		StaticImportShared* _shared;
		StaticImportWorkBus* _bus;
		StaticImportPipelineState* _importState;
		StaticImportDrainScheduler* _drains;
		StaticStreamCounters* _counters;
		const br::staticimport::StaticImportSettings* _settings;
		std::span<br::staticimport::IStaticImportExtension* const> _extensions;
		StaticImportCoordinator* _coordinator;
		StaticGroupLifecycleStore* _lifecycle;
		StaticImportCapacityBroker* _capacity;
		Hooks _hooks;

		// On the template publication lane. A template that got its rows, and that nobody knows of before its geometry is in, or kMostTemplateWait is over.
		struct WaitingTemplate
		{
			DirectStaticTemplateKey key;
			std::shared_ptr<const br::render::StaticMeshTemplateRef> ref;
			std::chrono::steady_clock::time_point latest;
		};
		static constexpr std::chrono::milliseconds kMostTemplateWait{ 5000 };
		std::vector<WaitingTemplate> _waitingTemplates;
	};
}
