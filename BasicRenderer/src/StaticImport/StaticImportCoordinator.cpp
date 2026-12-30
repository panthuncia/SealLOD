// Method definitions for StaticImportCoordinator.

#include <BasicRenderer/Streaming/ObjectRequests.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include "StaticImport/StaticImportCoordinator.h"

#include <cstdlib>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/StaticGeometryRequestService.h>
#include <BasicRenderer/Streaming/StaticObjectRequestService.h>

namespace br::staticimport
{
	namespace {
		struct SkippedRediscovery { std::uint64_t generation, placements; };
		struct MembershipTrace {
			std::mutex mutex;
			std::ofstream out;
			std::unordered_map<std::uint64_t, SkippedRediscovery> skipped;
			MembershipTrace(const char* path) : out(std::string(path) + ".lifecycle.csv") {
				out << "event,group_id,target_generation,owner_generation,placements\n";
			}
		};
		MembershipTrace* SceneMembershipTrace() {
			static auto trace = []() -> std::unique_ptr<MembershipTrace> {
				const auto* path = std::getenv("SARP_SCENE_MEMBERSHIP_OUT");
				return path && path[0] ? std::make_unique<MembershipTrace>(path) : nullptr;
			}();
			return trace.get();
		}
	}

	StaticImportCoordinator::StaticImportCoordinator(const StaticStreamingContext& ctx, StaticGroupLifecycleStore& lifecycle, StaticImportCapacityBroker& capacity, br::SerializedTaskPump& pump)
		: _unusedTemplates(std::chrono::milliseconds(ctx.settings.unusedRootGraceMs)),
		  _unusedAssets(std::chrono::milliseconds(ctx.settings.unusedRootGraceMs))
	{
		_shared = &ctx.shared;
		_bus = &ctx.bus;
		_importState = &ctx.importState;
		_drains = &ctx.drains;
		_settings = &ctx.settings;
		_assets = &ctx.assets;
		_extensions = ctx.extensions;
		_lifecycle = &lifecycle;
		_capacity = &capacity;
		_pump = &pump;
		_state.hostKeyBlocks.resize(_extensions.size());
	}

	void StaticImportCoordinator::SetExtensions(std::span<br::staticimport::IStaticImportExtension* const> extensions)
	{
		_extensions = extensions;
		_state.hostKeyBlocks.resize(_extensions.size());
	}

	std::size_t StaticImportCoordinator::ExtensionIndex(const br::staticimport::IStaticImportExtension& extension) const
	{
		for (std::size_t index = 0; index < _extensions.size(); ++index) {
			if (_extensions[index] == std::addressof(extension)) return index;
		}
		return _extensions.size();
	}

	bool StaticImportCoordinator::HasHostKeyWaiters(const StaticImportDependencyKey& key) const
	{
		return std::ranges::any_of(_state.hostKeyBlocks, [&](const HostKeyBlocks& blocks) {
			return blocks.dependencyWaiters.contains(key);
		});
	}

	std::size_t StaticImportCoordinator::BlockedHostKeyCount() const
	{
		std::size_t count = 0;
		for (const auto& blocks : _state.hostKeyBlocks) {
			count += blocks.blockedKeys.size();
		}
		return count;
	}

	bool StaticImportCoordinator::IsHostKeyBlocked(const br::staticimport::IStaticImportExtension& owner, std::uint64_t hostKey) const
	{
		const auto index = ExtensionIndex(owner);
		return index < _state.hostKeyBlocks.size() && _state.hostKeyBlocks[index].blockedKeys.contains(hostKey);
	}

	void StaticImportCoordinator::UnblockHostKey(const br::staticimport::IStaticImportExtension& owner, std::uint64_t hostKey)
	{
		const auto index = ExtensionIndex(owner);
		if (index < _state.hostKeyBlocks.size()) {
			ClearHostKeyBlock(_state.hostKeyBlocks[index], hostKey);
		}
	}

	void StaticImportCoordinator::ClearHostKeyBlock(HostKeyBlocks& blocks, std::uint64_t hostKey)
	{
		if (auto blockedIt = blocks.blockedKeys.find(hostKey); blockedIt != blocks.blockedKeys.end()) {
			for (const auto& dependencyKey : blockedIt->second) {
				if (auto waitersIt = blocks.dependencyWaiters.find(dependencyKey); waitersIt != blocks.dependencyWaiters.end()) {
					waitersIt->second.erase(hostKey);
					if (waitersIt->second.empty()) {
						blocks.dependencyWaiters.erase(waitersIt);
					}
				}
			}
			blocks.blockedKeys.erase(blockedIt);
		}
		blocks.holds.erase(hostKey);
	}

	void StaticImportCoordinator::HoldResolvedTemplate(const StaticImportDependencyRequest& dependency, StaticVariantHold* hold) const
	{
		if (!hold || dependency.key.kind != StaticImportDependencyKind::Template) return;
		const auto* ref = LiveTemplate(DirectStaticTemplateKeyFromDependency(dependency.key));
		if (ref && ref->root) hold->Add(br::render::RootHandle::Acquire(ref->root));
	}

	StaticHostKeyBlockResult StaticImportCoordinator::BlockHostKey(const br::staticimport::IStaticImportExtension& owner, std::uint64_t hostKey, std::vector<StaticImportDependencyRequest> dependencies, std::shared_ptr<StaticVariantHold> hold)
	{
		const auto index = ExtensionIndex(owner);
		if (index >= _state.hostKeyBlocks.size()) {
			return StaticHostKeyBlockResult::Failed;
		}
		ClearHostKeyBlock(_state.hostKeyBlocks[index], hostKey);

		std::unordered_set<StaticImportDependencyKey, StaticImportDependencyKeyHash> remaining;
		remaining.reserve(dependencies.size());
		for (auto& dependency : dependencies) {
			if (IsDependencyResolved(dependency)) {
				HoldResolvedTemplate(dependency, hold.get());
				continue;
			}
			if (IsDependencyFailed(dependency)) {
				// The key waits for nothing now: its waiters for the dependencies before this one go too.
				_state.hostKeyBlocks[index].blockedKeys.insert_or_assign(hostKey, std::move(remaining));
				ClearHostKeyBlock(_state.hostKeyBlocks[index], hostKey);
				FailDependency(dependency.key);
				return StaticHostKeyBlockResult::Failed;
			}
			remaining.insert(dependency.key);
			_state.hostKeyBlocks[index].dependencyWaiters[dependency.key].insert(hostKey);
			(void)SubmitDependencyRequest(std::move(dependency));
		}

		if (remaining.empty()) {
			return StaticHostKeyBlockResult::Ready;
		}
		_state.hostKeyBlocks[index].blockedKeys.insert_or_assign(hostKey, std::move(remaining));
		if (hold) _state.hostKeyBlocks[index].holds.insert_or_assign(hostKey, std::move(hold));
		return StaticHostKeyBlockResult::Blocked;
	}

	std::optional<StaticImportDependencyRequest> StaticImportCoordinator::TakePendingDependency(const StaticImportDependencyKey& key)
	{
		auto pending = _state.pendingDependencyRequests.find(key);
		if (pending == _state.pendingDependencyRequests.end()) return std::nullopt;
		auto dependency = std::move(pending->second);
		_state.pendingDependencyRequests.erase(pending);
		return dependency;
	}

	void StaticImportCoordinator::SettleDependency(StaticImportDependencyRequest request, StaticImportDependencyResultStatus status, std::chrono::steady_clock::duration retryDelay)
	{
		const auto key = request.key;
		if (status == StaticImportDependencyResultStatus::Ready) {
			ResolveDependency(key);
		} else if (status == StaticImportDependencyResultStatus::Failed) {
			FailDependency(key);
		} else if (HasHostKeyWaiters(key) ||
			_state.graphDependencyWaiters.contains(key)) {
			_state.delayedDependencyRequests.insert_or_assign(key, DelayedStaticImportDependencyRequest{
				.request = std::move(request),
				.dueAt = std::chrono::steady_clock::now() + retryDelay
			});
		}
	}

	void StaticImportCoordinator::SubmitHostImportBatch(PreparedDirectStaticImportBatch batch)
	{
		batch.generation = _state.hostLivenessGeneration;
		batch.publishTicketID = _state.nextPublishTicketID++;
		for (auto& import : batch.imports) {
			import.generation = batch.generation;
		}
		(void)_drains->PushBlocking(_bus->staticImportCompletedOutput, std::move(batch));
	}

	void StaticImportCoordinator::Drain()
	{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::Drain");
		if (_shared->staticImportServiceStop.load(std::memory_order_acquire)) {
			PublishStats(true);
			return;
		}
		const auto sliceDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
		do {
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::Tick");
			bool didWork = false;
			didWork = ConsumeHostLivenessChange() || didWork;
			didWork = DrainGroupAcks() || didWork;
			didWork = DrainGeometryCoverage() || didWork;
			didWork = DrainTemplateRefs() || didWork;
			didWork = DrainGroupChanges() || didWork;
			for (auto* extension : _extensions) {
				didWork = extension->DrainPreparedResults() || didWork;
			}
			didWork = DrainAssetResults() || didWork;
			didWork = DrainMaterialResults() || didWork;
			didWork = DrainShaderVariantResults() || didWork;
			for (auto* extension : _extensions) {
				didWork = extension->DrainDependencyResults() || didWork;
			}
			didWork = DrainStaticGroupSuspensionRequests() || didWork;
			didWork = DrainGroupResults() || didWork;
			didWork = DrainMaterializedValidationRequests() || didWork;
			didWork = PromoteNotifiedAssetDependencies() || didWork;
			didWork = ReconcileOrphanedAssetDependencies() || didWork;
			didWork = PumpDueDependencyRequests() || didWork;
			didWork = DrainUnusedRoots() || didWork;
			didWork = ScheduleGroups() || didWork;
			bool retirementPending = !_bus->staticImportRemovalOutput.Empty() ||
				!_bus->staticRetirementOwnershipRequests.Empty() || !_bus->staticRetirementPayloadRequests.Empty() ||
				!_bus->staticRetirementCompletions.Empty();
			{
				std::lock_guard lock(_importState->staticRetirementMutex);
				retirementPending = retirementPending || !_importState->staticRetirementsAwaitingPublication.empty();
			}
			const bool quiescent = !didWork && !retirementPending &&
				_bus->staticImportGroupChanges.Empty() &&
				_state.pendingGroups.empty() && _state.pendingGroupQueue.empty() &&
				_state.readyGroups.empty() && _state.groupSuspensions.empty() &&
				_state.pendingDependencyRequests.empty() && _state.delayedDependencyRequests.empty() &&
				std::ranges::all_of(_extensions, [](const auto* extension) {
					return extension->PendingHostKeyCount() == 0;
				}) &&
				BlockedHostKeyCount() == 0;
			PublishStats(_state.pendingGroups.empty() ||
				(quiescent && !_importState->staticImportCoordinatorPublishedQuiescent));
			_importState->staticImportCoordinatorPublishedQuiescent = quiescent;
			if (!didWork) break;
		} while (std::chrono::steady_clock::now() < sliceDeadline &&
			!_shared->staticImportServiceStop.load(std::memory_order_acquire));

		if (HasReadyWork()) {
			_drains->ScheduleCoordinatorDrain();
		} else if (HasWork() &&
			(!_state.pendingGroupQueue.empty() ||
			 _state.producerActiveGroups.empty())) {
			// No producer completion can provide the next wake. Retain one recovery
			// token for a rejected graph batch, a bounded admission tail, or a
			// genuinely non-notifying backend. Dormant variant producers cannot be
			// relied on to wake unrelated groups that have not been submitted yet.
			_drains->ScheduleCoordinatorDrain(std::chrono::milliseconds(2));
		} else {
			// Every drain rearms this wake: the pump keeps one timer, and a slice that ended on its deadline has not run the
			// event-less pass that would find the publication work.
			auto nextDue = NextDependencyPollDue();
			if (const auto publicationDue = NextScenePublicationDue(); publicationDue && (!nextDue || *publicationDue < *nextDue)) {
				nextDue = publicationDue;
			}
			for (const auto unusedDue : { _unusedTemplates.NextDue(), _unusedAssets.NextDue() }) {
				if (unusedDue && (!nextDue || *unusedDue < *nextDue)) nextDue = unusedDue;
			}
			if (nextDue) {
				_drains->ScheduleCoordinatorDrain((std::max)(
					std::chrono::steady_clock::duration::zero(), *nextDue - std::chrono::steady_clock::now()));
			}
		}
		_drains->ScheduleWorkerDrains();
	}

	bool StaticImportCoordinator::ConsumeHostLivenessChange()
	{
		if (!_importState->staticImportHostLivenessChanged.exchange(false, std::memory_order_acq_rel)) {
			return false;
		}
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::ConsumeHostLivenessChange");
		_state.hostLivenessGeneration = _importState->staticImportHostLivenessGeneration.load(std::memory_order_acquire);
		_state.stats.generation = _state.hostLivenessGeneration;
		DropStaleHostGroups(true);
		MarkStaticImportCoordinatorLivenessChanged();
		return true;
	}

	bool StaticImportCoordinator::IsDependencyResolved(const StaticImportDependencyRequest& request) const
	{
		switch (request.key.kind) {
		case StaticImportDependencyKind::Template:
			return LiveTemplate(DirectStaticTemplateKeyFromDependency(request.key)) != nullptr;
		case StaticImportDependencyKind::Asset:
			return _assets->TryGetReadyParts(
				request.assetRequest.modelPath,
				br::staticimport::StaticMaterialVariant{}) != nullptr;
		case StaticImportDependencyKind::MaterialVariant:
			return _assets->TryGetReadyParts(
				request.materialVariantRequest.modelPath,
				request.materialVariantRequest.variant) != nullptr;
		case StaticImportDependencyKind::ShaderVariant:
			if (_shared->hasSceneIngestionServices && _shared->sceneIngestionServices.shaderVariants) {
				// A failed variant is settled too: its groups load without it (CollectDirectStaticShaderVariantDependencies).
				return _shared->sceneIngestionServices.shaderVariants->RequestShaderVariant(
					request.shaderVariantRequest.request) != ShaderVariantStatus::Pending;
			}
			return false;
		case StaticImportDependencyKind::Host:
			return request.hostRequest.owner &&
				request.hostRequest.owner->IsHostDependencyReady(request.hostRequest.dependency);
		}
		return false;
	}

	bool StaticImportCoordinator::IsDependencyFailed(const StaticImportDependencyRequest& request) const
	{
		switch (request.key.kind) {
		case StaticImportDependencyKind::Template:
			return !request.templateRequest.mesh || !request.templateRequest.material ||
				_state.failedTemplateKeys.contains(
					DirectStaticTemplateKeyFromDependency(request.key));
		case StaticImportDependencyKind::Asset:
			return request.assetRequest.modelPath.empty() || _assets->HasKnownFailure(request.assetRequest.modelPath);
		case StaticImportDependencyKind::MaterialVariant:
			return request.materialVariantRequest.modelPath.empty() ||
				_assets->HasKnownFailure(request.materialVariantRequest.modelPath);
		case StaticImportDependencyKind::ShaderVariant:
			return !_shared->hasSceneIngestionServices || !_shared->sceneIngestionServices.shaderVariants;
		case StaticImportDependencyKind::Host:
			return !request.hostRequest.owner ||
				request.hostRequest.owner->IsHostDependencyFailed(request.hostRequest.dependency);
		}
		return true;
	}

	bool StaticImportCoordinator::IsHostGroupCurrent(std::uint64_t groupID, std::uint64_t residencyGeneration) const
	{
		return std::ranges::all_of(_extensions, [&](const auto* extension) {
			return extension->IsHostGroupCurrent(groupID, residencyGeneration);
		});
	}

	void StaticImportCoordinator::DropStaleHostGroups(bool requeueLive)
	{
		std::vector<std::uint64_t> staleGroups;
		for (const auto& [groupID, record] : _state.pendingGroups) {
			if (!record) continue;
			const auto& group = record->descriptor;
			if (group.residencyClass == StaticImportResidencyClass::HostGroup) {
				if (!IsGroupLive(*record)) {
					staleGroups.push_back(groupID);
				} else if (requeueLive) {
					(void)QueueGroupIfRunnable(groupID);
				}
			}
		}
		for (const auto groupID : staleGroups) {
			(void)RemoveGroup(groupID);
			++_state.stats.staleGroupsDropped;
		}
	}

	bool StaticImportCoordinator::IsGroupLive(const StaticGroupLifecycleRecord& record) const
	{
		const auto& group = record.descriptor;
		if (group.residencyClass == StaticImportResidencyClass::HostGroup) {
			return IsHostGroupCurrent(record.groupID, group.residencyGeneration);
		}
		// A placed group is live while its add is the desired one: a group removed
		// and added again is a new add, and the work of the earlier add is stale.
		const auto desired = _state.desiredGroups.find(record.groupID);
		return desired != _state.desiredGroups.end() && desired->second.revision == group.groupRevision;
	}

	bool StaticImportCoordinator::IsPreparedLive(const PreparedDirectStaticImport& prepared) const
	{
		if (prepared.residencyClass == StaticImportResidencyClass::HostGroup) {
			return IsHostGroupCurrent(prepared.groupID, prepared.residencyGeneration);
		}
		const auto desired = _state.desiredGroups.find(prepared.groupID);
		return desired != _state.desiredGroups.end() && desired->second.revision == prepared.groupRevision;
	}

	void StaticImportCoordinator::ClearGroupBlockers(std::uint64_t groupID)
	{
		if (auto suspensionIt = _state.groupSuspensions.find(groupID);
			suspensionIt != _state.groupSuspensions.end()) {
			for (const auto& dependencyKey : suspensionIt->second.remaining) {
				auto waitersIt = _state.graphDependencyWaiters.find(dependencyKey);
				if (waitersIt == _state.graphDependencyWaiters.end()) continue;
				waitersIt->second.erase(groupID);
				if (waitersIt->second.empty()) _state.graphDependencyWaiters.erase(waitersIt);
			}
			_state.groupSuspensions.erase(suspensionIt);
		}
		_state.groupCheckpoints.erase(groupID);
	}

	void StaticImportCoordinator::ReleasePreparedTicket(std::uint64_t ticketID)
	{
		if (ticketID == 0) return;
		if (const auto found = _state.preparedBytesByPublishTicket.find(ticketID);
			found != _state.preparedBytesByPublishTicket.end()) {
			_state.preparedUnpublishedBytes -= (std::min)(
				_state.preparedUnpublishedBytes, found->second);
			_state.preparedBytesByPublishTicket.erase(found);
		}
		if (const auto found = _state.materializedBytesByPublishTicket.find(ticketID);
			found != _state.materializedBytesByPublishTicket.end()) {
			_state.materializedUnpublishedBytes -= (std::min)(
				_state.materializedUnpublishedBytes, found->second);
			_state.materializedBytesByPublishTicket.erase(found);
		}
	}

	void StaticImportCoordinator::TransferPreparedTicketToMaterialized(std::uint64_t ticketID)
	{
		if (ticketID == 0 || _state.materializedBytesByPublishTicket.contains(ticketID)) return;
		const auto found = _state.preparedBytesByPublishTicket.find(ticketID);
		if (found == _state.preparedBytesByPublishTicket.end()) return;
		const auto bytes = found->second;
		_state.preparedUnpublishedBytes -= (std::min)(
			_state.preparedUnpublishedBytes, bytes);
		_state.preparedBytesByPublishTicket.erase(found);
		_state.materializedBytesByPublishTicket.emplace(ticketID, bytes);
		_state.materializedUnpublishedBytes += bytes;
	}

	void StaticImportCoordinator::CountPendingGroup(StaticGroupLifecycleRecord& record, const br::render::ArtifactAddress& variantAddress)
	{
		const auto gateID = StaticVariantGateID(variantAddress);
		const auto [found, added] = _state.variantStates.try_emplace(gateID);
		auto& variant = found->second;
		if (added) {
			variant.modelPath = std::string{ record.descriptor.ModelPath() };
			variant.variant = record.descriptor.MaterialVariant();
			variant.overrideHash = record.descriptor.materialVariant.hash;
			variant.address = variantAddress;
			variant.assetRoot = std::make_shared<br::render::RootRecord>(gateID, _importState->returnedAssetRoots);
			++_state.variantsByModel[variant.modelPath];
		}
		if (variant.pendingGroups++ == 0) {
			variant.hold = std::make_shared<StaticVariantHold>();
			variant.pendingUse = br::render::RootHandle::Acquire(variant.assetRoot);
		}
		record.countedVariant = gateID;
	}

	void StaticImportCoordinator::NotePacketOfVariant(std::uint64_t gateID, std::uint64_t packetID)
	{
		auto& packets = _state.variantStates.at(gateID).packets;
		if (!packets.empty() && packets.back() == packetID) return;
		// The list only needs the packets that still run: it is trimmed each time it has doubled.
		if (packets.size() == packets.capacity())
			std::erase_if(packets, [&](const auto known) { return !_state.packetArtifactVersions.contains(known); });
		packets.push_back(packetID);
	}

	void StaticImportCoordinator::UncountPendingGroup(StaticGroupLifecycleRecord& record)
	{
		const auto found = _state.variantStates.find(std::exchange(record.countedVariant, 0));
		if (found == _state.variantStates.end() || --found->second.pendingGroups != 0) return;
		auto& variant = found->second;
		if (_settings->letGoOfUnusedRoots && _state.variantArtifactVersions.erase(variant.address) != 0) {
			// Its result names templates that nothing holds from here on. The next group of the variant has it built again.
			// A packet that requires this version and has other groups would fail with it.
			for (const auto packetID : variant.packets) {
				if (_state.packetArtifactVersions.contains(packetID)) _state.packetsOfReleasedVariants.push_back(packetID);
			}
			ClearGroupBlockers(found->first);
			++_state.artifactRequestRevision;
			_shared->sceneIngestionServices.execution.stateRequests->ReleaseBatch({ std::addressof(variant.address), 1u });
		}
		variant.packets.clear();
		variant.hold->Close();
		variant.hold.reset();
		variant.pendingUse.Release();
	}

	const br::render::StaticMeshTemplateRef* StaticImportCoordinator::LiveTemplate(const DirectStaticTemplateKey& key) const
	{
		const auto found = _state.templateRefs->find(key);
		if (found == _state.templateRefs->end() || (found->second->root && found->second->root->IsLetGo())) return nullptr;
		return found->second.get();
	}

	bool StaticImportCoordinator::DrainUnusedRoots()
	{
		const auto now = std::chrono::steady_clock::now();
		if (_shared->hasSceneIngestionServices && _shared->sceneIngestionServices.meshes) {
			(void)_unusedTemplates.NoteReturned(_shared->sceneIngestionServices.meshes->ReturnedTemplateRoots(), now);
		}
		(void)_unusedAssets.NoteReturned(*_importState->returnedAssetRoots, now);

		std::size_t templates = 0;
		std::size_t assets = 0;
		_unusedTemplates.TakeDue(now, [&](const std::shared_ptr<br::render::RootRecord>& root) {
			if (_settings->letGoOfUnusedRoots) {
				if (!root->TryLetGo()) return;
				LetGoOfTemplate(root);
			}
			++templates;
		});
		_unusedAssets.TakeDue(now, [&](const std::shared_ptr<br::render::RootRecord>& root) {
			if (_settings->letGoOfUnusedRoots && (!root->TryLetGo() || !LetGoOfAsset(root))) return;
			++assets;
		});
		if (templates == 0 && assets == 0) return false;

		basic_telemetry::AddCounter("SARP.StaticImport.UnusedTemplates", templates);
		basic_telemetry::AddCounter("SARP.StaticImport.UnusedAssets", assets);
		spdlog::info("Static import: {} templates and {} assets were unused for {} ms{}", templates, assets, _settings->unusedRootGraceMs,
			_settings->letGoOfUnusedRoots ? "; they are let go" : "");
		if (!_settings->letGoOfUnusedRoots) return false;

		if (!_bus->staticReleasedAssets.Empty()) _shared->staticImportWorkScheduler.Signal(StaticImportWorkSource::GroupArtifactRelease);
		// A copy costs as much as all templates, so it waits for a published template, or for a share of them to be gone.
		constexpr std::size_t kCopyShare = 16;
		if (_state.goneTemplateKeys.size() * kCopyShare >= _state.templateRefs->size()) PublishTemplateRefs(CopyTemplateRefs());
		_drains->ScheduleWorkerDrains();
		return true;
	}

	void StaticImportCoordinator::LetGoOfTemplate(const std::shared_ptr<br::render::RootRecord>& root)
	{
		const auto known = _state.templatesByRoot.find(root.get());
		if (known == _state.templatesByRoot.end()) return;
		const auto [key, ref] = std::move(known->second);
		_state.templatesByRoot.erase(known);
		// The groups that drew it have left the draw set's authoring state, but frames may still draw them. Nothing of the
		// template is given back before those are done; the grace period says nothing about them.
		_shared->sceneIngestionServices.meshes->RetireAfterFrames(
			[ref, releases = std::weak_ptr(_bus->staticTemplateReleases)] {
				if (const auto queue = releases.lock()) (void)queue->TryPush(StaticTemplateRef(ref));
			});
		// The key may name a later registration already.
		if (const auto listed = _state.templateRefs->find(key); listed == _state.templateRefs->end() || listed->second->root != root) return;
		_state.goneTemplateKeys.push_back(key);
		_state.templateArtifactAwaiters.erase(key);
		_state.templateArtifactVersions.erase(key);
		{
			std::lock_guard lock(_importState->staticTemplateGraphMutex);
			_importState->staticTemplateGraphCompletions.erase(key);
			_importState->staticTemplateGraphSources.erase(key);
		}
		++_state.artifactRequestRevision;
		const auto address = StaticTemplateArtifactAddress(key);
		_shared->sceneIngestionServices.execution.stateRequests->ReleaseBatch({ std::addressof(address), 1u });
	}

	bool StaticImportCoordinator::LetGoOfAsset(const std::shared_ptr<br::render::RootRecord>& root)
	{
		const auto found = _state.variantStates.find(root->ID());
		if (found == _state.variantStates.end() || found->second.assetRoot != root) return false;
		auto& variant = found->second;
		const auto model = _state.variantsByModel.find(variant.modelPath);
		std::vector<std::shared_ptr<const void>> released;
		bool done = !variant.variant.overrides || _assets->ReleaseAsset(variant.modelPath, variant.variant, released);
		if (done && model->second == 1u) done = _assets->ReleaseAsset(variant.modelPath, {}, released);
		for (auto& asset : released) (void)_bus->staticReleasedAssets.TryPush(std::move(asset));
		if (!done) {
			variant.assetRoot = std::make_shared<br::render::RootRecord>(found->first, _importState->returnedAssetRoots);
			_unusedAssets.NoteRefused(variant.assetRoot, std::chrono::steady_clock::now());
			return false;
		}
		{
			std::lock_guard lock(_importState->staticRecipeVariantBindingMutex);
			if (const auto binding = _importState->staticRecipeVariantBindings.find(
					StaticRecipeVariantLookupKey{ variant.modelPath, variant.overrideHash });
				binding != _importState->staticRecipeVariantBindings.end()) _importState->staticRecipeVariantBindings.erase(binding);
		}
		if (--model->second == 0u) _state.variantsByModel.erase(model);
		_state.variantStates.erase(found);
		return true;
	}

	std::shared_ptr<StaticTemplateRefMap> StaticImportCoordinator::CopyTemplateRefs()
	{
		auto refs = std::make_shared<StaticTemplateRefMap>(*_state.templateRefs);
		for (const auto& key : _state.goneTemplateKeys) {
			// The key may name a new template by now.
			if (const auto found = refs->find(key); found != refs->end() && found->second->root && found->second->root->IsLetGo()) refs->erase(found);
		}
		_state.goneTemplateKeys.clear();
		return refs;
	}

	void StaticImportCoordinator::PublishTemplateRefs(std::shared_ptr<StaticTemplateRefMap> refs)
	{
		_state.templateRefs = std::move(refs);
		_state.templateSnapshot = _state.templateRefs;
		std::atomic_store_explicit(std::addressof(_importState->staticTemplateGraphSnapshot), _state.templateSnapshot, std::memory_order_release);
	}

	bool StaticImportCoordinator::RemoveGroup(std::uint64_t groupID, StaticGroupLifecycleStage terminalStage, std::vector<std::shared_ptr<StaticGroupLifecycleRecord>>* deferredReleases)
	{
		if (auto token = _state.groupIntentTokens.find(groupID);
			token != _state.groupIntentTokens.end()) {
			token->second->valid.store(false, std::memory_order_release);
			_state.groupIntentTokens.erase(token);
		}
		ClearGroupBlockers(groupID);
		_state.pendingQueued.erase(groupID);
		_state.workerInFlightGroups.erase(groupID);
		_state.producerActiveGroups.erase(groupID);
		_state.readyGroups.erase(groupID);
		if (const auto ticket = _state.readyGroupTickets.find(groupID);
			ticket != _state.readyGroupTickets.end()) {
			ReleasePreparedTicket(ticket->second);
			_state.readyGroupTickets.erase(ticket);
		}
		if (auto packet = _state.groupPacketIDs.find(groupID);
			packet != _state.groupPacketIDs.end()) {
			const auto packetID = packet->second;
			_state.groupPacketIDs.erase(packet);
			if (auto members = _state.packetLiveMemberCounts.find(packetID);
				members != _state.packetLiveMemberCounts.end() && members->second != 0) {
				if (--members->second == 0) {
					_state.packetLiveMemberCounts.erase(members);
					if (auto credits = _state.packetPreparationCredits.find(packetID);
						credits != _state.packetPreparationCredits.end()) {
						_state.activePreparationCredits -= (std::min)(
							_state.activePreparationCredits, credits->second);
						_state.packetPreparationCredits.erase(credits);
					}
					_state.packetArtifactVersions.erase(packetID);
					if (auto* requests = _shared->hasSceneIngestionServices
						? _shared->sceneIngestionServices.execution.stateRequests : nullptr) {
						requests->Cancel({ br::render::ArtifactKind::StaticGroup, packetID, 0 });
					}
				}
			}
		}
		_state.pendingGroupLastTransition.erase(groupID);
		auto pendingIt = _state.pendingGroups.find(groupID);
		if (pendingIt == _state.pendingGroups.end()) {
			return false;
		}
		// Final record destruction releases recipe owners, strings, override
		// arrays, and reservation state. Keep it off the serialized coordinator
		// when a publication acknowledgement retires a large batch.
		auto retiredRecord = pendingIt->second;
		_state.stats.pendingPlacements -= (std::min)(
			_state.stats.pendingPlacements,
			retiredRecord->descriptor.placementCount);
		retiredRecord->stage.store(terminalStage,
			std::memory_order_release);
		_lifecycle->Erase(groupID, retiredRecord.get());
		_state.pendingGroups.erase(pendingIt);
		UncountPendingGroup(*retiredRecord);
		if (!_state.graphOwnedGroupPlacementCounts.contains(groupID)) {
			_state.capacityHintDrawRecordsByGroup.erase(groupID);
		}
		if (deferredReleases) deferredReleases->push_back(std::move(retiredRecord));
		return true;
	}

	void StaticImportCoordinator::RefreshGraphCapacityHint()
	{
		if (!_shared->hasSceneIngestionServices) return;
		auto* objectManager = _shared->sceneIngestionServices.objects;
		if (!objectManager) return;

		// Object-buffer capacity is a high-water request. Reconstructing it from
		// every live group after each small group-change batch makes discovery
		// quadratic in total group count. Groups contribute once when discovered;
		// removals intentionally do not force an eager buffer shrink.
		objectManager->RequestStaticImportGraphCapacityHint(
			_state.capacityHintTransformRows, _state.capacityHintDrawRecords);
	}

	bool StaticImportCoordinator::QueueGroupIfRunnable(std::uint64_t groupID)
	{
		if (_state.readyGroups.contains(groupID)) {
			_state.pendingGroupLastTransition[groupID] = "queue_rejected_ready";
			return false;
		}
		auto pendingIt = _state.pendingGroups.find(groupID);
		if (pendingIt == _state.pendingGroups.end()) {
			return false;
		}
		if (!pendingIt->second ||
			!IsGroupLive(*pendingIt->second)) {
			_state.pendingGroupLastTransition[groupID] = "queue_rejected_not_live";
			return false;
		}
		if (!_state.pendingQueued.insert(groupID).second) {
			_state.pendingGroupLastTransition[groupID] = "queue_rejected_marker_exists";
			return false;
		}
		_state.pendingGroupQueue.push_back(groupID);
		pendingIt->second->stage.store(StaticGroupLifecycleStage::Runnable,
			std::memory_order_release);
		_state.pendingGroupLastTransition[groupID] = "coordinator_queue";
		return true;
	}

	bool StaticImportCoordinator::SubmitDependencyRequest(StaticImportDependencyRequest request)
	{
		const auto key = request.key;
		if (_state.pendingDependencyRequests.contains(key) || _state.delayedDependencyRequests.contains(key)) {
			return false;
		}
		// The caller has registered its waiter, and only a tracked request wakes a waiter. Another thread can settle the dependency
		// after the caller found it pending, and a worker queue can be full: PumpDueDependencyRequests then settles or resubmits it.
		const auto trackForPump = [&](std::chrono::steady_clock::duration delay) {
			_state.delayedDependencyRequests.insert_or_assign(key, DelayedStaticImportDependencyRequest{
				.request = std::move(request),
				.dueAt = std::chrono::steady_clock::now() + delay
			});
			return false;
		};
		constexpr auto retryDelay = std::chrono::milliseconds(25);
		if (IsDependencyResolved(request) || IsDependencyFailed(request)) {
			return trackForPump({});
		}

		switch (key.kind) {
		case StaticImportDependencyKind::Template:
			if (!EnqueueRequest(std::move(request.templateRequest))) {
				return false;
			}
			break;
		case StaticImportDependencyKind::Asset:
			if (_state.pendingAssetPublishKeys.insert(key.stringKey).second) {
				if (!_drains->PushWorker(_bus->staticImportAssetPublishJobs, request.assetRequest,
						StaticImportWorkSource::AssetPublish)) {
					_state.pendingAssetPublishKeys.erase(key.stringKey);
					return trackForPump(retryDelay);
				}
			}
			break;
		case StaticImportDependencyKind::MaterialVariant:
			if (_state.pendingMaterialVariantKeys.insert(key.stringKey).second) {
				if (!_drains->PushWorker(_bus->staticImportMaterialVariantJobs, request.materialVariantRequest,
						StaticImportWorkSource::MaterialVariant)) {
					_state.pendingMaterialVariantKeys.erase(key.stringKey);
					return trackForPump(retryDelay);
				}
			}
			break;
		case StaticImportDependencyKind::ShaderVariant:
			if (_state.pendingShaderVariantKeys.insert(key.stringKey).second) {
				if (!_drains->PushWorker(_bus->staticImportShaderVariantJobs, request.shaderVariantRequest,
						StaticImportWorkSource::ShaderVariant)) {
					_state.pendingShaderVariantKeys.erase(key.stringKey);
					return trackForPump(retryDelay);
				}
			}
			break;
		case StaticImportDependencyKind::Host:
			if (!request.hostRequest.owner->RequestHostDependency(request.hostRequest.dependency)) {
				return trackForPump(retryDelay);
			}
			break;
		}

		_state.pendingDependencyRequests.emplace(key, std::move(request));
		return true;
	}

	void StaticImportCoordinator::ResolveDependency(const StaticImportDependencyKey& key)
	{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::ResolveDependency");
		_state.pendingDependencyRequests.erase(key);
		_state.delayedDependencyRequests.erase(key);
		std::vector<std::vector<std::uint64_t>> hostWaiters(_state.hostKeyBlocks.size());
		for (std::size_t index = 0; index < _state.hostKeyBlocks.size(); ++index) {
			auto& blocks = _state.hostKeyBlocks[index];
			if (auto waitersIt = blocks.dependencyWaiters.find(key); waitersIt != blocks.dependencyWaiters.end()) {
				hostWaiters[index].reserve(waitersIt->second.size());
				for (const auto hostKey : waitersIt->second) {
					hostWaiters[index].push_back(hostKey);
				}
				blocks.dependencyWaiters.erase(waitersIt);
			}
		}
		std::vector<std::uint64_t> graphWaiters;
		if (auto waitersIt = _state.graphDependencyWaiters.find(key);
			waitersIt != _state.graphDependencyWaiters.end()) {
			graphWaiters.assign(waitersIt->second.begin(), waitersIt->second.end());
			_state.graphDependencyWaiters.erase(waitersIt);
		}
		for (const auto groupID : graphWaiters) {
			auto suspensionIt = _state.groupSuspensions.find(groupID);
			if (suspensionIt == _state.groupSuspensions.end()) continue;
			suspensionIt->second.remaining.erase(key);
			if (!suspensionIt->second.remaining.empty()) continue;
			const auto identity = suspensionIt->second.identity;
			_state.groupSuspensions.erase(suspensionIt);
			if (identity != 0 && _importState->staticGroupSuspensionNotifier) {
				_importState->staticGroupSuspensionNotifier(identity);
			} else {
				(void)QueueGroupIfRunnable(groupID);
			}
		}

		for (std::size_t index = 0; index < _state.hostKeyBlocks.size(); ++index) {
			auto& blocks = _state.hostKeyBlocks[index];
			std::vector<std::uint64_t> unblocked;
			for (const auto hostKey : hostWaiters[index]) {
				auto blockedIt = blocks.blockedKeys.find(hostKey);
				if (blockedIt == blocks.blockedKeys.end()) {
					continue;
				}
				blockedIt->second.erase(key);
				if (!blockedIt->second.empty()) {
					continue;
				}
				blocks.blockedKeys.erase(blockedIt);
				blocks.holds.erase(hostKey); // The extension has it too, for the next job.
				unblocked.push_back(hostKey);
			}
			_extensions[index]->OnHostKeysUnblocked(unblocked);
		}
	}

	void StaticImportCoordinator::FailDependency(const StaticImportDependencyKey& key)
	{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::FailDependency");
		_state.pendingDependencyRequests.erase(key);
		_state.delayedDependencyRequests.erase(key);
		for (std::size_t index = 0; index < _state.hostKeyBlocks.size(); ++index) {
			auto& blocks = _state.hostKeyBlocks[index];
			if (auto waitersIt = blocks.dependencyWaiters.find(key); waitersIt != blocks.dependencyWaiters.end()) {
				const std::vector<std::uint64_t> dropped(waitersIt->second.begin(), waitersIt->second.end());
				blocks.dependencyWaiters.erase(waitersIt);
				for (const auto hostKey : dropped) {
					ClearHostKeyBlock(blocks, hostKey);
					_extensions[index]->OnHostKeyDropped(hostKey);
				}
			}
		}
		std::vector<std::uint64_t> graphWaiters;
		if (auto waitersIt = _state.graphDependencyWaiters.find(key);
			waitersIt != _state.graphDependencyWaiters.end()) {
			graphWaiters.assign(waitersIt->second.begin(), waitersIt->second.end());
			_state.graphDependencyWaiters.erase(waitersIt);
		}
		for (const auto groupID : graphWaiters) {
			auto suspensionIt = _state.groupSuspensions.find(groupID);
			if (suspensionIt == _state.groupSuspensions.end()) continue;
			const auto identity = suspensionIt->second.identity;
			for (const auto& remainingKey : suspensionIt->second.remaining) {
				if (remainingKey == key) continue;
				auto otherIt = _state.graphDependencyWaiters.find(remainingKey);
				if (otherIt == _state.graphDependencyWaiters.end()) continue;
				otherIt->second.erase(groupID);
				if (otherIt->second.empty()) _state.graphDependencyWaiters.erase(otherIt);
			}
			_state.groupSuspensions.erase(suspensionIt);
			if (identity != 0 && _importState->staticGroupSuspensionNotifier) {
				_importState->staticGroupSuspensionNotifier(identity);
			} else {
				(void)RemoveGroup(groupID);
			}
		}

	}

	bool StaticImportCoordinator::PumpDueDependencyRequests()
	{
		const auto now = std::chrono::steady_clock::now();
		constexpr std::size_t maxDueRequestsPerTick = 64;
		std::vector<StaticImportDependencyRequest> dueRequests;
		dueRequests.reserve((std::min)(maxDueRequestsPerTick, _state.delayedDependencyRequests.size()));
		for (auto it = _state.delayedDependencyRequests.begin();
			it != _state.delayedDependencyRequests.end() && dueRequests.size() < maxDueRequestsPerTick;) {
			if (it->second.dueAt > now) {
				++it;
				continue;
			}
			dueRequests.push_back(std::move(it->second.request));
			it = _state.delayedDependencyRequests.erase(it);
		}
		if (dueRequests.empty()) {
			return false;
		}

		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::PumpDueDependencyRequests");
		std::size_t submitted = 0;
		for (auto& request : dueRequests) {
			if (!HasHostKeyWaiters(request.key) &&
				!_state.graphDependencyWaiters.contains(request.key)) {
				continue;
			}
			if (IsDependencyResolved(request)) {
				ResolveDependency(request.key);
			} else if (IsDependencyFailed(request)) {
				FailDependency(request.key);
			} else if (SubmitDependencyRequest(std::move(request))) {
				++submitted;
			}
		}
		BT_PLOT("SARP.StaticImportCoordinator.DependencyDelayedPollsSubmitted", static_cast<int64_t>(submitted));
		return true;
	}

	bool StaticImportCoordinator::PromoteNotifiedAssetDependencies()
	{
		const auto generation = _importState->staticImportAssetReadinessGeneration.load(
			std::memory_order_acquire);
		if (generation == _state.observedAssetReadinessGeneration) return false;
		_state.observedAssetReadinessGeneration = generation;
		const auto now = std::chrono::steady_clock::now();
		std::size_t promoted = 0;
		for (auto& [key, delayed] : _state.delayedDependencyRequests) {
			if (key.kind != StaticImportDependencyKind::Asset &&
				key.kind != StaticImportDependencyKind::MaterialVariant) continue;
			if (delayed.dueAt > now) {
				delayed.dueAt = now;
				++promoted;
			}
		}
		BT_PLOT("SARP.StaticImportCoordinator.AssetDependenciesCallbackPromoted",
			static_cast<int64_t>(promoted));
		return promoted != 0;
	}

	bool StaticImportCoordinator::ReconcileOrphanedAssetDependencies()
	{
		std::vector<StaticImportDependencyRequest> orphaned;
		orphaned.reserve(_state.graphDependencyWaiters.size());
		for (const auto& [key, waiters] : _state.graphDependencyWaiters) {
			if (waiters.empty() || key.kind != StaticImportDependencyKind::Asset ||
				_state.pendingDependencyRequests.contains(key) ||
				_state.delayedDependencyRequests.contains(key) ||
				_state.pendingAssetPublishKeys.contains(key.stringKey)) continue;
			orphaned.push_back(MakeStaticImportDependencyRequest(*_assets, StaticAssetPublishRequest{
				.modelPath = key.stringKey
			}));
		}
		if (orphaned.empty()) {
			return false;
		}

		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::ReconcileOrphanedAssets");
		std::size_t resolved = 0;
		std::size_t failed = 0;
		std::size_t resubmitted = 0;
		for (auto& request : orphaned) {
			const auto key = request.key;
			if (IsDependencyResolved(request)) {
				ResolveDependency(key);
				++resolved;
			} else if (IsDependencyFailed(request)) {
				FailDependency(key);
				++failed;
			} else if (SubmitDependencyRequest(std::move(request))) {
				++resubmitted;
			}
		}
		BT_PLOT("SARP.StaticImportCoordinator.OrphanedAssetDependenciesResolved", static_cast<int64_t>(resolved));
		BT_PLOT("SARP.StaticImportCoordinator.OrphanedAssetDependenciesFailed", static_cast<int64_t>(failed));
		BT_PLOT("SARP.StaticImportCoordinator.OrphanedAssetDependenciesResubmitted", static_cast<int64_t>(resubmitted));
		return resolved != 0 || failed != 0 || resubmitted != 0;
	}

	std::optional<std::chrono::steady_clock::time_point> StaticImportCoordinator::NextDependencyPollDue() const
	{
		std::optional<std::chrono::steady_clock::time_point> nextDue;
		for (const auto& [_, delayed] : _state.delayedDependencyRequests) {
			if (!nextDue || delayed.dueAt < *nextDue) {
				nextDue = delayed.dueAt;
			}
		}
		return nextDue;
	}

	std::chrono::milliseconds StaticImportCoordinator::PageCheckpointCadence() const
	{
		constexpr std::size_t kInteractiveCheckpointBacklog = 4096;
		return _state.pendingGroups.size() > kInteractiveCheckpointBacklog ? std::chrono::milliseconds(250) : std::chrono::milliseconds(50);
	}

	bool StaticImportCoordinator::SceneGeometryBehind() const
	{
		const auto* objects = _shared->hasSceneIngestionServices ? _shared->sceneIngestionServices.objects : nullptr;
		return objects && !_state.graphOwnedSceneInFlight &&
			objects->RequiredGeometryCoverage() > _state.graphOwnedLastSceneGeometryCoverage;
	}

	std::optional<std::chrono::steady_clock::time_point> StaticImportCoordinator::NextScenePublicationDue() const
	{
		using TimePoint = std::chrono::steady_clock::time_point;
		std::optional<TimePoint> nextDue;
		if (!_shared->hasSceneIngestionServices || !_shared->sceneIngestionServices.execution.stateRequests) return nextDue;
		const auto consider = [&nextDue](TimePoint due) {
			if (!nextDue || due < *nextDue) nextDue = due;
		};
		if (!_state.graphOwnedDirtyPages.empty() && _state.graphOwnedDirtySince != TimePoint{}) {
			consider(_state.graphOwnedDirtySince + PageCheckpointCadence());
		}
		if (SceneGeometryBehind()) consider(_state.graphOwnedGeometryRetryAt);
		// A publication that stalled gives no event, so its report needs a wake of its own.
		if (_state.graphOwnedSceneInFlight || _state.graphOwnedBlockedSuccessorSince != TimePoint{} ||
			_state.graphOwnedNoPagesSince != TimePoint{} || _state.graphOwnedUnchangedDirtyCutSince != TimePoint{}) {
			consider(_state.graphOwnedPublicationCheckAt);
		}
		return nextDue;
	}

	void StaticImportCoordinator::RefreshBlockedStats()
	{
		std::uint64_t blockedAssets = 0;
		std::uint64_t blockedVariants = 0;
		std::uint64_t blockedTemplates = 0;
		std::uint64_t blockedShaderVariants = 0;
		for (const auto& [_, suspension] : _state.groupSuspensions) {
			bool hasAsset = false;
			bool hasVariant = false;
			bool hasTemplate = false;
			bool hasShaderVariant = false;
			for (const auto& dependency : suspension.remaining) {
				hasAsset = hasAsset || dependency.kind == StaticImportDependencyKind::Asset;
				hasVariant = hasVariant || dependency.kind == StaticImportDependencyKind::MaterialVariant;
				hasTemplate = hasTemplate || dependency.kind == StaticImportDependencyKind::Template;
				hasShaderVariant = hasShaderVariant || dependency.kind == StaticImportDependencyKind::ShaderVariant;
				hasAsset = hasAsset || dependency.kind == StaticImportDependencyKind::Host;
			}
			blockedAssets += hasAsset ? 1 : 0;
			blockedVariants += hasVariant ? 1 : 0;
			blockedTemplates += hasTemplate ? 1 : 0;
			blockedShaderVariants += hasShaderVariant ? 1 : 0;
		}
		const auto blockedHostKeys = BlockedHostKeyCount();
		blockedAssets += blockedHostKeys;
		_state.stats.groupsWaitingAssets = blockedAssets;
		_state.stats.groupsWaitingVariants = blockedVariants;
		_state.stats.groupsWaitingTemplates = blockedTemplates;
		_state.stats.groupsWaitingShaderVariants = blockedShaderVariants;
		BT_PLOT("SARP.StaticImportCoordinator.BlockedAssetGroups", static_cast<int64_t>(blockedAssets));
		BT_PLOT("SARP.StaticImportCoordinator.BlockedVariantGroups", static_cast<int64_t>(blockedVariants));
		BT_PLOT("SARP.StaticImportCoordinator.BlockedTemplateGroups", static_cast<int64_t>(blockedTemplates));
		BT_PLOT("SARP.StaticImportCoordinator.BlockedShaderVariantGroups", static_cast<int64_t>(blockedShaderVariants));
		BT_PLOT("SARP.StaticImportCoordinator.GraphDependencyWaiterKeys", static_cast<int64_t>(_state.graphDependencyWaiters.size()));
		std::size_t hostDependencyWaiterKeys = 0;
		for (const auto& blocks : _state.hostKeyBlocks) {
			hostDependencyWaiterKeys += blocks.dependencyWaiters.size();
		}
		BT_PLOT("SARP.StaticImportCoordinator.HostDependencyWaiterKeys", static_cast<int64_t>(hostDependencyWaiterKeys));
		BT_PLOT("SARP.StaticImportCoordinator.BlockedHostKeys", static_cast<int64_t>(blockedHostKeys));
		BT_PLOT("SARP.StaticImportCoordinator.PendingDependencyRequests", static_cast<int64_t>(_state.pendingDependencyRequests.size()));
		BT_PLOT("SARP.StaticImportCoordinator.DelayedDependencyRequests", static_cast<int64_t>(_state.delayedDependencyRequests.size()));
	}

	void StaticImportCoordinator::PublishStats(bool force)
	{
		const auto now = std::chrono::steady_clock::now();
		if (!force && _state.lastStatsPublish != std::chrono::steady_clock::time_point{} &&
			now - _state.lastStatsPublish < std::chrono::milliseconds(250)) return;
		_state.lastStatsPublish = now;
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::PublishStats");
		RefreshBlockedStats();
		// Not on `force`: stats are forced on every drain once no group is pending,
		// and blocked host keys can outlive the load, so forcing this dump wrote
		// thousands of lines a second for the rest of the run.
		if (_importState->benchmarkDiagnosticsEnabled && BlockedHostKeyCount() != 0 &&
			(_state.lastBlockedHostKeyDiagnostic == std::chrono::steady_clock::time_point{} ||
			 now - _state.lastBlockedHostKeyDiagnostic >= std::chrono::seconds(10))) {
			_state.lastBlockedHostKeyDiagnostic = now;
			std::size_t emitted = 0;
			for (std::size_t index = 0; index < _state.hostKeyBlocks.size() && emitted < 32; ++index) {
				const auto& blocks = _state.hostKeyBlocks[index];
				for (const auto& [hostKey, dependencies] : blocks.blockedKeys) {
					for (const auto& dependency : dependencies) {
						spdlog::info(
							"SARP blocked host key dependency: extension={} host_key=0x{:016X} kind={} key='{}' pending={} delayed={} waiter_keys={}",
							index, hostKey,
							static_cast<unsigned>(dependency.kind), dependency.stringKey,
							_state.pendingDependencyRequests.contains(dependency),
							_state.delayedDependencyRequests.contains(dependency),
							blocks.dependencyWaiters.contains(dependency)
								? blocks.dependencyWaiters.at(dependency).size() : 0u);
						if (++emitted >= 32) break;
					}
					if (emitted >= 32) break;
				}
			}
		}
		auto stats = _state.stats;
		stats.pendingGroups = _state.pendingGroups.size();
		stats.readyGroupsTracked = _state.readyGroups.size();
		stats.readyGroupsQueued = _bus->staticImportGroupAssemblyJobs.Size() +
			_bus->staticImportCompletedOutput.Size();
		BT_PLOT("SARP.StaticImportCoordinator.PendingGroupRecords",
			static_cast<int64_t>(stats.pendingGroups));
		BT_PLOT("SARP.StaticImportCoordinator.ReadyGroupsTracked",
			static_cast<int64_t>(stats.readyGroupsTracked));
		BT_PLOT("SARP.StaticImportCoordinator.PreparedUnpublishedBytes",
			static_cast<int64_t>(_state.preparedUnpublishedBytes));
		BT_PLOT("SARP.StaticImportCoordinator.MaterializedUnpublishedBytes",
			static_cast<int64_t>(_state.materializedUnpublishedBytes));
		const auto capacity = _capacity->GetSnapshot();
		BT_PLOT("SARP.StaticImportCapacity.PreparedBytes",
			static_cast<int64_t>(capacity.reserved.preparedBytes));
		BT_PLOT("SARP.StaticImportCapacity.DrawRecords",
			static_cast<int64_t>(capacity.reserved.drawRecords));
		BT_PLOT("SARP.StaticImportCapacity.ActiveIndices",
			static_cast<int64_t>(capacity.reserved.activeIndices));
		BT_PLOT("SARP.StaticImportCapacity.UploadBytes",
			static_cast<int64_t>(capacity.reserved.uploadBytes));
		if (_importState->benchmarkDiagnosticsEnabled && !_state.pendingGroups.empty() &&
			_state.workerInFlightGroups.empty() && _state.readyGroups.empty() &&
			(force || _state.lastPendingGroupDiagnostic == std::chrono::steady_clock::time_point{} ||
			 now - _state.lastPendingGroupDiagnostic >= std::chrono::seconds(10))) {
			_state.lastPendingGroupDiagnostic = now;
			spdlog::info(
				"SARP pending static admission: groups={} queued={} markers={} credits={}/{} "
				"prepared={} materialized={} broker(prepared={}/{} draw={}/{} active={}/{} upload={}/{})",
				_state.pendingGroups.size(), _state.pendingGroupQueue.size(), _state.pendingQueued.size(),
				_state.activePreparationCredits,
				_settings->preparationCreditLimit,
				_state.preparedUnpublishedBytes, _state.materializedUnpublishedBytes,
				capacity.reserved.preparedBytes, capacity.limits.preparedBytes,
				capacity.reserved.drawRecords, capacity.limits.drawRecords,
				capacity.reserved.activeIndices, capacity.limits.activeIndices,
				capacity.reserved.uploadBytes, capacity.limits.uploadBytes);
		}
		if (_importState->benchmarkDiagnosticsEnabled && !_state.readyGroups.empty() &&
			_bus->staticImportGroupAssemblyJobs.Empty() && _bus->staticImportCompletedOutput.Empty() &&
			_bus->staticImportTransactionMaterializeJobs.Empty() &&
			_bus->staticImportMaterializedValidationRequests.Empty() &&
			_bus->staticImportMaterializedPublishDecisions.Empty() &&
			_bus->staticImportPublicationJobs.Empty() &&
			!_importState->staticImportPublicationCarryPending.load(std::memory_order_acquire) &&
			_bus->staticImportPublicationResults.Empty() &&
			_bus->staticImportGpuReadyPublicationResults.Empty() &&
			_importState->staticImportGpuPendingPublications.empty() &&
			(force || _state.lastPendingGroupDiagnostic == std::chrono::steady_clock::time_point{} ||
			 now - _state.lastPendingGroupDiagnostic >= std::chrono::seconds(5))) {
			_state.lastPendingGroupDiagnostic = now;
			spdlog::warn(
				"SARP ready-group acknowledgement orphan: ready={} pending={} transaction_events(published={} groups={} accepted={} rejected={})",
				_state.readyGroups.size(), _state.pendingGroups.size(),
				_importState->staticTransactionReadyEventsPublished.load(std::memory_order_relaxed),
				_importState->staticTransactionReadyGroupsPublished.load(std::memory_order_relaxed),
				_importState->staticTransactionReadyEventsAccepted.load(std::memory_order_relaxed),
				_importState->staticTransactionReadyEventsRejected.load(std::memory_order_relaxed));
			std::size_t emitted = 0;
			for (const auto groupID : _state.readyGroups) {
				const auto ticket = _state.readyGroupTickets.find(groupID);
				spdlog::warn(
					"SARP ready-group orphan sample: group=0x{:016X} ticket={} graph_owned={} versioned={} pending={} packet={}",
					groupID, ticket != _state.readyGroupTickets.end() ? ticket->second : 0,
					_state.graphOwnedActiveGroups.contains(groupID),
					_state.graphOwnedGroupVersions.contains(groupID),
					_state.pendingGroups.contains(groupID),
					_state.groupPacketIDs.contains(groupID));
				if (++emitted == 8) break;
			}
		}
		stats.assetPublishRequestsQueued = _bus->staticImportAssetPublishJobs.Size();
		stats.templateRequestsQueued = _bus->staticImportTemplateRequestOutput.Size();
		stats.materialVariantRequestsQueued = _bus->staticImportMaterialVariantJobs.Size();
		stats.shaderVariantRequestsQueued = _bus->staticImportShaderVariantJobs.Size();
		stats.removalsQueued = _bus->staticImportRemovalOutput.Size();
		stats.retirementRequestsQueued = _bus->staticRetirementOwnershipRequests.Size() +
			_bus->staticRetirementPayloadRequests.Size();
		{
			std::lock_guard lock(_importState->staticRetirementMutex);
			stats.retirementsAwaitingPublication = _importState->staticRetirementsAwaitingPublication.size();
		}
		stats.retirementCompletionsQueued = _bus->staticRetirementCompletions.Size();
		stats.pendingHostKeys = BlockedHostKeyCount();
		for (const auto* extension : _extensions) {
			stats.pendingHostKeys += extension->PendingHostKeyCount();
		}
		stats.pendingGroupDiagnostics.clear();
		// A single failed variant can fan out to hundreds of placement groups at
		// large radii. Keep this diagnostic bounded, but do not suppress it merely
		// because the terminal asset is widely instanced. Past 2048 pending groups,
		// list only suspended groups, at most 64 (only while the load has stopped
		// moving, so a large load pays nothing): a lost dependency can hold
		// thousands of ready groups behind one suspended one.
		const bool listAll = _state.pendingGroups.size() <= 2048;
		std::vector<std::uint64_t> suspendedIDs;
		if (!listAll && _importState->benchmarkDiagnosticsEnabled && _state.workerInFlightGroups.empty()) {
			for (const auto& [groupID, _] : _state.groupSuspensions) {
				if (suspendedIDs.size() >= 64u) break;
				suspendedIDs.push_back(groupID);
			}
		}
		const auto forEachListed = [&](auto&& body) {
			if (listAll) {
				for (const auto& [groupID, record] : _state.pendingGroups) body(groupID, record);
				return;
			}
			for (const auto groupID : suspendedIDs) {
				if (const auto it = _state.pendingGroups.find(groupID); it != _state.pendingGroups.end()) body(groupID, it->second);
			}
		};
		{
			auto dependencyName = [](StaticImportDependencyKind kind) {
				switch (kind) {
				case StaticImportDependencyKind::Template: return "template";
				case StaticImportDependencyKind::Asset: return "asset";
				case StaticImportDependencyKind::MaterialVariant: return "material_variant";
				case StaticImportDependencyKind::ShaderVariant: return "shader_variant";
				case StaticImportDependencyKind::Host: return "host";
				}
				return "unknown";
			};
			forEachListed([&](std::uint64_t groupID, const auto& record) {
				if (!record) return;
				const auto& group = record->descriptor;
				std::string stage = "unqueued";
				if (_state.readyGroups.contains(groupID)) stage = "ready_tracked";
				else if (_state.groupSuspensions.contains(groupID)) stage = "graph_suspended";
				else if (std::find(_state.pendingGroupQueue.begin(), _state.pendingGroupQueue.end(), groupID) != _state.pendingGroupQueue.end()) stage = "coordinator_queue";
				else if (_state.workerInFlightGroups.contains(groupID)) stage = "worker_in_flight";
				else if (_state.pendingQueued.contains(groupID)) stage = "coordinator_queue_marker";
				std::string dependencies;
				if (const auto suspended = _state.groupSuspensions.find(groupID); suspended != _state.groupSuspensions.end()) {
					for (const auto& dependency : suspended->second.remaining) {
						if (!dependencies.empty()) dependencies += ',';
						dependencies += fmt::format("{}:{}:{:X}:{:X}:{:X}", dependencyName(dependency.kind),
							dependency.stringKey, dependency.numericKey, dependency.numericKey2, dependency.numericKey3);
					}
				}
				const auto transition = _state.pendingGroupLastTransition.find(groupID);
				std::size_t pendingDependencyCount = 0;
				std::size_t delayedDependencyCount = 0;
				std::size_t variantJobsPending = 0;
				if (const auto suspended = _state.groupSuspensions.find(groupID); suspended != _state.groupSuspensions.end()) {
					for (const auto& dependency : suspended->second.remaining) {
						pendingDependencyCount += _state.pendingDependencyRequests.contains(dependency) ? 1u : 0u;
						delayedDependencyCount += _state.delayedDependencyRequests.contains(dependency) ? 1u : 0u;
						variantJobsPending += dependency.kind == StaticImportDependencyKind::MaterialVariant &&
							_state.pendingMaterialVariantKeys.contains(dependency.stringKey) ? 1u : 0u;
					}
				}
				stats.pendingGroupDiagnostics.push_back(fmt::format(
					"group=0x{:016X} stage={} last_transition={} placements={} model='{}' batch=0x{:016X} residency={} residency_generation={} live={} host_liveness_generation={} dependencies=[{}] pending_dependency_requests={} delayed_dependency_requests={} variant_jobs_pending={} variant_jobs_queued={} variant_results_queued={} worker_drains_active={} group_jobs={} group_results={} asset_jobs={} asset_results={}",
					groupID, stage, transition == _state.pendingGroupLastTransition.end() ? "none" : transition->second,
					group.placementCount, group.ModelPath(), group.batchKey,
					static_cast<unsigned>(group.residencyClass), group.residencyGeneration,
					IsGroupLive(*record), _state.hostLivenessGeneration,
					dependencies, pendingDependencyCount, delayedDependencyCount, variantJobsPending,
					_bus->staticImportMaterialVariantJobs.Size(), _bus->staticImportMaterialVariantResults.Size(),
					_importState->staticImportWorkerDrainsActive.load(std::memory_order_acquire),
					0, _shared->graphCompletions->StaticGroupCount(),
					_bus->staticImportAssetPublishJobs.Size(), _bus->staticImportAssetPublishResults.Size()));
			});
		}
		{
			std::lock_guard lock(_importState->staticImportServiceStatsMutex);
			_importState->staticImportServicePublishedStats = stats;
		}
		BT_PLOT("SARP.StaticImportCoordinator.PendingGroups", static_cast<int64_t>(stats.pendingGroups));
		BT_PLOT("SARP.StaticImportLifecycle.Shards",
			static_cast<int64_t>(_lifecycle->ShardCount()));
		BT_PLOT("SARP.StaticImportCoordinator.PendingPlacements", static_cast<int64_t>(stats.pendingPlacements));
		BT_PLOT("SARP.StaticImportCoordinator.ReadyQueueDepth", static_cast<int64_t>(stats.readyGroupsQueued));
		BT_PLOT("SARP.StaticImportCoordinator.RemovalQueueDepth", static_cast<int64_t>(stats.removalsQueued));
		BT_PLOT("SARP.StaticImportCoordinator.TemplateQueueDepth", static_cast<int64_t>(stats.templateRequestsQueued));
		BT_PLOT("SARP.StaticImportCoordinator.ShaderVariantQueueDepth", static_cast<int64_t>(stats.shaderVariantRequestsQueued));
		const auto wakeStats = _pump->GetStats();
		BT_PLOT("SARP.StaticImportCoordinator.WakeRequestedEpoch",
			static_cast<int64_t>(wakeStats.requestedEpoch));
		BT_PLOT("SARP.StaticImportCoordinator.WakeDrainedEpoch",
			static_cast<int64_t>(wakeStats.drainedEpoch));
		BT_PLOT("SARP.StaticImportCoordinator.WakeRequests",
			static_cast<int64_t>(wakeStats.notifications));
		BT_PLOT("SARP.StaticImportCoordinator.WakeCoalesced",
			static_cast<int64_t>(wakeStats.coalescedNotifications));
		BT_PLOT("SARP.StaticImportCoordinator.WakeDrainPasses",
			static_cast<int64_t>(wakeStats.drainPasses));
		BT_PLOT("SARP.StaticImportCoordinator.WakeExitRaceRetries",
			static_cast<int64_t>(wakeStats.handoffRetries));
		BT_PLOT("SARP.StaticImportCoordinator.WakeTimerRequests",
			static_cast<int64_t>(wakeStats.delayedRequests));
		BT_PLOT("SARP.StaticImportCoordinator.WakeTimerCoalesced",
			static_cast<int64_t>(wakeStats.delayedCoalesced));
		BT_PLOT("SARP.StaticImportCoordinator.WakeTimerFired",
			static_cast<int64_t>(wakeStats.delayedFired));
		BT_PLOT("SARP.StaticImportCoordinator.WakeTimerStale",
			static_cast<int64_t>(wakeStats.staleDelayed));
		BT_PLOT("SARP.StaticImportCoordinator.WakeRejected",
			static_cast<int64_t>(wakeStats.rejected));
		BT_PLOT("SARP.StaticImportCoordinator.WakeRunnerActive",
			wakeStats.runnerActive ? int64_t{ 1 } : int64_t{ 0 });
		BT_PLOT("SARP.StaticImportCoordinator.WakeTimerArmed",
			wakeStats.delayedArmed ? int64_t{ 1 } : int64_t{ 0 });
		static constexpr std::array<std::string_view, StaticImportWorkScheduler::SourceCount> sourceNames{
			"Publication", "TemplatePublication", "RetirementApply", "RetirementCommit",
			"MaterializedDecisionCleanup",
			"GroupArtifactRelease", "GroupAssembly", "TransactionMaterialize",
			"AssetPublish", "MaterialVariant", "ShaderVariant", "HostDependency",
			"HostPrepare", "RecipeCompile", "SpeculativeAssetPublish"
		};
		for (std::size_t sourceIndex = 0; sourceIndex < sourceNames.size(); ++sourceIndex) {
			const auto snapshot = _shared->staticImportWorkScheduler.Snapshot(
				static_cast<StaticImportWorkSource>(sourceIndex));
			const auto pending = snapshot.published > snapshot.claimed
				? snapshot.published - snapshot.claimed : 0;
			basic_telemetry::SetGauge(fmt::format("SARP.StaticImport.Scheduler.{}.Pending",
				sourceNames[sourceIndex]), static_cast<std::int64_t>(pending));
			basic_telemetry::SetGauge(fmt::format("SARP.StaticImport.Scheduler.{}.Productive",
				sourceNames[sourceIndex]), static_cast<std::int64_t>(snapshot.productive));
			basic_telemetry::SetGauge(fmt::format("SARP.StaticImport.Scheduler.{}.StaleClaims",
				sourceNames[sourceIndex]), static_cast<std::int64_t>(snapshot.staleClaims));
			basic_telemetry::SetGauge(fmt::format("SARP.StaticImport.Scheduler.{}.MaxLatencyUs",
				sourceNames[sourceIndex]), static_cast<std::int64_t>(snapshot.maxSchedulingLatencyUs));
		}
	}

	bool StaticImportCoordinator::DrainTemplateRefs()
	{
		std::vector<StaticTemplateRefsPublished> publishedPackets;
		// Template snapshots are immutable while worker jobs retain them. Each drain
		// can therefore require copying the complete, steadily growing ref map.
		// Coalesce a larger queue backlog into one snapshot publication so bursts do
		// not repeatedly copy almost-identical maps on consecutive coordinator ticks.
		_bus->staticImportTemplateRefsPublished.Drain(publishedPackets, 512);
		if (publishedPackets.empty()) {
			return false;
		}

		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::DrainTemplateRefs");
		BT_PLOT("SARP.StaticImportCoordinator.TemplateRefPackets", static_cast<int64_t>(publishedPackets.size()));
		const auto templateRefOwners = _state.templateRefs ? _state.templateRefs.use_count() : 0;
		BT_PLOT("SARP.StaticImportCoordinator.TemplateRefOwners", static_cast<int64_t>(templateRefOwners));
		BT_PLOT("SARP.StaticImportCoordinator.TemplateRefCount",
			static_cast<int64_t>(_state.templateRefs ? _state.templateRefs->size() : 0));
		const bool updateTemplateRefsInPlace = _state.templateRefs && templateRefOwners <= 2;
		std::shared_ptr<StaticTemplateRefMap> nextRefs;
		{
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::PrepareTemplateRefSnapshot");
			nextRefs = updateTemplateRefsInPlace
				? _state.templateRefs
				: CopyTemplateRefs();
		}
		std::vector<StaticImportDependencyKey> resolvedKeys;
		std::vector<StaticImportDependencyKey> failedKeys;
		for (auto& packet : publishedPackets) {
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::Packet");
			{
				BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::MergeTemplateRefs");
				for (auto& [key, ref] : packet.refs) {
					// Each template arrives twice; it may be let go in between, and requested again.
					if (ref->root && ref->root->IsLetGo()) continue;
					const StaticImportDependencyKey dependency{
						.kind = StaticImportDependencyKind::Template,
						.numericKey = key.meshID,
						.numericKey2 = key.materialID,
						.numericKey3 = key.rasterFlags
					};
					if (ref->root && _state.templatesByRoot.try_emplace(ref->root.get(), key, ref).second) {
						_unusedTemplates.Note(ref->root, std::chrono::steady_clock::now());
						for (auto& blocks : _state.hostKeyBlocks) {
							const auto waiters = blocks.dependencyWaiters.find(dependency);
							if (waiters == blocks.dependencyWaiters.end()) continue;
							for (const auto hostKey : waiters->second) {
								if (const auto hold = blocks.holds.find(hostKey); hold != blocks.holds.end())
									hold->second->Add(br::render::RootHandle::Acquire(ref->root));
							}
						}
						if (const auto waiters = _state.graphDependencyWaiters.find(dependency); waiters != _state.graphDependencyWaiters.end()) {
							for (const auto waiter : waiters->second) {
								const auto variant = _state.variantStates.find(waiter);
								if (variant != _state.variantStates.end() && variant->second.hold)
									variant->second.hold->Add(br::render::RootHandle::Acquire(ref->root));
							}
						}
					}
					nextRefs->insert_or_assign(key, std::move(ref));
					_state.pendingTemplateKeys.erase(key);
					_state.failedTemplateKeys.erase(key);
					_state.templateArtifactAwaiters.erase(key);
					resolvedKeys.push_back(dependency);
				}
			}
			{
				BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::CollectFailedTemplateRefs");
				for (const auto key : packet.failedKeys) {
					_state.pendingTemplateKeys.erase(key);
					_state.failedTemplateKeys.insert(key);
					_state.templateArtifactAwaiters.erase(key);
					failedKeys.push_back(StaticImportDependencyKey{
						.kind = StaticImportDependencyKind::Template,
						.numericKey = key.meshID,
						.numericKey2 = key.materialID,
						.numericKey3 = key.rasterFlags
					});
				}
			}
		}
		{
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::UpdateTemplateRefs");
			if (!updateTemplateRefsInPlace) {
				_state.templateRefs = std::move(nextRefs);
				_state.templateSnapshot = _state.templateRefs;
			}
		std::atomic_store_explicit(
				std::addressof(_importState->staticTemplateGraphSnapshot),
				_state.templateSnapshot,
				std::memory_order_release);
		std::atomic_store_explicit(
			std::addressof(_importState->staticTemplateGraphFailedSnapshot),
			std::make_shared<const StaticTemplateFailureSet>(_state.failedTemplateKeys),
			std::memory_order_release);
		}
		BT_PLOT("SARP.StaticImportCoordinator.TemplateRefsUpdatedInPlace", updateTemplateRefsInPlace ? int64_t{ 1 } : int64_t{ 0 });
		{
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::ResolveTemplateDependencies");
			for (const auto& key : resolvedKeys) {
				ResolveDependency(key);
			}
		}
		{
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::FailTemplateDependencies");
			for (const auto& key : failedKeys) {
				FailDependency(key);
			}
		}
		BT_PLOT("SARP.StaticImportCoordinator.TemplateRefsResolved", static_cast<int64_t>(resolvedKeys.size()));
		BT_PLOT("SARP.StaticImportCoordinator.TemplateRefsFailed", static_cast<int64_t>(failedKeys.size()));
		return true;
	}

	bool StaticImportCoordinator::SubmitDirtyStaticScenePages(br::render::RendererStateRequestService& requests)
	{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::SubmitDirtyStaticScenePages");
		if (_state.graphOwnedDirtyPages.empty()) return false;
		// Page successors are independent of scene-root publication. Each page has
		// at most one desired build; mutations arriving while it builds remain in
		// the pending delta and are coalesced into the following successor.
		std::vector<std::uint32_t> dirtyPages(_state.graphOwnedDirtyPages.begin(),
			_state.graphOwnedDirtyPages.end());
		std::ranges::sort(dirtyPages);
		bool submittedAny = false;
		for (const auto pageIndex : dirtyPages) {
			auto& owners = _state.graphOwnedPageOwners[pageIndex];
			auto& desired = _state.graphOwnedDesiredPages[pageIndex];
			auto& ready = _state.graphOwnedReadyPages[pageIndex];
			auto& awaiter = _state.graphOwnedPageAwaiters[pageIndex];
			if (desired && ready.Version() != desired.version) {
				BT_PLOT("SARP.StaticImportCoordinator.PageDeltaCoalesced", int64_t{ 1 });
				continue;
			}

			auto input = std::make_shared<br::render::StaticScenePageBuildInput>();
			input->pageIndex = pageIndex;
			if (desired && ready.Version() == desired.version) {
				input->basePage = desired.version;
				input->basePagePayload = ready.payload.Get<br::render::PublishedStaticScenePage>();
				if (!input->basePagePayload) continue;
			}
			auto& pendingOwners = _state.graphOwnedPendingPageOwners[pageIndex];
			auto& pendingRemovals = _state.graphOwnedPendingPageRemovals[pageIndex];
			if (pendingOwners.empty() && pendingRemovals.empty()) {
				_state.graphOwnedDirtyPages.erase(pageIndex);
				continue;
			}
			input->groupOwners.reserve(pendingOwners.size());
			input->removedGroupIDs.reserve(pendingRemovals.size());
			std::unordered_map<br::render::ArtifactKey, br::render::ArtifactVersionID,
				br::render::ArtifactKey::Hasher> uniqueVersions;
			std::uint64_t fingerprint = (static_cast<std::uint64_t>(pageIndex) + 1u) ^
				(input->basePage.revision + (input->basePage.generation << 1u));
			for (const auto& [groupID, version] : pendingOwners) {
				input->groupOwners.push_back({ groupID, version });
				uniqueVersions.insert_or_assign(version.address, version);
				fingerprint ^= br::render::StaticSceneGroupDigest(groupID);
				fingerprint ^= version.revision + (version.generation << 1u) +
					0x9e3779b97f4a7c15ull;
			}
			for (const auto groupID : pendingRemovals) {
				input->removedGroupIDs.push_back(groupID);
				fingerprint ^= br::render::StaticSceneGroupDigest(groupID) ^ 0xd6e8feb86659fd93ull;
			}
			input->sourceFingerprint = fingerprint;
			std::vector<br::render::ArtifactRequirement> requirements;
			requirements.reserve(uniqueVersions.size());
			for (const auto& [_, version] : uniqueVersions) {
				requirements.push_back(br::render::Exact(
					version, br::render::ArtifactReadiness::UploadSubmitted));
			}
			const auto result = requests.SubmitLatest({
				{ br::render::ArtifactKind::StaticScenePage,
					static_cast<std::uint64_t>(pageIndex) + 1u, 0 },
				++_state.graphOwnedPageRevisions[pageIndex], std::move(requirements),
				br::render::ArtifactPayload::Make<br::render::StaticScenePageBuildInput>(
					std::move(input)), fingerprint == 0 ? 1u : fingerprint });
			if (!result) continue;
			BT_PLOT("SARP.StaticImportCoordinator.PageDeltaOwners",
				static_cast<int64_t>(pendingOwners.size()));
			BT_PLOT("SARP.StaticImportCoordinator.PageDeltaRemovals",
				static_cast<int64_t>(pendingRemovals.size()));
			BT_PLOT("SARP.StaticImportCoordinator.PageRebuildOwners",
				static_cast<int64_t>(owners.size()));
			desired = result.Handle();
			ready = {};
			awaiter = requests.AwaitExact(result.Handle(), br::render::ArtifactReadiness::CpuReady,
				TaskLane::Streaming, TaskDomain::StaticImportControl,
				StaticImportGraphGate::Guard(_importState->graphGate, [this, pageIndex](const br::render::ArtifactSnapshot& snapshot) {
					(void)_drains->PushBlocking(_bus->staticScenePageReadyEvents,
						StaticScenePageReady{ pageIndex, snapshot });
					_drains->ScheduleCoordinatorDrain();
				}),
				StaticImportGraphGate::Guard(_importState->graphGate, [this, pageIndex](const br::render::ArtifactTermination& termination) {
					// The drain loop re-dirties the page; it owns _state, this
					// continuation does not.
					(void)_drains->PushBlocking(_bus->staticScenePageReadyEvents,
						StaticScenePageReady{ pageIndex,
							{ termination.version.address, termination.version.revision,
								termination.version.generation, termination.readiness } });
					_drains->ScheduleCoordinatorDrain();
				}));
			_state.graphOwnedDirtyPages.erase(pageIndex);
			pendingOwners.clear();
			pendingRemovals.clear();
			submittedAny = true;
		}
		return submittedAny;
	}

	bool StaticImportCoordinator::TrySubmitReadyStaticScene(br::render::RendererStateRequestService& requests)
	{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::TrySubmitReadyStaticScene");
		if (_state.graphOwnedSceneInFlight) {
			const auto snapshot = requests.Snapshot(_state.graphOwnedSceneInFlight.version);
			basic_telemetry::SetGauge("SARP.StaticPublication.SceneInFlightReadiness",
				static_cast<std::int64_t>(snapshot.readiness));
			// Every cut is in flight for some frames: it waits for its geometry upload and for a frame to publish it.
			const auto now = std::chrono::steady_clock::now();
			const auto inFlightFor = now - _state.graphOwnedSceneInFlightSince;
			const bool readyToPublish = snapshot.readiness == br::render::ArtifactReadiness::GpuReady;
			const auto frame = requests.PublicationFrames();
			if (readyToPublish && !_state.graphOwnedSceneReadyFrame) _state.graphOwnedSceneReadyFrame = frame;
			if (inFlightFor >= std::chrono::seconds(10) &&
				now - _state.graphOwnedLastSceneDiagnostic >= std::chrono::seconds(10)) {
				_state.graphOwnedLastSceneDiagnostic = now;
				const auto diagnostic = requests.Diagnose(
					{ br::render::ArtifactKind::StaticScene, 0, 0 });
				// A ready cut waits only for a frame to publish it, which takes a few frames. None runs while pipelines are built, so
				// it is an error only once many have passed it by.
				constexpr std::uint64_t kFramesToPublish = 60;
				const auto framesReady = readyToPublish ? frame - *_state.graphOwnedSceneReadyFrame : 0;
				spdlog::log(readyToPublish && framesReady < kFramesToPublish ? spdlog::level::warn : spdlog::level::err,
					"Static scene publication remains in flight: elapsedMs={} framesReady={} version={}:{}:{} readiness={} desiredRevision={} artifactRevision={} blockers={} chain='{}' ownedGroups={} desiredPlacements={} dirtyPages={}",
					std::chrono::duration_cast<std::chrono::milliseconds>(inFlightFor).count(), framesReady,
					static_cast<unsigned>(_state.graphOwnedSceneInFlight.version.address.kind),
					_state.graphOwnedSceneInFlight.version.generation,
					_state.graphOwnedSceneInFlight.version.revision,
					static_cast<unsigned>(snapshot.readiness), diagnostic.desiredRevision,
					diagnostic.artifact.revision, diagnostic.blockers.size(),
					diagnostic.blockerChain, _state.graphOwnedGroupVersions.size(),
					_state.graphOwnedDesiredPlacementCount, _state.graphOwnedDirtyPages.size());
			}
			return false;
		}

		auto input = std::make_shared<br::render::StaticSceneBuildInput>();
		input->publishRoot = true;
		input->requireGeometryBufferClosure = true;
		std::vector<br::render::ArtifactRequirement> requirements;
		requirements.reserve(br::render::kStaticScenePageCount + 4u);
		std::uint64_t groupDigest = 0;
		std::uint64_t cutGroupCount = 0;
		std::uint64_t cutPlacementCount = 0;
		std::uint64_t fingerprint = 0;
		std::size_t desiredPageCount = 0;
		std::size_t readyDesiredPageCount = 0;
		std::size_t blockedSuccessorPageCount = 0;
		auto cutPages = std::make_shared<std::array<br::render::ArtifactVersionID,
			br::render::kStaticScenePageCount>>();
		for (std::size_t index = 0; index < br::render::kStaticScenePageCount; ++index) {
			const auto& desired = _state.graphOwnedDesiredPages[index];
			const auto& ready = _state.graphOwnedReadyPages[index];
			desiredPageCount += desired ? 1u : 0u;
			readyDesiredPageCount += desired && ready.Version() == desired.version ? 1u : 0u;
			br::render::ArtifactVersionID selectedVersion;
			std::shared_ptr<const br::render::PublishedStaticScenePage> page;
			if (desired && ready.Version() == desired.version) {
				selectedVersion = desired.version;
				page = ready.payload.Get<br::render::PublishedStaticScenePage>();
			} else if (desired) {
				// A committed scene deliberately owns only its flattened group/resource
				// state; it no longer retains the graph page payload or its base chain.
				// Consequently an in-flight successor cannot be represented by silently
				// omitting this page (nor by looking it up through the committed scene).
				// Wait for the exact desired page and publish the checkpoint atomically.
				// The preceding scene remains installed and continues to own/render all
				// of its regions while this page is prepared.
				++blockedSuccessorPageCount;
			}
			if (!selectedVersion || !page) continue;
			input->pages.push_back({ static_cast<std::uint32_t>(index), selectedVersion });
			(*cutPages)[index] = selectedVersion;
			requirements.push_back(br::render::Exact(
				selectedVersion, br::render::ArtifactReadiness::CpuReady));
			groupDigest ^= page->groupDigest;
			cutGroupCount += page->groupCount;
			cutPlacementCount += page->placementCount;
			fingerprint ^= selectedVersion.revision + (selectedVersion.generation << 1u) +
				(static_cast<std::uint64_t>(index) << 32u) + 0x9e3779b97f4a7c15ull;
		}
		basic_telemetry::SetGauge("SARP.StaticPublication.OwnedGroups",
			static_cast<std::int64_t>(_state.graphOwnedGroupVersions.size()));
		basic_telemetry::SetGauge("SARP.StaticPublication.DirtyPages",
			static_cast<std::int64_t>(_state.graphOwnedDirtyPages.size()));
		basic_telemetry::SetGauge("SARP.StaticPublication.DesiredPages",
			static_cast<std::int64_t>(desiredPageCount));
		basic_telemetry::SetGauge("SARP.StaticPublication.ReadyDesiredPages",
			static_cast<std::int64_t>(readyDesiredPageCount));
		basic_telemetry::SetGauge("SARP.StaticPublication.CutPages",
			static_cast<std::int64_t>(input->pages.size()));
		basic_telemetry::SetGauge("SARP.StaticPublication.BlockedSuccessorPages",
			static_cast<std::int64_t>(blockedSuccessorPageCount));
		if (blockedSuccessorPageCount != 0) {
			// Publishing the other pages would describe a partial directory as a
			// complete scene and retire every group in the omitted pages.
			const auto now = std::chrono::steady_clock::now();
			if (_state.graphOwnedBlockedSuccessorSince == std::chrono::steady_clock::time_point{}) {
				_state.graphOwnedBlockedSuccessorSince = now;
			}
			if (now - _state.graphOwnedBlockedSuccessorSince >= std::chrono::seconds(5) &&
				now - _state.graphOwnedLastSceneDiagnostic >= std::chrono::seconds(10)) {
				_state.graphOwnedLastSceneDiagnostic = now;
				for (std::size_t index = 0; index < br::render::kStaticScenePageCount; ++index) {
					const auto& desired = _state.graphOwnedDesiredPages[index];
					if (!desired || _state.graphOwnedReadyPages[index].Version() == desired.version) continue;
					const auto snapshot = requests.Snapshot(desired.version);
					spdlog::warn(
						"Static scene cut blocked on successor pages: blocked={} desiredPages={} readyDesiredPages={} samplePage={} sampleRevision={} sampleReadiness={} chain='{}'",
						blockedSuccessorPageCount, desiredPageCount, readyDesiredPageCount, index,
						desired.version.revision, static_cast<unsigned>(snapshot.readiness),
						requests.Diagnose(snapshot.key).blockerChain);
					break;
				}
			}
			return false;
		}
		_state.graphOwnedBlockedSuccessorSince = {};
		if (!input->pages.empty() || _state.graphOwnedGroupVersions.empty()) {
			_state.graphOwnedNoPagesSince = {};
		} else {
			// Normal between accepting the first groups and submitting their pages, which the same or a later checkpoint does.
			const auto now = std::chrono::steady_clock::now();
			if (_state.graphOwnedNoPagesSince == std::chrono::steady_clock::time_point{}) {
				_state.graphOwnedNoPagesSince = now;
			}
			const auto withoutPagesFor = now - _state.graphOwnedNoPagesSince;
			if (withoutPagesFor >= std::chrono::seconds(5) &&
				now - _state.graphOwnedLastSceneDiagnostic >= std::chrono::seconds(10)) {
				_state.graphOwnedLastSceneDiagnostic = now;
				std::uint32_t samplePage = UINT32_MAX;
				br::render::ArtifactSnapshot sampleSnapshot;
				for (std::size_t index = 0; index < br::render::kStaticScenePageCount; ++index) {
					if (!_state.graphOwnedDesiredPages[index]) continue;
					samplePage = static_cast<std::uint32_t>(index);
					sampleSnapshot = requests.Snapshot(_state.graphOwnedDesiredPages[index].version);
					break;
				}
				spdlog::error(
					"Static scene cut has owned groups but no selectable pages: elapsedMs={} pendingGroups={} groups={} placements={} dirty={} desiredPages={} readyDesiredPages={} samplePage={} sampleReadiness={} sampleRevision={}:{}:{}",
					std::chrono::duration_cast<std::chrono::milliseconds>(withoutPagesFor).count(), _state.pendingGroups.size(),
					_state.graphOwnedGroupVersions.size(), _state.graphOwnedDesiredPlacementCount,
					_state.graphOwnedDirtyPages.size(), desiredPageCount, readyDesiredPageCount,
					samplePage, static_cast<unsigned>(sampleSnapshot.readiness),
					static_cast<unsigned>(sampleSnapshot.key.kind),
					sampleSnapshot.generation, sampleSnapshot.revision);
			}
			return false;
		}
		input->desiredPlacementCount = cutPlacementCount;
		input->materializedPlacementCount = cutPlacementCount;
		// Seal all geometry-table journal mutations once for this scene cut.
		// Template batches may complete concurrently, but the immutable exact
		// requirement below keeps this root paired with the captured version.
		if (!_shared->sceneIngestionServices.meshes) return false;
		(void)_shared->sceneIngestionServices.meshes->PublishDesiredBufferState();
		std::uint64_t geometryCoverage = 0;
		const auto geometryBuffers =
			_shared->sceneIngestionServices.meshes->DesiredBufferStateRequirement(geometryCoverage);
		if (!geometryBuffers) return false;
		const auto desiredDigest = br::render::StaticScenePlacementDigest(groupDigest,
			input->desiredPlacementCount, cutGroupCount);
		fingerprint ^= desiredDigest;
		// Do not capture other publishable roots here. In particular, the current
		// indirect-workload root observes the previously published Geometry root;
		// making its snapshot a dependency of the successor Geometry root creates
		// an unsatisfiable old-geometry -> indirect -> new-geometry publication
		// cycle. The pages already contain finalized draw/object references. Their
		// managers publish those tables on their own serialized domains, while the
		// exact non-root GeometryBufferState below is the resource closure that must
		// remain atomic with this membership cut.
		requirements.push_back(*geometryBuffers);
		// Static draw records publish only alongside a Geometry root covering the
		// templates they reference (ObjectManager::SetGeometryCoverageSource). A
		// commit normally dirties pages too, but if it left them untouched the
		// records would wait indefinitely, so cut again for geometry alone.
		if (const auto* objects = _shared->sceneIngestionServices.objects;
			objects && objects->RequiredGeometryCoverage() > _state.graphOwnedLastSceneGeometryCoverage &&
			geometryCoverage > _state.graphOwnedLastSceneGeometryCoverage) {
			fingerprint ^= geometryBuffers->minimumRevision * 0x9e3779b97f4a7c15ull + 0x47454f4dull;
		}
		if (fingerprint == _state.graphOwnedLastSceneFingerprint) {
			// Normal when idle; worth reporting only if dirty pages produce no new cut.
			if (_state.graphOwnedDirtyPages.empty()) {
				_state.graphOwnedUnchangedDirtyCutSince = {};
				return false;
			}
			const auto now = std::chrono::steady_clock::now();
			if (_state.graphOwnedUnchangedDirtyCutSince == std::chrono::steady_clock::time_point{}) {
				_state.graphOwnedUnchangedDirtyCutSince = now;
			}
			if (now - _state.graphOwnedUnchangedDirtyCutSince >= std::chrono::seconds(5) &&
				now - _state.graphOwnedLastSceneDiagnostic >= std::chrono::seconds(10)) {
				_state.graphOwnedLastSceneDiagnostic = now;
				spdlog::warn(
					"Static scene cut unchanged with dirty pages: dirty={} desiredPages={} readyDesiredPages={} groups={} lastSceneGroups={} placements={}",
					_state.graphOwnedDirtyPages.size(), desiredPageCount, readyDesiredPageCount,
					cutGroupCount, _state.graphOwnedLastSceneGroupCount, cutPlacementCount);
			}
			return false;
		}
		_state.graphOwnedUnchangedDirtyCutSince = {};
		input->sourceFingerprint = fingerprint;
		const auto result = requests.SubmitLatest({
			{ br::render::ArtifactKind::StaticScene, 0, 0 },
			++_state.graphOwnedSceneRevision, std::move(requirements),
			br::render::ArtifactPayload::Make<br::render::StaticSceneBuildInput>(
				std::move(input)), fingerprint == 0 ? 1u : fingerprint });
		if (!result) return false;
		_state.graphOwnedSceneInFlight = result.Handle();
		_state.graphOwnedSceneInFlightSince = std::chrono::steady_clock::now();
		_state.graphOwnedSceneReadyFrame.reset();
		_state.graphOwnedSceneAwaiter = requests.AwaitExact(result.Handle(),
			br::render::ArtifactReadiness::Published, TaskLane::Streaming,
			TaskDomain::StaticImportControl,
			StaticImportGraphGate::Guard(_importState->graphGate, [this, cutPages](const br::render::ArtifactSnapshot& snapshot) {
				const auto fragment = snapshot.payload.Get<
					br::render::RendererStateFragmentArtifact>();
				const auto scene = fragment
					? fragment->fragment.payload.Get<br::render::PublishedStaticSceneState>()
					: nullptr;
				(void)_drains->PushBlocking(_bus->staticSceneRootPublishedEvents,
					StaticSceneRootPublished{ snapshot.Version(), cutPages, scene });
				_drains->ScheduleCoordinatorDrain();
			}),
			StaticImportGraphGate::Guard(_importState->graphGate, [this](const br::render::ArtifactTermination& termination) {
				// No scene payload will ever arrive for this version. The event
				// carries no pages, which the drain loop reads as "release the
				// in-flight cursor" so a later cut can be submitted at all.
				(void)_drains->PushBlocking(_bus->staticSceneRootPublishedEvents,
					StaticSceneRootPublished{ termination.version, nullptr, nullptr });
				_drains->ScheduleCoordinatorDrain();
			}));
		_state.graphOwnedLastSceneFingerprint = fingerprint;
		_state.graphOwnedLastSceneGroupCount = cutGroupCount;
		_state.graphOwnedLastSceneGeometryCoverage = geometryCoverage;
		return true;
	}

	bool StaticImportCoordinator::DrainGeometryCoverage()
	{
		// Dynamic renderables (Scene::ActivateRenderable) add mesh and CLod rows to the
		// geometry journals, and their draw records require a Geometry root covering
		// them. The StaticScene is the sole Geometry root, so it must be cut again even
		// when static membership has not changed. A cut in flight resubmits from
		// DrainGroupAcks when it publishes.
		if (!_shared->hasSceneIngestionServices || _state.graphOwnedSceneInFlight) return false;
		const auto* objects = _shared->sceneIngestionServices.objects;
		auto* requests = _shared->sceneIngestionServices.execution.stateRequests;
		if (!objects || !requests ||
			objects->RequiredGeometryCoverage() <= _state.graphOwnedLastSceneGeometryCoverage) {
			return false;
		}
		return TrySubmitReadyStaticScene(*requests);
	}

	bool StaticImportCoordinator::DrainGroupAcks()
	{
		std::vector<StaticImportGroupAck> acks;
		std::vector<StaticTransactionReady> readyTransactions;
		std::vector<StaticScenePageReady> readyPages;
		std::vector<StaticSceneRootPublished> publishedScenes;
		// A membership checkpoint is O(active groups), so consume a substantial
		// acknowledgement batch before constructing one. The old 64-item limit
		// repeatedly rebuilt almost-identical whole-scene inputs during loads.
		// Bound each serialized mutation. Level-triggered wakes immediately resume
		// remaining events, while a completion burst can no longer turn a nominal
		// two-millisecond coordinator slice into a multi-second task.
		_bus->staticImportGroupAcks.Drain(acks, 128);
		_bus->staticTransactionReadyEvents.Drain(readyTransactions, 64);
		_bus->staticScenePageReadyEvents.Drain(readyPages, 32);
		_bus->staticSceneRootPublishedEvents.Drain(publishedScenes, 1);
		if (acks.empty() && readyTransactions.empty() && readyPages.empty() && publishedScenes.empty()) {
			// Dirty pages are flushed by the checkpoint below once their cadence passes, and only a drain runs it. When the
			// events stop (the groups still to come wait for a scene cut covering their geometry), nothing else wakes the
			// coordinator: fall through to the checkpoint once its time passed. Drain arms the wake for it.
			const auto due = NextScenePublicationDue();
			if (!due || std::chrono::steady_clock::now() < *due) return false;
		}
		{
			// The checkpoint below retries the cut for geometry alone and looks for a stalled publication, each at its own pace.
			const auto passTime = std::chrono::steady_clock::now();
			if (passTime >= _state.graphOwnedGeometryRetryAt && SceneGeometryBehind()) {
				_state.graphOwnedGeometryRetryAt = passTime + std::chrono::milliseconds(50);
			}
			if (passTime >= _state.graphOwnedPublicationCheckAt) {
				_state.graphOwnedPublicationCheckAt = passTime + std::chrono::seconds(1);
			}
		}
		for (auto& event : publishedScenes) {
			if (!_state.graphOwnedSceneInFlight ||
				event.version != _state.graphOwnedSceneInFlight.version) continue;
			if (!event.pages || !event.scene) {
				// The root terminated (refused, failed or superseded). Releasing
				// the in-flight cursor is mandatory: TrySubmitReadyStaticScene
				// refuses to submit while one is outstanding, so leaving it set
				// would stall every later publication cut permanently.
				_state.graphOwnedSceneInFlight = {};
				_state.graphOwnedSceneAwaiter.Reset();
				_state.graphOwnedLastSceneFingerprint = 0;
				// It covered no geometry either. Without this nothing asks for another cut when the geometry state it needed is
				// built again later.
				_state.graphOwnedLastSceneGeometryCoverage = 0;
				basic_telemetry::AddCounter("SARP.StaticImportCoordinator.SceneRootTerminated");
				continue;
			}
			StaticSceneOwnershipDelta ownershipDelta;
			{
				BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::DiffSceneOwnership");
				const auto oldOwnership = _state.graphOwnedPublishedScene
					? _state.graphOwnedPublishedScene->ownership : nullptr;
				const auto& newOwnership = event.scene->ownership;
				if (newOwnership) {
					const auto* oldGroups = oldOwnership
						? std::addressof(oldOwnership->groups) : nullptr;
					const auto& newGroups = newOwnership->groups;
					std::size_t oldCursor = 0;
					std::size_t newCursor = 0;
					while ((oldGroups && oldCursor < oldGroups->size()) ||
						newCursor < newGroups.size()) {
						const auto oldID = oldGroups && oldCursor < oldGroups->size()
							? (*oldGroups)[oldCursor].groupID
							: (std::numeric_limits<std::uint64_t>::max)();
						const auto newID = newCursor < newGroups.size()
							? newGroups[newCursor].groupID
							: (std::numeric_limits<std::uint64_t>::max)();
						if (oldID <= newID && oldGroups) {
							const auto& oldGroup = (*oldGroups)[oldCursor];
							if (oldID < newID || oldGroup.ownership != newGroups[newCursor].ownership) {
								if (oldGroup.ownership) ownershipDelta.removed.push_back(
									std::static_pointer_cast<const StaticGraphGroupOwnership>(oldGroup.ownership));
							}
							++oldCursor;
						}
						if (newID <= oldID) {
							const auto& newGroup = newGroups[newCursor];
							if (newID < oldID || !oldGroups ||
								(*oldGroups)[oldCursor - 1].ownership != newGroup.ownership) {
								if (newGroup.ownership) ownershipDelta.added.push_back(
									std::static_pointer_cast<const StaticGraphGroupOwnership>(newGroup.ownership));
							}
							++newCursor;
						}
					}
				} else {
				for (std::size_t pageIndex = 0; pageIndex < br::render::kStaticScenePageCount; ++pageIndex) {
				const auto oldPage = _state.graphOwnedPublishedScene
					? _state.graphOwnedPublishedScene->pages[pageIndex] : nullptr;
				const auto& newPage = event.scene->pages[pageIndex];
				if (oldPage == newPage) continue;
				std::vector<br::render::StaticTransactionGroup> oldMaterializedGroups;
				std::vector<br::render::StaticTransactionGroup> newMaterializedGroups;
				bool usedSuccessorDelta = false;
				if (oldPage && newPage) {
					std::map<std::uint64_t, const br::render::StaticTransactionGroup*> newestMutation;
					std::unordered_set<std::uint64_t> seen;
					const auto* layer = newPage.get();
					while (layer && layer != oldPage.get()) {
						for (const auto groupID : layer->removedGroupIDs) {
							if (seen.insert(groupID).second) newestMutation.emplace(groupID, nullptr);
						}
						for (const auto& group : layer->groups) {
							if (seen.insert(group.groupID).second) newestMutation.emplace(group.groupID, std::addressof(group));
						}
						layer = layer->basePage.get();
					}
					usedSuccessorDelta = layer == oldPage.get();
					if (usedSuccessorDelta) {
						for (const auto& [groupID, newGroup] : newestMutation) {
							if (const auto* oldGroup = oldPage->FindGroup(groupID)) oldMaterializedGroups.push_back(*oldGroup);
							if (newGroup) newMaterializedGroups.push_back(*newGroup);
						}
					}
				}
				if (!usedSuccessorDelta) {
					if (oldPage) oldPage->MaterializeGroups(oldMaterializedGroups);
					if (newPage) newPage->MaterializeGroups(newMaterializedGroups);
				}
				const std::vector<br::render::StaticTransactionGroup>* oldGroups =
					oldPage ? std::addressof(oldMaterializedGroups) : nullptr;
				const std::vector<br::render::StaticTransactionGroup>* newGroups =
					newPage ? std::addressof(newMaterializedGroups) : nullptr;
				std::size_t oldCursor = 0;
				std::size_t newCursor = 0;
				const auto oldSize = oldGroups ? oldGroups->size() : 0u;
				const auto newSize = newGroups ? newGroups->size() : 0u;
				while (oldCursor < oldSize || newCursor < newSize) {
					const auto oldID = oldCursor < oldSize
						? (*oldGroups)[oldCursor].groupID : (std::numeric_limits<std::uint64_t>::max)();
					const auto newID = newCursor < newSize
						? (*newGroups)[newCursor].groupID : (std::numeric_limits<std::uint64_t>::max)();
					if (oldID < newID) {
						if ((*oldGroups)[oldCursor].ownership) {
							ownershipDelta.removed.push_back(
								std::static_pointer_cast<const StaticGraphGroupOwnership>((*oldGroups)[oldCursor].ownership));
						}
						++oldCursor;
					} else if (newID < oldID) {
						if ((*newGroups)[newCursor].ownership) {
							ownershipDelta.added.push_back(
								std::static_pointer_cast<const StaticGraphGroupOwnership>((*newGroups)[newCursor].ownership));
						}
						++newCursor;
					} else {
						if ((*oldGroups)[oldCursor].ownership != (*newGroups)[newCursor].ownership) {
							if ((*oldGroups)[oldCursor].ownership) {
								ownershipDelta.removed.push_back(
									std::static_pointer_cast<const StaticGraphGroupOwnership>((*oldGroups)[oldCursor].ownership));
							}
							if ((*newGroups)[newCursor].ownership) {
								ownershipDelta.added.push_back(
									std::static_pointer_cast<const StaticGraphGroupOwnership>((*newGroups)[newCursor].ownership));
							}
						}
						++oldCursor;
						++newCursor;
					}
				}
				}
				}
			}
			if (!ownershipDelta.added.empty() || !ownershipDelta.removed.empty()) {
				// Extension ownership (e.g. height-atlas registration) follows the
				// immutable scene cut, but its mutexed maps and dependency
				// notifications do not belong on the render thread. Apply them on this
				// StaticImportControl callback.
				BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::ApplyExtensionOwnership");
				// Removed ownership remains live until retirement's object-buffer cut is
				// coherently consumed by indirect publication. Its extension holds are
				// released by RetirementCommit at that boundary.
				for (const auto& ownership : ownershipDelta.added) {
					if (ownership && ownership->residencyClass == StaticImportResidencyClass::Placed) {
						for (std::size_t extensionIndex = 0; extensionIndex < _extensions.size(); ++extensionIndex) {
							_extensions[extensionIndex]->OnGroupOwnershipAdded(ownership->groupID,
								br::staticimport::StaticGroupHoldAt(ownership->extensionHolds, extensionIndex));
						}
					}
				}
				(void)_drains->PushStreaming(
					_bus->staticSceneOwnershipDeltas, std::move(ownershipDelta));
			}
			const auto precedingPlacementCount = _state.graphOwnedPublishedScene
				? _state.graphOwnedPublishedScene->publishedPlacementCount : 0u;
			basic_telemetry::SetGauge("SARP.StaticPublication.SelectedPlacements",
				static_cast<std::int64_t>(event.scene->publishedPlacementCount));
			basic_telemetry::SetGauge("SARP.StaticPublication.DesiredPlacements",
				static_cast<std::int64_t>(_state.graphOwnedDesiredPlacementCount));
			basic_telemetry::SetGauge("SARP.StaticPublication.SceneRevision",
				static_cast<std::int64_t>(event.version.revision));
			if (event.scene->publishedPlacementCount < precedingPlacementCount &&
				_state.graphOwnedDesiredPlacementCount >= precedingPlacementCount) {
				basic_telemetry::AddCounter("SARP.StaticPublication.UnexpectedPlacementDrops");
				spdlog::error(
					"Static scene placement cut regressed: revision={} previous={} selected={} desired={} pages={} groups={}",
					event.version.revision, precedingPlacementCount,
					event.scene->publishedPlacementCount,
					_state.graphOwnedDesiredPlacementCount, event.scene->pages.size(),
					event.scene->groupCount);
			}
			_state.graphOwnedPublishedScene = event.scene;
			_state.graphOwnedPublishedPages = *event.pages;
			_state.graphOwnedSceneAwaiter.Reset();
			_state.graphOwnedSceneInFlight = {};
		}
		for (auto& event : readyPages) {
			if (event.pageIndex >= br::render::kStaticScenePageCount) continue;
			const auto& desired = _state.graphOwnedDesiredPages[event.pageIndex];
			if (!desired || event.snapshot.Version() != desired.version) continue;
			_state.graphOwnedPageAwaiters[event.pageIndex].Reset();
			_state.graphOwnedTransactionUses.PageBuildEnded(event.pageIndex);
			if (!br::render::ArtifactReachedMilestone(event.snapshot.readiness,
					br::render::ArtifactReadiness::CpuReady)) {
				// The page version terminated. Drop the desired cursor and mark the
				// page dirty so the next submission pass rebuilds it: cutting a
				// scene over a page that was never produced would publish
				// membership for groups whose page content does not exist.
				_state.graphOwnedDesiredPages[event.pageIndex] = {};
				// Its submission cleared the pending delta and the ready base, so the rebuild starts from nothing: give it every
				// owner the page has. Without this the delta is empty, the page leaves the dirty set unbuilt, and every later
				// scene cut finds no selectable pages.
				auto& pendingOwners = _state.graphOwnedPendingPageOwners[event.pageIndex];
				for (const auto& [groupID, version] : _state.graphOwnedPageOwners[event.pageIndex])
					pendingOwners.insert_or_assign(groupID, version);
				_state.graphOwnedDirtyPages.insert(event.pageIndex);
				basic_telemetry::AddCounter("SARP.StaticImportCoordinator.PageTerminated");
				continue;
			}
			_state.graphOwnedReadyPages[event.pageIndex] = std::move(event.snapshot);
		}
		StaticTransactionUses::Pages buildingPages;
		for (std::size_t index = 0; index < br::render::kStaticScenePageCount; ++index) {
			const auto& desired = _state.graphOwnedDesiredPages[index];
			buildingPages[index] = desired && _state.graphOwnedReadyPages[index].Version() != desired.version;
		}

		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::DrainGroupAcks");
		std::size_t published = 0;
		std::size_t requeued = 0;
		std::size_t dropped = 0;
		std::size_t unpublished = 0;
		bool graphMembershipChanged = false;
		bool graphRemovalObserved = false;
		std::size_t graphMembershipChanges = 0;
		std::vector<std::shared_ptr<StaticGroupLifecycleRecord>> retiredRecords;
		retiredRecords.reserve(512);
		const auto erasePending = [this](
			std::uint64_t groupID, StaticGroupLifecycleStage terminalStage,
			std::vector<std::shared_ptr<StaticGroupLifecycleRecord>>& releases) {
			(void)RemoveGroup(groupID, terminalStage, &releases);
		};
		const auto ticketMatches = [this](std::uint64_t ticketID, std::uint64_t groupID) {
			if (ticketID == 0) {
				return true;
			}
			auto ticketIt = _state.readyGroupTickets.find(groupID);
			return ticketIt != _state.readyGroupTickets.end() && ticketIt->second == ticketID;
		};

		// StaticTransaction readiness is the publication acknowledgement. It is
		// produced by the graph only after the exact object-buffer cut is GPU-ready,
		// so coordinator membership no longer waits for the main-thread bridge to
		// reconstruct and return a per-group acknowledgement.
		StaticSceneOwnershipDelta rejectedOwnership;
		constexpr std::size_t kReadyTransactionGroupBudget = 512;
		std::size_t readyTransactionGroupsConsumed = 0;
		{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::DrainGroupAcks::AcceptTransactions");
		for (std::size_t transactionIndex = 0;
			transactionIndex < readyTransactions.size(); ++transactionIndex) {
			auto& ready = readyTransactions[transactionIndex];
			if (!ready.version || !ready.input) {
				_importState->staticTransactionReadyEventsRejected.fetch_add(
					1, std::memory_order_relaxed);
				continue;
			}
			// The event itself is a user until its last group is handed out; it may take several passes.
			if (ready.nextGroupIndex == 0) _state.graphOwnedTransactionUses.Add(ready.version);
			const auto groupBegin = ready.nextGroupIndex;
			const auto groupEnd = (std::min)(
				ready.input->groups.size(),
				ready.nextGroupIndex + (kReadyTransactionGroupBudget - readyTransactionGroupsConsumed));
			for (; ready.nextGroupIndex < groupEnd; ++ready.nextGroupIndex) {
				const auto& group = ready.input->groups[ready.nextGroupIndex];
				if (!ticketMatches(group.admissionTicketID, group.groupID)) {
					_importState->staticTransactionReadyEventsRejected.fetch_add(
						1, std::memory_order_relaxed);
					if (_importState->benchmarkDiagnosticsEnabled) {
						const auto current = _state.readyGroupTickets.find(group.groupID);
						spdlog::warn(
							"SARP static transaction acknowledgement rejected: group=0x{:016X} event_ticket={} current_ticket={} version={}:{}:{} pending={} ready={}",
							group.groupID, group.admissionTicketID,
							current != _state.readyGroupTickets.end() ? current->second : 0,
							static_cast<unsigned>(ready.version.address.kind),
							ready.version.generation, ready.version.revision,
							_state.pendingGroups.contains(group.groupID),
							_state.readyGroups.contains(group.groupID));
					}
					if (group.ownership) {
						rejectedOwnership.retireOnly.push_back(
							std::static_pointer_cast<const StaticGraphGroupOwnership>(group.ownership));
					}
					continue;
				}
				_importState->staticTransactionReadyEventsAccepted.fetch_add(
					1, std::memory_order_relaxed);
				BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::DrainGroupAcks::AcceptGroup");
				const bool newGroup = !_state.graphOwnedGroupVersions.contains(group.groupID);
				const auto pageIndex = static_cast<std::uint32_t>(
					br::render::StaticScenePageIndex(group.groupID));
				if (const auto oldCount = _state.graphOwnedGroupPlacementCounts.find(group.groupID);
					oldCount != _state.graphOwnedGroupPlacementCounts.end()) {
					_state.graphOwnedDesiredPlacementCount -= oldCount->second;
				}
				_state.graphOwnedTransactionUses.Add(ready.version);
				if (const auto replaced = _state.graphOwnedGroupVersions.find(group.groupID); replaced != _state.graphOwnedGroupVersions.end())
					_state.graphOwnedTransactionUses.Remove(replaced->second, buildingPages);
				_state.graphOwnedGroupVersions.insert_or_assign(group.groupID, ready.version);
				if (newGroup) {
					_state.graphOwnedDesiredGroupDigest ^=
						br::render::StaticSceneGroupDigest(group.groupID);
				}
				_state.graphOwnedGroupPlacementCounts.insert_or_assign(
					group.groupID, group.placementCount);
				_state.graphOwnedDesiredPlacementCount += group.placementCount;
				const auto* ownership = static_cast<const StaticGraphGroupOwnership*>(group.ownership.get());
				_state.graphOwnedGroupRevisions.insert_or_assign(
					group.groupID, ownership ? ownership->groupRevision : 0);
				_state.graphOwnedPageOwners[pageIndex].insert_or_assign(
					group.groupID, ready.version);
				_state.graphOwnedPendingPageOwners[pageIndex].insert_or_assign(
					group.groupID, ready.version);
				_state.graphOwnedPendingPageRemovals[pageIndex].erase(group.groupID);
				_state.graphOwnedDirtyPages.insert(pageIndex);
				{
					BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::DrainGroupAcks::RetirePending");
					erasePending(group.groupID, StaticGroupLifecycleStage::Published, retiredRecords);
				}
				_state.graphOwnedActiveGroups.insert(group.groupID);
				++published;
				++_state.stats.groupsAckPublished;
				++graphMembershipChanges;
				graphMembershipChanged = true;
			}
			readyTransactionGroupsConsumed += groupEnd - groupBegin;
			if (ready.nextGroupIndex < ready.input->groups.size()) {
				(void)_drains->PushBlocking(
					_bus->staticTransactionReadyEvents, std::move(ready), false);
			} else {
				_state.graphOwnedTransactionUses.Remove(ready.version, buildingPages);
			}
			if (readyTransactionGroupsConsumed >= kReadyTransactionGroupBudget) {
				for (++transactionIndex; transactionIndex < readyTransactions.size(); ++transactionIndex) {
					(void)_drains->PushBlocking(
						_bus->staticTransactionReadyEvents,
						std::move(readyTransactions[transactionIndex]), false);
				}
				break;
			}
		}
		}
		if (!rejectedOwnership.retireOnly.empty()) {
			(void)_drains->PushStreaming(
				_bus->staticSceneOwnershipDeltas, std::move(rejectedOwnership));
		}

		for (auto& ack : acks) {
			unpublished += ack.unpublished.size();
			for (const auto& unpublishedGroup : ack.unpublished) {
				const auto groupID = unpublishedGroup.groupID;
				// A retirement unpublishes only the add it retired: when a re-add of
				// the same id has already been accepted, the graph keeps the newer one.
				const auto ownerRevision = _state.graphOwnedGroupRevisions.find(groupID);
				if (ownerRevision != _state.graphOwnedGroupRevisions.end() &&
					unpublishedGroup.groupRevision != 0 &&
					ownerRevision->second > unpublishedGroup.groupRevision) {
					continue;
				}
				if (auto* trace = SceneMembershipTrace()) {
					std::lock_guard lock(trace->mutex);
					if (const auto skipped = trace->skipped.find(groupID); skipped != trace->skipped.end()) {
						const auto& info = skipped->second;
						trace->out << "unpublish_after_skip," << groupID << ',' << _state.hostLivenessGeneration
							<< ',' << unpublishedGroup.groupRevision << ',' << info.placements << '\n';
						trace->out.flush();
						trace->skipped.erase(skipped);
					}
				}
				_state.graphOwnedActiveGroups.erase(groupID);
				if (const auto oldCount = _state.graphOwnedGroupPlacementCounts.find(groupID);
					oldCount != _state.graphOwnedGroupPlacementCounts.end()) {
					_state.graphOwnedDesiredPlacementCount -= oldCount->second;
					_state.graphOwnedGroupPlacementCounts.erase(oldCount);
				}
				_state.capacityHintDrawRecordsByGroup.erase(groupID);
				_state.graphOwnedGroupRevisions.erase(groupID);
				const auto owner = _state.graphOwnedGroupVersions.find(groupID);
				const bool removedOwner = owner != _state.graphOwnedGroupVersions.end();
				if (removedOwner) {
					_state.graphOwnedTransactionUses.Remove(owner->second, buildingPages);
					_state.graphOwnedGroupVersions.erase(owner);
					_state.graphOwnedDesiredGroupDigest ^=
						br::render::StaticSceneGroupDigest(groupID);
					const auto pageIndex = static_cast<std::uint32_t>(
						br::render::StaticScenePageIndex(groupID));
					_state.graphOwnedPageOwners[pageIndex].erase(groupID);
					_state.graphOwnedPendingPageOwners[pageIndex].erase(groupID);
					_state.graphOwnedPendingPageRemovals[pageIndex].insert(groupID);
					_state.graphOwnedDirtyPages.insert(pageIndex);
				}
				graphMembershipChanged = removedOwner || graphMembershipChanged;
				graphRemovalObserved = removedOwner || graphRemovalObserved;
				graphMembershipChanges += removedOwner ? 1u : 0u;
			}
			for (const auto groupID : ack.dropped) {
				if (!ticketMatches(ack.ticketID, groupID)) {
					continue;
				}
				erasePending(groupID, StaticGroupLifecycleStage::Cancelled, retiredRecords);
				++dropped;
				++_state.stats.groupsAckDropped;
			}
			for (const auto groupID : ack.requeue) {
				if (!ticketMatches(ack.ticketID, groupID)) {
					continue;
				}
				_state.readyGroups.erase(groupID);
				ReleasePreparedTicket(ack.ticketID);
				_state.readyGroupTickets.erase(groupID);
				ClearGroupBlockers(groupID);
				auto pendingIt = _state.pendingGroups.find(groupID);
				if (pendingIt == _state.pendingGroups.end()) {
					continue;
				}
				if (!pendingIt->second ||
					!IsGroupLive(*pendingIt->second)) {
					erasePending(groupID, StaticGroupLifecycleStage::Cancelled, retiredRecords);
					++dropped;
					++_state.stats.groupsAckDropped;
					continue;
				}
				if (QueueGroupIfRunnable(groupID)) {
					++requeued;
					++_state.stats.groupsAckRequeued;
				}
			}
		}
		_importState->graphDesiredPlacementSetDigest.store(br::render::StaticScenePlacementDigest(
			_state.graphOwnedDesiredGroupDigest, _state.graphOwnedDesiredPlacementCount,
			_state.graphOwnedGroupVersions.size()), std::memory_order_release);
		if (auto unused = _state.graphOwnedTransactionUses.TakeUnused(); !unused.empty()) {
			for (auto& transaction : unused) (void)_bus->staticImportGroupArtifactReleaseJobs.TryPush(std::move(transaction));
			_shared->staticImportWorkScheduler.Signal(StaticImportWorkSource::GroupArtifactRelease);
			_drains->ScheduleWorkerDrains();
		}
		_state.graphOwnedMembershipChangesSinceCheckpoint += graphMembershipChanges;
		if (!_state.graphOwnedDirtyPages.empty() &&
			_state.graphOwnedDirtySince == std::chrono::steady_clock::time_point{}) {
			_state.graphOwnedDirtySince = std::chrono::steady_clock::now();
		}
		// Page publication remains coalesced, but the work at each checkpoint is
		// proportional only to the dirty buckets rather than the full scene.
		// Publish an early cut so scene population remains progressive, then amortize
		// page reconstruction over a substantially larger ingestion batch.  An idle
		// coordinator still flushes dirty pages even when the last callback was the
		// completion of the preceding scene cut rather than a membership mutation.
		const auto now = std::chrono::steady_clock::now();
		constexpr std::size_t kEarlyPageCheckpointMemberships = 4096;
		const auto pageCheckpointCadence = PageCheckpointCadence();
		const bool pageFlushDeadlineReached =
			_state.graphOwnedDirtySince != std::chrono::steady_clock::time_point{} &&
			now - _state.graphOwnedDirtySince >= pageCheckpointCadence;
		const bool graphSceneCheckpointDue = !_state.graphOwnedDirtyPages.empty() &&
			(graphRemovalObserved || _state.graphOwnedSceneRevision == 0 ||
			 _state.pendingGroups.empty() ||
			 _state.graphOwnedMembershipChangesSinceCheckpoint >=
				 kEarlyPageCheckpointMemberships ||
			 pageFlushDeadlineReached);
		if (_shared->hasSceneIngestionServices) {
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::DrainGroupAcks::SubmitSceneCheckpoint");
			if (auto* requests = _shared->sceneIngestionServices.execution.stateRequests) {
				bool sceneSubmitted = TrySubmitReadyStaticScene(*requests);
				if (graphSceneCheckpointDue) {
					(void)SubmitDirtyStaticScenePages(*requests);
					_state.graphOwnedMembershipChangesSinceCheckpoint = 0;
					// A page whose previous version still builds stays dirty and takes another cadence. Clearing the time for it
					// too would leave its groups unpublished until some later membership change.
					_state.graphOwnedDirtySince = _state.graphOwnedDirtyPages.empty()
						? std::chrono::steady_clock::time_point{} : now;
				}
				if (!sceneSubmitted) {
					sceneSubmitted = TrySubmitReadyStaticScene(*requests);
				}
			}
		}
		BT_PLOT("SARP.StaticImportCoordinator.AckPublished", static_cast<int64_t>(published));
		BT_PLOT("SARP.StaticImportCoordinator.AckRequeued", static_cast<int64_t>(requeued));
		BT_PLOT("SARP.StaticImportCoordinator.AckDropped", static_cast<int64_t>(dropped));
		BT_PLOT("SARP.StaticGraph.UnpublishedGroups", static_cast<int64_t>(unpublished));
		BT_PLOT("SARP.StaticGraph.ActiveGroups",
			static_cast<int64_t>(_state.graphOwnedActiveGroups.size()));
		if (!retiredRecords.empty()) {
			for (auto& record : retiredRecords) {
				(void)_bus->staticImportLifecycleReleaseJobs.TryPush(std::move(record));
			}
			_shared->staticImportWorkScheduler.Signal(
				StaticImportWorkSource::GroupArtifactRelease);
			_drains->ScheduleWorkerDrains();
		}
		// Accepting a transaction only transfers a group from pending capacity to
		// graph-owned capacity; it cannot increase the high-water requirement.
		// Unloads likewise do not require an eager shrink. Re-scanning every live
		// group here made each readiness batch O(scene size). Capacity growth is
		// refreshed when group changes introduce new desired work instead.
		return true;
	}

	void StaticImportCoordinator::ApplyGroupChanges(std::span<const std::shared_ptr<StaticGroupLifecycleRecord>> adds, std::span<const std::uint64_t> removes)
	{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::ApplyGroupChanges");
		bool livenessChanged = false;
		if (!removes.empty()) {
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::ApplyGroupChanges::Remove");
			std::vector<StaticGroupRemoval> removals;
			removals.reserve(removes.size());
			for (const auto groupID : removes) {
				const auto desired = _state.desiredGroups.find(groupID);
				if (desired == _state.desiredGroups.end()) continue;
				_state.desiredGroups.erase(desired);
				_importState->staticDesiredGroupRevisions.Erase(groupID);
				(void)RemoveGroup(groupID);
				removals.push_back({ .groupID = groupID, .groupRevision = _state.nextGroupRevision++ });
			}
			if (!removals.empty()) {
				livenessChanged = true;
				_bus->staticImportRemovalOutput.PushDeferredRange(removals.begin(), removals.end());
				_shared->staticImportWorkScheduler.Signal(StaticImportWorkSource::RetirementApply);
				_drains->ScheduleWorkerDrains();
			}
		}
		for (const auto& record : adds) {
			if (!record) continue;
			const auto groupID = record->groupID;
			auto& pending = record->descriptor;
			const auto variantAddress = StaticVariantArtifactAddress(
				pending, _shared->staticSceneRenderSettings);
			if (_state.failedVariantAddresses.contains(variantAddress)) {
				record->stage.store(StaticGroupLifecycleStage::Cancelled,
					std::memory_order_release);
				++_state.stats.unsupportedGroupsDropped;
				continue;
			}
			if (pending.residencyClass == StaticImportResidencyClass::HostGroup) {
				// Host-resident groups are not desired by id: their extension decides
				// liveness (IsHostGroupCurrent), and overlapping host submissions can
				// rediscover a group whose first transaction already published. Graph
				// ownership is the authoritative membership guard for that case, and a
				// group still pending keeps its first record.
				const bool owned = _state.graphOwnedActiveGroups.contains(groupID);
				const bool alreadyPending = _state.pendingGroups.contains(groupID);
				if (owned && !alreadyPending) {
					if (auto* trace = SceneMembershipTrace()) {
						std::lock_guard lock(trace->mutex);
						trace->skipped.insert_or_assign(groupID, SkippedRediscovery{
							_state.hostLivenessGeneration, pending.placementCount});
						trace->out << "skip_owned," << groupID << ',' << _state.hostLivenessGeneration
							<< ',' << (_state.graphOwnedGroupRevisions.contains(groupID) ? _state.graphOwnedGroupRevisions.at(groupID) : 0)
							<< ',' << pending.placementCount << '\n';
					}
					record->stage.store(StaticGroupLifecycleStage::Published,
						std::memory_order_release);
					continue;
				}
				if (alreadyPending) {
					record->stage.store(StaticGroupLifecycleStage::Cancelled,
						std::memory_order_release);
					(void)QueueGroupIfRunnable(groupID);
					continue;
				}
				pending.groupRevision = _state.nextGroupRevision++;
			} else {
				// Adding a desired id replaces its current add: the earlier revision's
				// pending work is dropped here, and its published ownership (if any)
				// is replaced when this revision publishes.
				if (_state.desiredGroups.contains(groupID)) {
					(void)RemoveGroup(groupID);
					livenessChanged = true;
				}
				pending.groupRevision = _state.nextGroupRevision++;
				_state.desiredGroups.insert_or_assign(groupID, StaticDesiredGroup{
					.revision = pending.groupRevision, .batchKey = pending.batchKey });
				_importState->staticDesiredGroupRevisions.Set(groupID, pending.groupRevision);
			}
			_lifecycle->Insert(record);
			const auto preparedParts = pending.mappedPreparedParts.count != 0
				? pending.mappedPreparedParts.count
				: pending.recipePreparedParts.size();
			std::uint64_t estimatedDrawRecords = 0;
			if (preparedParts != 0 && pending.placementCount <=
				(std::numeric_limits<std::uint64_t>::max)() / preparedParts) {
				estimatedDrawRecords = pending.placementCount * preparedParts;
				_state.capacityHintDrawRecordsByGroup.insert_or_assign(
					groupID, estimatedDrawRecords);
			}
			if (_state.capacityHintCountedGroups.insert(groupID).second) {
				const auto addSaturated = [](std::uint64_t& target, std::uint64_t value) {
					target = value > (std::numeric_limits<std::uint64_t>::max)() - target
						? (std::numeric_limits<std::uint64_t>::max)()
						: target + value;
				};
				addSaturated(_state.capacityHintTransformRows, pending.placementCount);
				addSaturated(_state.capacityHintDrawRecords, estimatedDrawRecords);
			}
			_state.pendingGroups.emplace(groupID, record);
			CountPendingGroup(*record, variantAddress);
			_state.pendingGroupLastTransition[groupID] = "group_add";
			_state.stats.pendingPlacements += pending.placementCount;
			if (auto* requests = _shared->hasSceneIngestionServices
				? _shared->sceneIngestionServices.execution.stateRequests : nullptr;
				requests && requests->TraceActive()) {
				requests->TraceEvent(br::render::AsyncStateGraphTraceEventID::StaticGroupDiscovered,
					{ br::render::ArtifactKind::StaticGroup, groupID, 0 },
					pending.residencyGeneration, 0,
					{ { pending.placementCount, pending.batchKey, 0, 0,
						static_cast<unsigned>(pending.residencyClass) } });
			}
			(void)QueueGroupIfRunnable(groupID);
		}
		if (livenessChanged) {
			MarkStaticImportCoordinatorLivenessChanged();
		}
	}

	bool StaticImportCoordinator::DrainGroupChanges()
	{
		if (!HasPendingGroupChanges()) {
			return false;
		}
		std::vector<StaticGroupChanges> changes;
		_bus->staticImportGroupChanges.Drain(changes,
			static_cast<std::size_t>(_settings->maxGroupChangesDrainPerPass));
		if (changes.empty()) {
			return false;
		}

		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::DrainGroupChanges");
		bool added = false;
		for (const auto& change : changes) {
			ApplyGroupChanges(change.adds, change.removes);
			added = added || !change.adds.empty();
		}
		if (added) {
			RefreshGraphCapacityHint();
		}
		return true;
	}

	bool StaticImportCoordinator::EnqueueRequest(StaticTemplateRequest request)
	{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::EnqueueTemplateRequest");
		if (LiveTemplate(request.key)) {
			return false;
		}
		if (_state.templateArtifactVersions.contains(request.key)) {
			++_importState->staticTemplateDefensiveDuplicates;
			return false;
		}
		auto* graphRequests = _shared->hasSceneIngestionServices
			? _shared->sceneIngestionServices.execution.stateRequests : nullptr;
		if (!graphRequests) return false;
		const auto key = request.key;
		const auto fingerprint = StaticTemplateSourceFingerprint(key);
		{
			std::lock_guard lock(_importState->staticTemplateGraphMutex);
			_importState->staticTemplateGraphSources.insert_or_assign(key, request);
			_importState->staticTemplateGraphCompletions[key].revision = _state.artifactRequestRevision;
		}
		auto input = std::make_shared<StaticTemplateArtifactBuildInput>();
		input->key = key;
		input->sourceFingerprint = fingerprint;
		const auto result = graphRequests->Request(
			StaticTemplateArtifactAddress(key), _state.artifactRequestRevision, {},
			br::render::ArtifactPayload::Make<StaticTemplateArtifactBuildInput>(
				std::move(input)), fingerprint);
		if (!result) {
			{
				std::lock_guard lock(_importState->staticTemplateGraphMutex);
				_importState->staticTemplateGraphSources.erase(key);
			}
			(void)_drains->PushBlocking(_bus->staticImportTemplateRefsPublished,
				StaticTemplateRefsPublished{ {}, { key } });
			_drains->ScheduleCoordinatorDrain();
			return false;
		}
		_state.pendingTemplateKeys.insert(key);
		_state.templateArtifactVersions.emplace(key, result.Handle());
		auto awaiter = graphRequests->AwaitExact(result.Handle(),
			br::render::ArtifactReadiness::CpuReady, TaskLane::Streaming,
			TaskDomain::StaticImportControl,
			StaticImportGraphGate::Guard(_importState->graphGate, [this, key](const br::render::ArtifactSnapshot& snapshot) {
				StaticTemplateRefsPublished packet;
				if (const auto published = snapshot.payload
					.Get<PublishedStaticTemplateArtifact>()) {
					packet.refs.emplace(key,
						std::make_shared<const br::render::StaticMeshTemplateRef>(published->ref));
				} else {
					packet.failedKeys.push_back(key);
				}
				(void)_drains->PushBlocking(
					_bus->staticImportTemplateRefsPublished, std::move(packet));
				_drains->ScheduleCoordinatorDrain();
			}),
			StaticImportGraphGate::Guard(_importState->graphGate, [this, key](const br::render::ArtifactTermination&) {
				// Same unwind as a build that produced no ref: the template is
				// reported failed so its requesters stop waiting on it.
				StaticTemplateRefsPublished packet;
				packet.failedKeys.push_back(key);
				(void)_drains->PushBlocking(
					_bus->staticImportTemplateRefsPublished, std::move(packet));
				_drains->ScheduleCoordinatorDrain();
			}));
		_state.templateArtifactAwaiters.emplace(key, std::move(awaiter));
		return true;
	}

	bool StaticImportCoordinator::EnqueueRequest(StaticMaterialVariantRequest request)
	{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::EnqueueMaterialVariantRequest");
		const auto variantKey = request.modelPath + "#txsw:" + std::to_string(request.variant.hash);
		if (!_state.pendingMaterialVariantKeys.insert(variantKey).second) {
			return false;
		}
		return _drains->PushWorker(_bus->staticImportMaterialVariantJobs, std::move(request),
			StaticImportWorkSource::MaterialVariant);
	}

	void StaticImportCoordinator::RequeueGroup(const DirectStaticPrepareInput& input)
	{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::RequeueGroup");
		if (!_state.pendingGroups.contains(input.groupID)) {
			return;
		}
		if (_state.readyGroups.contains(input.groupID)) {
			return;
		}
		if (!input.record || !IsGroupLive(*input.record)) {
			return;
		}
		if (_state.pendingQueued.insert(input.groupID).second) {
			_state.pendingGroupQueue.push_back(input.groupID);
			input.record->stage.store(StaticGroupLifecycleStage::Runnable,
				std::memory_order_release);
			++_state.stats.groupsRequeued;
		}
	}

	bool StaticImportCoordinator::DrainAssetResults()
	{
		std::vector<StaticImportAssetPublishResult> results;
		_bus->staticImportAssetPublishResults.Drain(results, 64);
		if (results.empty()) {
			return false;
		}

		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::DrainAssetResults");
		// The asset source has a durable readiness callback. Keep a long fallback only
		// for external resolvers that cannot notify; normal completions are promoted
		// immediately by PromoteNotifiedAssetDependencies().
		const auto retryDelay = std::chrono::seconds(5);
		for (auto& result : results) {
			auto dependency = MakeStaticImportDependencyRequest(*_assets, std::move(result.request));
			const auto key = dependency.key;
			_state.pendingAssetPublishKeys.erase(key.stringKey);
			_state.pendingDependencyRequests.erase(key);
			if (result.status == StaticImportDependencyResultStatus::Ready) {
				ResolveDependency(key);
			} else if (result.status == StaticImportDependencyResultStatus::Failed) {
				FailDependency(key);
			} else if (IsDependencyResolved(dependency)) {
				ResolveDependency(key);
			} else if (HasHostKeyWaiters(key) ||
				_state.graphDependencyWaiters.contains(key)) {
				_state.delayedDependencyRequests.insert_or_assign(key, DelayedStaticImportDependencyRequest{
					.request = std::move(dependency),
					.dueAt = std::chrono::steady_clock::now() + retryDelay
				});
			}
		}
		return true;
	}

	bool StaticImportCoordinator::DrainMaterialResults()
	{
		std::vector<StaticImportMaterialVariantResult> results;
		_bus->staticImportMaterialVariantResults.Drain(results, 64);
		if (results.empty()) {
			return false;
		}

		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::DrainMaterialResults");
		for (auto& result : results) {
			auto dependency = MakeStaticImportDependencyRequest(*_assets, std::move(result.request));
			const auto key = dependency.key;
			_state.pendingMaterialVariantKeys.erase(key.stringKey);
			_state.pendingDependencyRequests.erase(key);
			if (result.status == StaticImportDependencyResultStatus::Ready) {
				ResolveDependency(key);
			} else if (result.status == StaticImportDependencyResultStatus::Failed) {
				FailDependency(key);
			} else if (IsDependencyResolved(dependency)) {
				ResolveDependency(key);
			} else if (HasHostKeyWaiters(key) ||
				_state.graphDependencyWaiters.contains(key)) {
				_state.delayedDependencyRequests.insert_or_assign(key, DelayedStaticImportDependencyRequest{
					.request = std::move(dependency),
					.dueAt = std::chrono::steady_clock::now() + std::chrono::seconds(5)
				});
			}
		}
		return true;
	}

	bool StaticImportCoordinator::DrainShaderVariantResults()
	{
		std::vector<StaticImportShaderVariantResult> results;
		_bus->staticImportShaderVariantResults.Drain(results, 64);
		if (results.empty()) {
			return false;
		}

		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::DrainShaderVariantResults");
		for (auto& result : results) {
			auto dependency = MakeStaticImportDependencyRequest(std::move(result.request));
			const auto key = dependency.key;
			_state.pendingShaderVariantKeys.erase(key.stringKey);
			_state.pendingDependencyRequests.erase(key);
			if (result.status == StaticImportDependencyResultStatus::Ready) {
				ResolveDependency(key);
			} else if (result.status == StaticImportDependencyResultStatus::Failed) {
				FailDependency(key);
			} else if (HasHostKeyWaiters(key) ||
				_state.graphDependencyWaiters.contains(key)) {
				_state.delayedDependencyRequests.insert_or_assign(key, DelayedStaticImportDependencyRequest{
					.request = std::move(dependency),
					.dueAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(25)
				});
			}
		}
		return true;
	}

	void StaticImportCoordinator::ReschedulePacket(std::uint64_t packetID, const std::vector<std::uint64_t>& members)
	{
		if (auto* requests = _shared->hasSceneIngestionServices
			? _shared->sceneIngestionServices.execution.stateRequests : nullptr)
			requests->Cancel({ br::render::ArtifactKind::StaticGroup, packetID, 0 });
		_state.packetArtifactVersions.erase(packetID);
		_state.packetLiveMemberCounts.erase(packetID);
		if (const auto credits = _state.packetPreparationCredits.find(packetID);
			credits != _state.packetPreparationCredits.end()) {
			_state.activePreparationCredits -= (std::min)(_state.activePreparationCredits, credits->second);
			_state.packetPreparationCredits.erase(credits);
		}
		for (const auto groupID : members) {
			_state.groupPacketIDs.erase(groupID);
			_state.workerInFlightGroups.erase(groupID);
			_state.producerActiveGroups.erase(groupID);
			if (const auto token = _state.groupIntentTokens.find(groupID);
				token != _state.groupIntentTokens.end()) {
				token->second->valid.store(false, std::memory_order_release);
				_state.groupIntentTokens.erase(token);
			}
			(void)QueueGroupIfRunnable(groupID);
		}
	}

	bool StaticImportCoordinator::ReschedulePacketsOfReleasedVariants()
	{
		if (_state.packetsOfReleasedVariants.empty()) return false;
		std::unordered_map<std::uint64_t, std::vector<std::uint64_t>> packets;
		for (const auto packetID : std::exchange(_state.packetsOfReleasedVariants, {})) {
			if (_state.packetArtifactVersions.contains(packetID)) packets.try_emplace(packetID);
		}
		if (packets.empty()) return false;
		for (const auto& [groupID, packetID] : _state.groupPacketIDs) {
			if (const auto packet = packets.find(packetID); packet != packets.end()) packet->second.push_back(groupID);
		}
		for (const auto& [packetID, members] : packets) ReschedulePacket(packetID, members);
		return true;
	}

	bool StaticImportCoordinator::DrainGroupResults()
	{
		// Before the results are read: a packet whose variant was released ends as failed, and takes its groups with it.
		const bool rescheduled = ReschedulePacketsOfReleasedVariants();
		std::vector<br::render::ArtifactSnapshot> readySnapshots;
		std::vector<std::uint64_t> terminalPacketIDs;
		std::vector<br::render::ArtifactAddress> terminalVariantAddresses;
		{
			std::lock_guard lock(_shared->graphCompletions->staticGroupMutex);
			while (!_shared->graphCompletions->terminalStaticVariants.empty()) {
				// A version that was released when its last group went ends as cancelled; the variant has not failed.
				const auto& terminal = _shared->graphCompletions->terminalStaticVariants.front();
				if (const auto current = _state.variantArtifactVersions.find(terminal.key);
					!_settings->letGoOfUnusedRoots || (current != _state.variantArtifactVersions.end() &&
						current->second.version.revision == terminal.revision)) {
					terminalVariantAddresses.push_back(terminal.key);
				}
				_shared->graphCompletions->terminalStaticVariants.pop_front();
			}
			// Drain enough completed preparation packets at once for assembly workers to
			// form transaction-sized batches.  The old eight-packet cap caused a
			// burst/idle convoy: workers consumed each small burst before the
			// coordinator exposed the next one, defeating adaptive packet coalescing.
			const auto count = (std::min<std::size_t>)(32,
				_shared->graphCompletions->staticGroups.size());
			for (std::size_t index = 0; index < count; ++index) {
				auto snapshot = std::move(_shared->graphCompletions->staticGroups.front());
				_shared->graphCompletions->staticGroups.pop_front();
				if (snapshot.readiness == br::render::ArtifactReadiness::Failed ||
					snapshot.readiness == br::render::ArtifactReadiness::Cancelled ||
					snapshot.readiness == br::render::ArtifactReadiness::Superseded) {
					terminalPacketIDs.push_back(snapshot.key.primaryID);
				} else if (const auto artifact = snapshot.payload.Get<PreparedStaticGroupArtifact>();
					artifact && !artifact->intentTokens.empty()) {
					readySnapshots.push_back(std::move(snapshot));
				}
			}
		}
		if (!terminalVariantAddresses.empty()) {
			std::vector<std::uint64_t> failedGroups;
			std::unordered_set<std::uint64_t> affectedPackets;
			_state.failedVariantAddresses.insert(
				terminalVariantAddresses.begin(), terminalVariantAddresses.end());
			for (const auto& [groupID, record] : _state.pendingGroups) {
				if (!record) continue;
				const auto address = StaticVariantArtifactAddress(
					record->descriptor, _shared->staticSceneRenderSettings);
				if (std::ranges::find(terminalVariantAddresses, address) !=
					terminalVariantAddresses.end()) {
					failedGroups.push_back(groupID);
					if (const auto packet = _state.groupPacketIDs.find(groupID);
						packet != _state.groupPacketIDs.end())
						affectedPackets.insert(packet->second);
				}
			}
			for (const auto groupID : failedGroups)
				(void)RemoveGroup(groupID);
			// An exact dependency failure blocks the whole graph packet. Detach its
			// surviving members before cancelling it, then admit them with a new
			// dependency union that excludes the failed variant.
			for (const auto packetID : affectedPackets) {
				std::vector<std::uint64_t> survivors;
				for (const auto& [groupID, memberPacketID] : _state.groupPacketIDs)
					if (memberPacketID == packetID) survivors.push_back(groupID);
				spdlog::warn("SARP mixed static packet fallback: packet={} terminal_variant_groups_in_batch={} surviving_groups={} action=reschedule",
					packetID, failedGroups.size(), survivors.size());
				ReschedulePacket(packetID, survivors);
			}
			if (_importState->benchmarkDiagnosticsEnabled) {
				spdlog::info(
					"SARP terminal static variants: events={} removed_groups={} remaining_pending={}",
					terminalVariantAddresses.size(), failedGroups.size(), _state.pendingGroups.size());
			}
			BT_PLOT("SARP.StaticImportCoordinator.VariantDependencyFailedGroups",
				static_cast<int64_t>(failedGroups.size()));
		}
		for (const auto packetID : terminalPacketIDs) {
			std::vector<std::uint64_t> failedGroups;
			for (const auto& [groupID, memberPacketID] : _state.groupPacketIDs) {
				if (memberPacketID == packetID) failedGroups.push_back(groupID);
			}
			for (const auto groupID : failedGroups) {
				(void)RemoveGroup(groupID);
			}
			_state.packetArtifactVersions.erase(packetID);
			_state.packetLiveMemberCounts.erase(packetID);
			if (const auto credits = _state.packetPreparationCredits.find(packetID);
				credits != _state.packetPreparationCredits.end()) {
				_state.activePreparationCredits -= (std::min)(
					_state.activePreparationCredits, credits->second);
				_state.packetPreparationCredits.erase(credits);
			}
			BT_PLOT("SARP.StaticImportCoordinator.GraphDependencyFailedGroups",
				static_cast<int64_t>(failedGroups.size()));
		}
		if (readySnapshots.empty()) return rescheduled || !terminalPacketIDs.empty() || !terminalVariantAddresses.empty();

		// Admission validates each logical member independently. A packet may contain
		// unrelated models and material variants, so blocked or stale members cannot
		// hold ready members behind their dependency lifetime.
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::AdmitPreparedPackets");
		const auto currentGeneration =
			_importState->staticImportHostLivenessGeneration.load(std::memory_order_acquire);
		std::vector<br::render::ArtifactKey> releasedGroupArtifacts;
		std::uint64_t assemblyJobs = 0;
		for (auto& snapshot : readySnapshots) {
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::AdmitPreparedPackets::Packet");
			const auto artifact = snapshot.payload.Get<PreparedStaticGroupArtifact>();
			if (!artifact) continue;
			const auto memberCount = (std::max<std::uint64_t>)(
				1u, artifact->intentTokens.size());
			const auto elapsedUs = (std::max<std::uint64_t>)(
				1u, artifact->result.buildUs + artifact->result.prepareUs);
			const auto sampleNsPerGroup = (std::max<std::uint64_t>)(
				1u, elapsedUs * 1000u / memberCount);
			_state.preparationNanosecondsPerGroup =
				(_state.preparationNanosecondsPerGroup * 7u + sampleNsPerGroup) / 8u;
			BT_PLOT("SARP.StaticImportCoordinator.PacketCpuNsPerGroup",
				static_cast<int64_t>(_state.preparationNanosecondsPerGroup));
			br::render::ArtifactVersionHandle exactVersion;
			if (auto version = _state.packetArtifactVersions.find(artifact->packetID);
				version != _state.packetArtifactVersions.end()) {
				exactVersion = std::move(version->second);
				_state.packetArtifactVersions.erase(version);
			}
			if (auto credits = _state.packetPreparationCredits.find(artifact->packetID);
				credits != _state.packetPreparationCredits.end()) {
				_state.activePreparationCredits -= (std::min)(
					_state.activePreparationCredits, credits->second);
				_state.packetPreparationCredits.erase(credits);
			}
			_state.packetLiveMemberCounts.erase(artifact->packetID);
			releasedGroupArtifacts.push_back(
				{ br::render::ArtifactKind::StaticGroup, artifact->packetID, 0 });

			{
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::AdmitPreparedPackets::ReleasePacketMembers");
			for (const auto& token : artifact->intentTokens) {
				if (!token) continue;
				// A group that was rescheduled may be in another packet by now.
				if (const auto packet = _state.groupPacketIDs.find(token->groupID);
					packet != _state.groupPacketIDs.end() && packet->second != artifact->packetID) continue;
				_state.producerActiveGroups.erase(token->groupID);
				_state.workerInFlightGroups.erase(token->groupID);
				_state.groupPacketIDs.erase(token->groupID);
			}
			}

			{
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::AdmitPreparedPackets::DropUnsupported");
			for (const auto& unsupported : artifact->result.unsupported) {
				spdlog::warn("SARP static import rejected group={} placements={} model='{}' reason={}",
					unsupported.groupID, unsupported.placementCount, unsupported.modelPath,
					unsupported.reason);
				if (RemoveGroup(unsupported.groupID))
					++_state.stats.unsupportedGroupsDropped;
			}
			}

			{
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::AdmitPreparedPackets::AdmitBlocked");
			for (auto& blocked : artifact->result.blockedGroups) {
				const auto& token = blocked.intentToken;
				auto pendingIt = _state.pendingGroups.find(blocked.groupID);
				if (!token || !token->valid.load(std::memory_order_acquire) ||
					pendingIt == _state.pendingGroups.end() || !pendingIt->second ||
					!IsGroupLive(*pendingIt->second)) {
					++_state.stats.staleGroupsDropped;
					continue;
				}
				ClearGroupBlockers(blocked.groupID);
				if (blocked.checkpoint)
					_state.groupCheckpoints.insert_or_assign(blocked.groupID, blocked.checkpoint);
				pendingIt->second->stage.store(StaticGroupLifecycleStage::Blocked,
					std::memory_order_release);
				StaticGroupSuspensionState suspension{
					.revision = token->revision, .identity = 0 };
				bool failed = false;
				for (auto& dependency : blocked.dependencies) {
					if (IsDependencyResolved(dependency)) continue;
					if (IsDependencyFailed(dependency)) { failed = true; continue; }
					suspension.remaining.insert(dependency.key);
					_state.graphDependencyWaiters[dependency.key].insert(blocked.groupID);
					(void)SubmitDependencyRequest(std::move(dependency));
				}
				if (failed) {
					for (const auto& key : suspension.remaining) {
						auto waitersIt = _state.graphDependencyWaiters.find(key);
						if (waitersIt == _state.graphDependencyWaiters.end()) continue;
						waitersIt->second.erase(blocked.groupID);
						if (waitersIt->second.empty()) _state.graphDependencyWaiters.erase(waitersIt);
					}
					(void)RemoveGroup(blocked.groupID);
				} else if (suspension.remaining.empty()) {
					(void)QueueGroupIfRunnable(blocked.groupID);
				} else {
					_state.groupSuspensions.insert_or_assign(blocked.groupID, std::move(suspension));
				}
			}
			}

			std::unordered_map<std::uint64_t, std::uint64_t> publishTickets;
			publishTickets.reserve(artifact->result.ready.size());
			{
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::AdmitPreparedPackets::AdmitReady");
			for (const auto& ready : artifact->result.ready) {
				const auto& token = ready.intentToken;
				auto pendingIt = _state.pendingGroups.find(ready.groupID);
				if (!token || !token->valid.load(std::memory_order_acquire) ||
					pendingIt == _state.pendingGroups.end() ||
					!pendingIt->second ||
					pendingIt->second->descriptor.groupRevision != ready.groupRevision ||
					!IsPreparedLive(ready)) {
					++_state.stats.staleGroupsDropped;
					continue;
				}
				if (!_state.readyGroups.insert(ready.groupID).second) continue;
				pendingIt->second->stage.store(StaticGroupLifecycleStage::Ready,
					std::memory_order_release);
				const auto ticket = _state.nextPublishTicketID++;
				_state.readyGroupTickets.insert_or_assign(ready.groupID, ticket);
				const auto preparedCost = StaticImportPreparedRangeCost(
					artifact->result.transactionBuild.prepared,
					ready.firstBuildGroup, ready.submittedGroupCount);
				_state.preparedBytesByPublishTicket.insert_or_assign(
					ticket, preparedCost.bytes);
				_state.preparedUnpublishedBytes += preparedCost.bytes;
				publishTickets.emplace(ready.groupID, ticket);
				++_state.stats.groupsPrepared;
				if (auto* requests = _shared->hasSceneIngestionServices
					? _shared->sceneIngestionServices.execution.stateRequests : nullptr;
					requests && requests->TraceActive()) {
					requests->TraceEvent(
						br::render::AsyncStateGraphTraceEventID::StaticGroupPrepared,
						{ br::render::ArtifactKind::StaticGroup, ready.groupID, 0 },
						token->revision, 0,
						{ { ready.placementCount, artifact->result.buildUs,
							artifact->result.prepareUs } });
				}
			}
			}
			if (!publishTickets.empty()) {
				BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::AdmitPreparedPackets::QueueAssembly");
				StaticGroupAssemblyJob assemblyJob{
					.snapshot = std::move(snapshot), .version = std::move(exactVersion),
					.hostLivenessGeneration = currentGeneration,
					.publishTickets = std::move(publishTickets) };
				if (!_bus->staticImportGroupAssemblyJobs.TryPush(std::move(assemblyJob))) {
					for (const auto& [groupID, _] : assemblyJob.publishTickets) {
						_state.readyGroups.erase(groupID);
						if (const auto ticket = _state.readyGroupTickets.find(groupID);
							ticket != _state.readyGroupTickets.end()) {
							ReleasePreparedTicket(ticket->second);
							_state.readyGroupTickets.erase(ticket);
						}
						(void)QueueGroupIfRunnable(groupID);
					}
				} else {
					++assemblyJobs;
				}
			}
			_state.stats.groupBuildUs += artifact->result.buildUs;
			_state.stats.objectPlanPrepareUs += artifact->result.prepareUs;
		}
		{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::AdmitPreparedPackets::DispatchWork");
		if (assemblyJobs != 0) {
			_shared->staticImportWorkScheduler.Publish(
				StaticImportWorkSource::GroupAssembly, assemblyJobs);
		}
		if (!releasedGroupArtifacts.empty()) {
			for (auto& key : releasedGroupArtifacts)
				(void)_bus->staticImportGroupArtifactReleaseJobs.TryPush(std::move(key));
			_shared->staticImportWorkScheduler.Signal(
				StaticImportWorkSource::GroupArtifactRelease);
		}
		if (assemblyJobs != 0 || !releasedGroupArtifacts.empty())
			_drains->ScheduleWorkerDrains();
		}
		return true;
	}

	bool StaticImportCoordinator::DrainMaterializedValidationRequests()
	{
		std::vector<MaterializedDirectStaticImportBatch> requests;
		_bus->staticImportMaterializedValidationRequests.Drain(
			requests,
			static_cast<std::size_t>(_settings->maxMaterializedValidationDrainPerPass));
		if (requests.empty()) {
			return false;
		}

		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::DrainMaterializedValidationRequests");
		BT_PLOT("SARP.StaticDirect.MaterializedValidationRequests", static_cast<int64_t>(requests.size()));
		std::size_t publishDecisions = 0;
		std::size_t cancelDecisions = 0;
		std::size_t validatedGroups = 0;
		std::size_t rejectedGroups = 0;
		const auto currentGeneration = _importState->staticImportHostLivenessGeneration.load(std::memory_order_acquire);

		for (auto& item : requests) {
			StaticImportMaterializedPublishDecision decision;
			decision.item = std::move(item);
			decision.hostLivenessGeneration = currentGeneration;
			decision.livenessEpoch = _state.livenessEpoch;
			decision.cost = decision.item.batch.transactionCost;

			bool valid = decision.item.batch.publishTicketID != 0 &&
				!decision.item.batch.imports.empty();
			const auto ackForTicket = [&decision](std::uint64_t ticketID)
				-> StaticImportGroupAck& {
				auto found = std::ranges::find(
					decision.acks, ticketID, &StaticImportGroupAck::ticketID);
				if (found != decision.acks.end()) return *found;
				auto& ack = decision.acks.emplace_back();
				ack.ticketID = ticketID;
				return ack;
			};

			for (const auto& prepared : decision.item.batch.imports) {
				++validatedGroups;
				const bool desired = IsPreparedLive(prepared);
				bool groupValid = false;
				bool ready = false;
				bool ticketMatches = false;
				if (prepared.hostOwner) {
					groupValid = prepared.hostOwner->IsHostImportCurrent(prepared.hostPayload);
				} else {
					const auto pendingIt = _state.pendingGroups.find(prepared.groupID);
					const bool pending = pendingIt != _state.pendingGroups.end();
					ready = _state.readyGroups.contains(prepared.groupID);
					const auto ticketIt = _state.readyGroupTickets.find(prepared.groupID);
					ticketMatches = ticketIt != _state.readyGroupTickets.end() &&
						ticketIt->second == prepared.admissionTicketID;
					groupValid = pending &&
						desired &&
						ready &&
						ticketMatches &&
						pendingIt->second &&
						prepared.groupRevision == pendingIt->second->descriptor.groupRevision;
				}
				if (!groupValid) {
					valid = false;
					++rejectedGroups;
				}
				if (!prepared.hostOwner && desired && ready && ticketMatches) {
					ackForTicket(prepared.admissionTicketID).requeue.push_back(
						prepared.groupID);
				} else if (!prepared.hostOwner) {
					ackForTicket(prepared.admissionTicketID).dropped.push_back(
						prepared.groupID);
				}
			}

			decision.kind = valid
				? StaticImportMaterializedDecisionKind::Publish
				: StaticImportMaterializedDecisionKind::Cancel;
			if (valid) {
				// ObjectManager now owns the exact materialized allocations.  Keep only
				// any publication-cut component reserved until the GPU-ready scene cut;
				// cancellation still releases that remainder with the lifecycle record.
				for (const auto& prepared : decision.item.batch.imports) {
					if (prepared.hostOwner) continue;
					TransferPreparedTicketToMaterialized(
						prepared.admissionTicketID);
					const auto pending = _state.pendingGroups.find(prepared.groupID);
					if (pending == _state.pendingGroups.end() || !pending->second ||
						!pending->second->capacityReservation) continue;
					const auto remaining = pending->second->capacityReservation->ReservedCost();
					pending->second->capacityReservation->ReleaseComponents({
						.preparedBytes = remaining.preparedBytes,
						.drawRecords = remaining.drawRecords,
						.activeIndices = remaining.activeIndices,
						.uploadBytes = remaining.uploadBytes });
				}
				decision.acks.clear();
				++publishDecisions;
			} else {
				++cancelDecisions;
			}
			if (auto* graphRequests = _shared->hasSceneIngestionServices
				? _shared->sceneIngestionServices.execution.stateRequests : nullptr;
				graphRequests && graphRequests->TraceActive()) {
				for (const auto& prepared : decision.item.batch.imports) {
					graphRequests->TraceEvent(br::render::AsyncStateGraphTraceEventID::StaticGroupValidated,
						{ br::render::ArtifactKind::StaticGroup, prepared.groupID, 0 },
						prepared.generation, 0,
						{ { decision.item.batch.publishTicketID, valid } });
				}
			}
			(void)_drains->PushStreaming(
				_bus->staticImportMaterializedPublishDecisions, std::move(decision));
		}

		BT_PLOT("SARP.StaticDirect.MaterializedPublishDecisions", static_cast<int64_t>(publishDecisions));
		BT_PLOT("SARP.StaticDirect.MaterializedCancelDecisions", static_cast<int64_t>(cancelDecisions));
		BT_PLOT("SARP.StaticImportCoordinator.PublishValidationGroups", static_cast<int64_t>(validatedGroups));
		BT_PLOT("SARP.StaticImportCoordinator.PublishValidationRejectedGroups", static_cast<int64_t>(rejectedGroups));
		return true;
	}

	bool StaticImportCoordinator::ScheduleGroups()
	{
		if (_state.pendingGroupQueue.empty()) {
			return false;
		}
		auto* requests = _shared->hasSceneIngestionServices
			? _shared->sceneIngestionServices.execution.stateRequests : nullptr;
		if (!requests || !_importState->staticGroupProducerRegistered) return false;

		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::ScheduleGroups");
		const auto explicitCreditLimit =
			_settings->preparationCreditLimit;
		const bool compatibilityCredits = explicitCreditLimit != 0;
		const auto creditLimit = static_cast<std::uint64_t>(explicitCreditLimit);
		if (compatibilityCredits && _state.activePreparationCredits >= creditLimit) {
			BT_PLOT("SARP.StaticImportCoordinator.AdmissionStoppedCredits", int64_t{ 1 });
			return false;
		}
		const auto preparedByteCeiling = static_cast<std::uint64_t>(
			_settings->preparedUnpublishedByteCeiling);
		if (_state.materializedUnpublishedBytes >= preparedByteCeiling) {
			BT_PLOT("SARP.StaticImportCoordinator.AdmissionStoppedMaterializedBytes", int64_t{ 1 });
			BT_PLOT("SARP.StaticImportCoordinator.MaterializedUnpublishedBytes",
				static_cast<int64_t>(_state.materializedUnpublishedBytes));
			return false;
		}
		if (_state.preparedUnpublishedBytes >= preparedByteCeiling) {
			BT_PLOT("SARP.StaticImportCoordinator.AdmissionStoppedPreparedBytes", int64_t{ 1 });
			BT_PLOT("SARP.StaticImportCoordinator.PreparedUnpublishedBytes",
				static_cast<int64_t>(_state.preparedUnpublishedBytes));
			return false;
		}

		struct PendingSubmission
		{
			std::uint64_t packetID{ 0 };
			std::uint64_t credits{ 0 };
			std::vector<std::uint64_t> groupIDs;
			std::vector<std::uint64_t> revisions;
			std::vector<std::uint64_t> residencyGenerations;
			std::vector<std::uint64_t> placementCounts;
		};
		std::vector<PendingSubmission> submissions;
		std::vector<br::render::ArtifactIntent> intents;
		const auto availableCredits = compatibilityCredits
			? creditLimit - _state.activePreparationCredits
			: (std::numeric_limits<std::uint64_t>::max)();
		constexpr std::size_t maxSubmissionsPerMutation = 128;
		submissions.reserve(compatibilityCredits
			? static_cast<std::size_t>(availableCredits) : maxSubmissionsPerMutation);
		intents.reserve(submissions.capacity());
		const auto hardMaxPacketGroups = static_cast<std::size_t>(
			_settings->preparationPacketGroups);
		const auto targetPacketCpuNanoseconds = static_cast<std::uint64_t>(
			_settings->preparationPacketTargetUs) * 1000u;
		// Dependency discovery can make a cold packet look expensive even though
		// most of that work immediately blocks into independent continuations. Do
		// not let that transient cost recreate one-artifact-per-group scheduling.
		const auto minimumPacketGroups = (std::min<std::size_t>)(
			32u, hardMaxPacketGroups);
		const auto maxPacketGroups = (std::clamp<std::size_t>)(
			static_cast<std::size_t>(targetPacketCpuNanoseconds /
				(std::max<std::uint64_t>)(1u, _state.preparationNanosecondsPerGroup)),
			minimumPacketGroups, hardMaxPacketGroups);
		const auto maxPacketPlacements = static_cast<std::uint64_t>(
			_settings->preparationPacketPlacements);
		const auto maxPacketBytes = static_cast<std::uint64_t>(
			_settings->preparationPacketBytes);
		std::uint64_t plannedCredits = 0;
		bool capacityBlocked = false;
		std::size_t capacityBlockedGroupsInspected = 0;
		const auto admissionGroupsAtStart = _state.pendingGroupQueue.size();
		if (_state.pendingGroupSortedPrefix == 0)
			_state.pendingGroupSortedPrefix = _state.pendingGroupQueue.size();
		{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::ScheduleGroups::BuildPackets");
		while (!_shared->staticImportServiceStop.load(std::memory_order_acquire) &&
			!_state.pendingGroupQueue.empty() &&
			_state.pendingGroupSortedPrefix != 0 &&
			(!compatibilityCredits || plannedCredits < availableCredits) &&
			submissions.size() < maxSubmissionsPerMutation) {
			auto input = std::make_shared<StaticGroupArtifactBuildInput>();
			input->job.inputs.reserve(maxPacketGroups);
			input->intentTokens.reserve(maxPacketGroups);
			std::vector<br::render::ArtifactRequirement> variantRequirements;
			variantRequirements.reserve(maxPacketGroups);
			input->packetID = _state.nextPreparationPacketID++;
			input->job.generation = _state.hostLivenessGeneration;
			input->job.templateRefs = _state.templateSnapshot;
			PendingSubmission submission;
			submission.groupIDs.reserve(maxPacketGroups);
			submission.revisions.reserve(maxPacketGroups);
			submission.residencyGenerations.reserve(maxPacketGroups);
			submission.placementCounts.reserve(maxPacketGroups);
			submission.packetID = input->packetID;
			std::uint64_t packetPlacements = 0;
			std::uint64_t packetBytes = 0;
			std::uint64_t fingerprint = input->packetID ^ _state.hostLivenessGeneration;
			std::optional<std::uint64_t> packetBatchKey;

			while (!_state.pendingGroupQueue.empty() &&
				_state.pendingGroupSortedPrefix != 0 &&
				input->job.inputs.size() < maxPacketGroups) {
				const auto groupID = _state.pendingGroupQueue.front();
				auto groupIt = _state.pendingGroups.find(groupID);
				if (groupIt == _state.pendingGroups.end() || _state.readyGroups.contains(groupID)) {
					_state.pendingGroupQueue.pop_front();
					_state.pendingGroupSortedPrefix -= (std::min<std::size_t>)(
						_state.pendingGroupSortedPrefix, 1u);
					_state.pendingQueued.erase(groupID);
					continue;
				}
				if (!groupIt->second ||
					!IsGroupLive(*groupIt->second)) {
					_state.pendingGroupQueue.pop_front();
					_state.pendingGroupSortedPrefix -= (std::min<std::size_t>)(
						_state.pendingGroupSortedPrefix, 1u);
					_state.pendingQueued.erase(groupID);
					(void)RemoveGroup(groupID);
					++_state.stats.staleGroupsDropped;
					continue;
				}
				auto& descriptor = groupIt->second->descriptor;
				if (packetBatchKey && *packetBatchKey != descriptor.batchKey) break;
				packetBatchKey = descriptor.batchKey;
				const auto variantAddress = StaticVariantArtifactAddress(
					descriptor, _shared->staticSceneRenderSettings);
				const auto fallbackBytes = static_cast<std::uint64_t>(descriptor.placementCount) *
					(sizeof(DirectX::XMMATRIX) + sizeof(std::uint32_t));
				const auto estimatedBytes = descriptor.recipeImportCost.preparedBytes != 0
					? descriptor.recipeImportCost.preparedBytes : fallbackBytes;
				const bool exceeds = !input->job.inputs.empty() &&
					(packetPlacements + descriptor.placementCount > maxPacketPlacements ||
					 packetBytes + estimatedBytes > maxPacketBytes);
				if (exceeds) break;
				if (!compatibilityCredits && !groupIt->second->capacityReservation) {
					const auto drawRecordEstimate = [&] {
						if (descriptor.recipeImportCost.drawRecords != 0)
							return descriptor.recipeImportCost.drawRecords;
						if (const auto estimate = _state.capacityHintDrawRecordsByGroup.find(groupID);
							estimate != _state.capacityHintDrawRecordsByGroup.end()) return estimate->second;
						return static_cast<std::uint64_t>(descriptor.placementCount);
					}();
					auto reservation = _capacity->TryReserve({
						.preparedBytes = (std::max<std::uint64_t>)(estimatedBytes, 1u),
						.drawRecords = drawRecordEstimate,
						.activeIndices = descriptor.recipeImportCost.activeInsertIndices != 0
							? descriptor.recipeImportCost.activeInsertIndices : drawRecordEstimate,
						.uploadBytes = descriptor.recipeImportCost.uploadBytes != 0
							? descriptor.recipeImportCost.uploadBytes : estimatedBytes });
					if (!reservation) {
						capacityBlocked = true;
						break;
					}
					groupIt->second->capacityReservation.emplace(std::move(*reservation));
				}
				const auto& variantState = _state.variantStates.at(groupIt->second->countedVariant);
				auto variant = _state.variantArtifactVersions.find(variantAddress);
				if (variant == _state.variantArtifactVersions.end()) {
					const auto variantFingerprint = StaticVariantFingerprint(
						descriptor, _shared->staticSceneRenderSettings);
					auto variantInput = std::make_shared<StaticVariantArtifactInput>();
					variantInput->gateID = StaticVariantGateID(variantAddress);
					variantInput->fingerprint = variantFingerprint;
					variantInput->generation = _state.hostLivenessGeneration;
					variantInput->representative = groupIt->second;
					variantInput->hold = variantState.hold;
					variantInput->assetRoot = variantState.assetRoot;
					auto requested = requests->Request(variantAddress, _state.artifactRequestRevision, {},
						br::render::ArtifactPayload::Make<StaticVariantArtifactInput>(
							std::move(variantInput)), variantFingerprint);
					if (!requested) {
						capacityBlocked = true;
						break;
					}
					variant = _state.variantArtifactVersions.emplace(
						variantAddress, requested.Handle()).first;
				}
				if (std::ranges::none_of(variantRequirements,
						[&](const auto& requirement) {
							return requirement.key == variantAddress;
						})) {
					variantRequirements.push_back(br::render::Exact(
						variant->second, br::render::ArtifactReadiness::CpuReady));
				}
				_state.pendingGroupQueue.pop_front();
				_state.pendingGroupSortedPrefix -= (std::min<std::size_t>)(
					_state.pendingGroupSortedPrefix, 1u);
				_state.pendingQueued.erase(groupID);
				packetPlacements += descriptor.placementCount;
				packetBytes += estimatedBytes;
				const auto revision = ++_state.groupArtifactRevisions[groupID];
				groupIt->second->intentRevision.store(revision,
					std::memory_order_release);
				groupIt->second->stage.store(StaticGroupLifecycleStage::Preparing,
					std::memory_order_release);
				if (auto previous = _state.groupIntentTokens.find(groupID);
					previous != _state.groupIntentTokens.end())
					previous->second->valid.store(false, std::memory_order_release);
				auto token = std::make_shared<StaticGroupIntentToken>();
				token->groupID = groupID;
				token->batchKey = descriptor.batchKey;
				token->groupRevision = descriptor.groupRevision;
				token->residencyEpoch = descriptor.residencyGeneration;
				token->revision = revision;
				_state.groupIntentTokens.insert_or_assign(groupID, token);
				input->intentTokens.push_back(token);
				std::shared_ptr<const StaticGroupPreparationCheckpoint> checkpoint;
				if (auto saved = _state.groupCheckpoints.find(groupID);
					saved != _state.groupCheckpoints.end()) {
					checkpoint = saved->second;
				}
				input->job.inputs.push_back(DirectStaticPrepareInput{
					.groupID = groupID, .record = groupIt->second,
					.checkpoint = std::move(checkpoint), .assetRoot = variantState.assetRoot });
				submission.groupIDs.push_back(groupID);
				submission.revisions.push_back(revision);
				submission.residencyGenerations.push_back(descriptor.residencyGeneration);
				submission.placementCounts.push_back(descriptor.placementCount);
				fingerprint ^= groupID + revision + descriptor.materialVariant.hash +
					0x9e3779b97f4a7c15ull + (fingerprint << 6u) + (fingerprint >> 2u);
			}
			if (input->job.inputs.empty()) {
				if (capacityBlocked) {
					// A temporarily unreservable group must not become a
					// variant-sorted head-of-line barrier. Rotate it behind the
					// other admission candidates and inspect each initial member
					// at most once in this mutation. The broker's release callback
					// will wake a subsequent pass when capacity actually changes.
					const auto blockedGroupID = _state.pendingGroupQueue.front();
					_state.pendingGroupQueue.pop_front();
					_state.pendingGroupSortedPrefix -= (std::min<std::size_t>)(
						_state.pendingGroupSortedPrefix, 1u);
					_state.pendingGroupQueue.push_back(blockedGroupID);
					++capacityBlockedGroupsInspected;
					capacityBlocked = false;
					if (capacityBlockedGroupsInspected >= admissionGroupsAtStart) break;
					continue;
				}
				continue;
			}
			const auto divideRoundUp = [](std::uint64_t value, std::uint64_t unit) {
				return (value + unit - 1u) / unit;
			};
			submission.credits = (std::max)({ std::uint64_t{ 1 },
				divideRoundUp(input->job.inputs.size(), maxPacketGroups),
				divideRoundUp(packetPlacements, maxPacketPlacements),
				divideRoundUp(packetBytes, maxPacketBytes) });
			if (compatibilityCredits && plannedCredits != 0 &&
				plannedCredits + submission.credits > availableCredits) {
				for (auto it = submission.groupIDs.rbegin(); it != submission.groupIDs.rend(); ++it) {
					_state.pendingQueued.insert(*it);
					_state.pendingGroupQueue.push_front(*it);
					++_state.pendingGroupSortedPrefix;
					_state.groupIntentTokens[*it]->valid.store(false, std::memory_order_release);
				}
				break;
			}
			if (compatibilityCredits) plannedCredits += submission.credits;
			BT_PLOT("SARP.StaticImportCoordinator.PacketGroups", static_cast<int64_t>(submission.groupIDs.size()));
			BT_PLOT("SARP.StaticImportCoordinator.PacketPlacements", static_cast<int64_t>(packetPlacements));
			BT_PLOT("SARP.StaticImportCoordinator.PacketEstimatedBytes", static_cast<int64_t>(packetBytes));
			BT_PLOT("SARP.StaticImportCoordinator.PacketCredits", static_cast<int64_t>(submission.credits));
			BT_PLOT("SARP.StaticImportCoordinator.PacketTargetGroups",
				static_cast<int64_t>(maxPacketGroups));
			intents.push_back({
				{ br::render::ArtifactKind::StaticGroup, input->packetID, 0 }, 1,
				std::move(variantRequirements),
				br::render::ArtifactPayload::Make<StaticGroupArtifactBuildInput>(std::move(input)),
				fingerprint == 0 ? 1u : fingerprint });
			submissions.push_back(std::move(submission));
		}
		}
		if (intents.empty()) return false;

		std::vector<br::render::ArtifactRequestResult> results;
		{
			BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::ScheduleGroups::SubmitBatch");
			results = requests->SubmitLatestBatch(std::move(intents));
		}
		std::size_t jobsSubmitted = 0;
		{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::ScheduleGroups::RecordSubmissions");
		for (std::size_t index = 0; index < submissions.size(); ++index) {
			const auto& submission = submissions[index];
			if (index >= results.size() || !results[index]) {
				for (const auto groupID : submission.groupIDs)
					(void)QueueGroupIfRunnable(groupID);
				continue;
			}
			_state.packetArtifactVersions.insert_or_assign(
				submission.packetID, results[index].Handle());
			_state.packetLiveMemberCounts.insert_or_assign(
				submission.packetID, submission.groupIDs.size());
			if (compatibilityCredits) {
				_state.packetPreparationCredits.insert_or_assign(
					submission.packetID, submission.credits);
				_state.activePreparationCredits += submission.credits;
			}
			for (std::size_t member = 0; member < submission.groupIDs.size(); ++member) {
				const auto groupID = submission.groupIDs[member];
				_state.groupPacketIDs.insert_or_assign(groupID, submission.packetID);
				if (_settings->letGoOfUnusedRoots) NotePacketOfVariant(_state.pendingGroups.at(groupID)->countedVariant, submission.packetID);
				_state.groupCheckpoints.erase(groupID);
				_state.workerInFlightGroups.insert(groupID);
				_state.producerActiveGroups.insert(groupID);
				_state.pendingGroupLastTransition[groupID] = "graph_packet_submitted";
				if (requests->TraceActive()) {
					requests->TraceEvent(br::render::AsyncStateGraphTraceEventID::StaticGroupWorkerSubmitted,
						{ br::render::ArtifactKind::StaticGroup, groupID, 0 },
						submission.residencyGenerations[member], submission.revisions[member],
						{ { submission.placementCounts[member], submission.groupIDs.size(),
							submission.packetID } });
				}
			}
			jobsSubmitted += submission.groupIDs.size();
		}
		}
		{
		BT_ZONE_SCOPE("SARP::LiveSceneBridge::StaticImportCoordinator::ScheduleGroups::PublishTelemetry");
		BT_PLOT("SARP.StaticImportCoordinator.GroupJobsSubmitted", static_cast<int64_t>(jobsSubmitted));
		BT_PLOT("SARP.StaticImportCoordinator.PacketsSubmitted", static_cast<int64_t>(submissions.size()));
		BT_PLOT("SARP.StaticImportCoordinator.ActivePreparationCredits", static_cast<int64_t>(_state.activePreparationCredits));
		BT_PLOT("SARP.StaticImportCoordinator.PreparedUnpublishedBytes",
			static_cast<int64_t>(_state.preparedUnpublishedBytes));
		BT_PLOT("SARP.StaticImportCoordinator.MaterializedUnpublishedBytes",
			static_cast<int64_t>(_state.materializedUnpublishedBytes));
		BT_PLOT("SARP.StaticImportCoordinator.GroupProducerActive",
			static_cast<int64_t>(_state.producerActiveGroups.size()));
		const auto capacity = _capacity->GetSnapshot();
		BT_PLOT("SARP.StaticImportCapacity.PreparedBytes",
			static_cast<int64_t>(capacity.reserved.preparedBytes));
		BT_PLOT("SARP.StaticImportCapacity.DrawRecords",
			static_cast<int64_t>(capacity.reserved.drawRecords));
		BT_PLOT("SARP.StaticImportCapacity.Reservations",
			static_cast<int64_t>(capacity.reservations));
		BT_PLOT("SARP.StaticImportCapacity.Releases",
			static_cast<int64_t>(capacity.releases));
		BT_PLOT("SARP.StaticImportCapacity.Failed",
			static_cast<int64_t>(capacity.failedCapacity));
		BT_PLOT("SARP.StaticImportCapacity.Blocked", capacityBlocked ? int64_t{ 1 } : int64_t{ 0 });
		BT_PLOT("SARP.StaticImportCapacity.BlockedGroupsInspected",
			static_cast<int64_t>(capacityBlockedGroupsInspected));
		}
		return jobsSubmitted != 0;
	}

	bool StaticImportCoordinator::HasWork() const
	{
		// Internal admission queues are coordinator-owned and have no external
		// producer notification. Omitting them made the next admission slice wait
		// for an already-submitted worker job to finish, coupling discovery latency
		// to preparation time for every four job packets.
		return !_state.pendingGroupQueue.empty() ||
			_importState->staticImportHostLivenessChanged.load(std::memory_order_acquire) ||
			!_bus->staticImportGroupAcks.Empty() || !_bus->staticTransactionReadyEvents.Empty() ||
			!_bus->staticScenePageReadyEvents.Empty() ||
			!_bus->staticSceneRootPublishedEvents.Empty() ||
			HasPendingGroupChanges() ||
			!_bus->staticGroupSuspensionRequests.Empty() ||
			_shared->graphCompletions->StaticGroupCount() != 0 || !_bus->staticImportAssetPublishResults.Empty() ||
			!_bus->staticImportMaterialVariantResults.Empty() || !_bus->staticImportShaderVariantResults.Empty() ||
			std::ranges::any_of(_extensions, [](const auto* extension) { return extension->HasCoordinatorResults(); }) ||
			!_bus->staticImportMaterializedValidationRequests.Empty() || !_bus->staticImportTemplateRefsPublished.Empty();
	}

	bool StaticImportCoordinator::DrainStaticGroupSuspensionRequests()
	{
		std::vector<StaticGroupSuspensionRequest> requests;
		_bus->staticGroupSuspensionRequests.Drain(requests, 64);
		if (requests.empty()) return false;
		for (auto& request : requests) {
			_state.producerActiveGroups.erase(request.groupID);
			auto pendingIt = _state.pendingGroups.find(request.groupID);
			const auto revisionIt = _state.groupArtifactRevisions.find(request.groupID);
			if (!request.externalGraphGate && (pendingIt == _state.pendingGroups.end() ||
				revisionIt == _state.groupArtifactRevisions.end() ||
				revisionIt->second != request.revision ||
				(!pendingIt->second ||
				 !IsGroupLive(*pendingIt->second)))) {
				if (_importState->staticGroupSuspensionNotifier) _importState->staticGroupSuspensionNotifier(request.identity);
				continue;
			}
			StaticVariantHold* hold = nullptr;
			if (request.externalGraphGate && _settings->letGoOfUnusedRoots) {
				// A build of a version that was released must not take the place of the version that is wanted now.
				const auto variant = _state.variantStates.find(request.groupID);
				const auto current = variant == _state.variantStates.end()
					? _state.variantArtifactVersions.end() : _state.variantArtifactVersions.find(variant->second.address);
				if (current == _state.variantArtifactVersions.end() || current->second.version.revision != request.revision) {
					if (_importState->staticGroupSuspensionNotifier) _importState->staticGroupSuspensionNotifier(request.identity);
					continue;
				}
				hold = variant->second.hold.get();
			}
			ClearGroupBlockers(request.groupID);
			StaticGroupSuspensionState suspension{
				.revision = request.revision,
				.identity = request.identity
			};
			bool failed = false;
			for (auto& dependency : request.dependencies) {
				if (IsDependencyResolved(dependency)) {
					HoldResolvedTemplate(dependency, hold);
					continue;
				}
				if (IsDependencyFailed(dependency)) {
					failed = true;
					continue;
				}
				suspension.remaining.insert(dependency.key);
				_state.graphDependencyWaiters[dependency.key].insert(request.groupID);
				(void)SubmitDependencyRequest(std::move(dependency));
			}
			if (failed || suspension.remaining.empty()) {
				for (const auto& key : suspension.remaining) {
					auto waitersIt = _state.graphDependencyWaiters.find(key);
					if (waitersIt == _state.graphDependencyWaiters.end()) continue;
					waitersIt->second.erase(request.groupID);
					if (waitersIt->second.empty()) _state.graphDependencyWaiters.erase(waitersIt);
				}
				if (_importState->staticGroupSuspensionNotifier) _importState->staticGroupSuspensionNotifier(request.identity);
			} else {
				_state.groupSuspensions.insert_or_assign(request.groupID, std::move(suspension));
			}
		}
		return true;
	}

	bool StaticImportCoordinator::HasReadyWork() const
	{
		if (!_state.packetsOfReleasedVariants.empty()) return true;
		// Exclude coordinator-owned admission backlogs. Those can remain
		// non-empty while bounded worker queues are saturated; treating them as
		// an immediate wake source spins the serialized control domain until a
		// worker frees capacity. Completion queues, group changes and host liveness
		// changes are true readiness notifications and should still wake without delay.
		return _importState->staticImportHostLivenessChanged.load(std::memory_order_acquire) ||
			!_bus->staticImportGroupAcks.Empty() || !_bus->staticTransactionReadyEvents.Empty() ||
			!_bus->staticScenePageReadyEvents.Empty() ||
			!_bus->staticSceneRootPublishedEvents.Empty() ||
			HasPendingGroupChanges() ||
			!_bus->staticGroupSuspensionRequests.Empty() ||
			_shared->graphCompletions->StaticGroupCount() != 0 || !_bus->staticImportAssetPublishResults.Empty() ||
			!_bus->staticImportMaterialVariantResults.Empty() || !_bus->staticImportShaderVariantResults.Empty() ||
			std::ranges::any_of(_extensions, [](const auto* extension) { return extension->HasCoordinatorResults(); }) ||
			!_bus->staticImportMaterializedValidationRequests.Empty() || !_bus->staticImportTemplateRefsPublished.Empty();
	}

}
