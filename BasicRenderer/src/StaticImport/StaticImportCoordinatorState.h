#pragma once

// The coordinator's own state: the groups it tracks, the graph ownership
// it publishes from, its dependency waiters and template references. Only the
// coordinator reads or writes it, on the coordinator thread.

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <BasicRenderer/StaticImport/Advanced/StaticImportMessages.h>

#include "StaticImport/StaticTransactionUses.h"

namespace br::staticimport
{
	// A group in the coordinator's desired set: the revision of its current add
	// and the batch key it was added under.
	struct StaticDesiredGroup
	{
		std::uint64_t revision{ 0 };
		std::uint64_t batchKey{ 0 };
	};

	struct StaticImportCoordinatorState
	{
		StaticImportCoordinatorState()
		{
			templateRefs = std::make_shared<StaticTemplateRefMap>();
			templateSnapshot = templateRefs;
		}

		StaticImportServiceStats stats;
		// The flat group intake (ApplyGroupChanges): every placed group that is
		// wanted, at its current revision. Host-resident groups keep their extension
		// liveness and are not listed. Mirrored to staticDesiredGroupRevisions.
		std::unordered_map<std::uint64_t, StaticDesiredGroup> desiredGroups;
		// The next group revision. One counter for every id keeps each id's revisions
		// strictly increasing across adds and removals without remembering removed ids.
		std::uint64_t nextGroupRevision{ 1 };
		std::unordered_map<std::uint64_t, std::shared_ptr<StaticGroupLifecycleRecord>> pendingGroups;
		std::deque<std::uint64_t> pendingGroupQueue;
		// The prefix is variant-sorted and can be consumed without repeatedly
		// sorting groups appended by concurrently arriving group changes.
		// Once it is exhausted, the accumulated tail becomes the next cohort.
		std::size_t pendingGroupSortedPrefix{ 0 };
		std::unordered_set<std::uint64_t> pendingQueued;
		std::unordered_set<std::uint64_t> workerInFlightGroups;
		// Groups whose producer invocation is queued or currently executing.
		// Suspended graph versions remain in workerInFlightGroups but release this
		// admission slot so dependency work cannot sit behind an unbounded flood.
		std::unordered_set<std::uint64_t> producerActiveGroups;
		std::unordered_map<std::uint64_t, std::uint64_t> groupArtifactRevisions;
		std::unordered_map<std::uint64_t, br::render::ArtifactVersionHandle> packetArtifactVersions;
		std::unordered_map<br::render::ArtifactAddress, br::render::ArtifactVersionHandle,
			br::render::ArtifactAddress::Hasher> variantArtifactVersions;
		// Terminal variant failures are durable for their source fingerprint. A
		// large load adds groups concurrently, so additional groups using a
		// failed variant can arrive after its one graph terminal notification.
		std::unordered_set<br::render::ArtifactAddress,
			br::render::ArtifactAddress::Hasher> failedVariantAddresses;
		std::unordered_map<std::uint64_t, std::uint64_t> groupPacketIDs;
		std::unordered_map<std::uint64_t, std::size_t> packetLiveMemberCounts;
		std::unordered_map<std::uint64_t, std::uint64_t> packetPreparationCredits;
		std::uint64_t activePreparationCredits{ 0 };
		std::unordered_map<std::uint64_t, std::uint64_t> preparedBytesByPublishTicket;
		std::uint64_t preparedUnpublishedBytes{ 0 };
		std::unordered_map<std::uint64_t, std::uint64_t> materializedBytesByPublishTicket;
		std::uint64_t materializedUnpublishedBytes{ 0 };
		std::unordered_map<std::uint64_t, std::shared_ptr<StaticGroupIntentToken>> groupIntentTokens;
		std::unordered_map<std::uint64_t, std::shared_ptr<const StaticGroupPreparationCheckpoint>> groupCheckpoints;
		std::unordered_map<std::uint64_t, StaticGroupSuspensionState> groupSuspensions;
		std::unordered_map<StaticImportDependencyKey, std::unordered_set<std::uint64_t>,
			StaticImportDependencyKeyHash> graphDependencyWaiters;
		std::unordered_map<std::uint64_t, std::string_view> pendingGroupLastTransition;
		std::unordered_set<std::uint64_t> readyGroups;
		std::unordered_map<std::uint64_t, std::uint64_t> readyGroupTickets;
		// Authoritative graph ownership for groups accepted by the bridge. This
		// is active publication state, not a migration/shadow copy: removals,
		// placement convergence and StaticScene roots are derived from it.
		std::unordered_set<std::uint64_t> graphOwnedActiveGroups;
		std::unordered_map<std::uint64_t, br::render::ArtifactVersionID> graphOwnedGroupVersions;
		// Counts the entries of graphOwnedGroupVersions, and the ready events that still hand groups out.
		StaticTransactionUses graphOwnedTransactionUses;
		std::unordered_map<std::uint64_t, std::uint64_t> graphOwnedGroupPlacementCounts;
		// The group revision each accepted group was published from.
		std::unordered_map<std::uint64_t, std::uint64_t> graphOwnedGroupRevisions;
		std::array<std::unordered_map<std::uint64_t, br::render::ArtifactVersionID>,
			br::render::kStaticScenePageCount> graphOwnedPageOwners;
		std::array<std::unordered_map<std::uint64_t, br::render::ArtifactVersionID>,
			br::render::kStaticScenePageCount> graphOwnedPendingPageOwners;
		std::array<std::unordered_set<std::uint64_t>,
			br::render::kStaticScenePageCount> graphOwnedPendingPageRemovals;
		std::array<std::uint64_t, br::render::kStaticScenePageCount> graphOwnedPageRevisions{};
		std::array<br::render::ArtifactVersionHandle,
			br::render::kStaticScenePageCount> graphOwnedDesiredPages{};
		std::array<br::render::ArtifactSnapshot,
			br::render::kStaticScenePageCount> graphOwnedReadyPages{};
		std::array<br::render::ArtifactAwaiter,
			br::render::kStaticScenePageCount> graphOwnedPageAwaiters{};
		std::array<br::render::ArtifactVersionID,
			br::render::kStaticScenePageCount> graphOwnedPublishedPages{};
		std::shared_ptr<const br::render::PublishedStaticSceneState> graphOwnedPublishedScene;
		std::unordered_set<std::uint32_t> graphOwnedDirtyPages;
		std::uint64_t graphOwnedDesiredPlacementCount{ 0 };
		std::uint64_t graphOwnedDesiredGroupDigest{ 0 };
		std::uint64_t graphOwnedSceneRevision{ 0 };
		std::uint64_t graphOwnedLastSceneFingerprint{ 0 };
		// Geometry mutation sequence covered by the last submitted scene cut.
		std::uint64_t graphOwnedLastSceneGeometryCoverage{ 0 };
		br::render::ArtifactVersionHandle graphOwnedSceneInFlight{};
		br::render::ArtifactAwaiter graphOwnedSceneAwaiter;
		std::size_t graphOwnedLastSceneGroupCount{ 0 };
		std::size_t graphOwnedMembershipChangesSinceCheckpoint{ 0 };
		std::chrono::steady_clock::time_point graphOwnedDirtySince{};
		// The next time a scene cut may be retried because the draw records need more geometry than the last scene covers.
		std::chrono::steady_clock::time_point graphOwnedGeometryRetryAt{};
		// The next look for a stalled publication, and since when each unfinished state has lasted.
		std::chrono::steady_clock::time_point graphOwnedPublicationCheckAt{};
		std::chrono::steady_clock::time_point graphOwnedLastSceneDiagnostic{};
		std::chrono::steady_clock::time_point graphOwnedSceneInFlightSince{};
		// The renderer's publication frame at which the cut in flight was first seen ready to publish.
		std::optional<std::uint64_t> graphOwnedSceneReadyFrame;
		std::chrono::steady_clock::time_point graphOwnedNoPagesSince{};
		std::chrono::steady_clock::time_point graphOwnedBlockedSuccessorSince{};
		std::chrono::steady_clock::time_point graphOwnedUnchangedDirtyCutSince{};
		std::uint64_t nextPublishTicketID{ 1 };
		std::uint64_t nextPreparationPacketID{ 1 };
		// Updated from completed preparation packets. The initial estimate targets
		// 32 groups per millisecond and converges without a tuning-only worker cap.
		std::uint64_t preparationNanosecondsPerGroup{ 31'250 };
		std::unordered_map<std::uint64_t, std::uint64_t> capacityHintDrawRecordsByGroup;
		std::unordered_set<std::uint64_t> capacityHintCountedGroups;
		std::uint64_t capacityHintTransformRows{ 0 };
		std::uint64_t capacityHintDrawRecords{ 0 };
		std::uint64_t livenessEpoch{ 1 };
		std::uint64_t observedAssetReadinessGeneration{ 0 };
		// One extension's host keys blocked on dependencies (the host key hooks).
		struct HostKeyBlocks
		{
			std::unordered_map<std::uint64_t, std::unordered_set<StaticImportDependencyKey, StaticImportDependencyKeyHash>> blockedKeys;
			std::unordered_map<StaticImportDependencyKey, std::unordered_set<std::uint64_t>, StaticImportDependencyKeyHash> dependencyWaiters;
			// Of the blocked keys: what arrives for them goes in here.
			std::unordered_map<std::uint64_t, std::shared_ptr<StaticVariantHold>> holds;
		};
		// Indexed like the registered extensions.
		std::vector<HostKeyBlocks> hostKeyBlocks;
		std::unordered_map<StaticImportDependencyKey, StaticImportDependencyRequest, StaticImportDependencyKeyHash> pendingDependencyRequests;
		std::unordered_map<StaticImportDependencyKey, DelayedStaticImportDependencyRequest, StaticImportDependencyKeyHash> delayedDependencyRequests;
		// One variant of an asset as the groups use it, by StaticVariantGateID, from its first group until its asset is let go.
		struct StaticVariantState
		{
			std::string modelPath;
			br::staticimport::StaticMaterialVariant variant;
			std::uint64_t overrideHash{ 0 };
			br::render::ArtifactAddress address;
			// Used by every pending group (pendingUse) and by whoever owns a published one.
			std::shared_ptr<br::render::RootRecord> assetRoot;
			br::render::RootHandle pendingUse;
			std::shared_ptr<StaticVariantHold> hold;
			std::size_t pendingGroups{ 0 };
			// The packets that require the variant's current version; some may have ended.
			std::vector<std::uint64_t> packets;
		};
		std::unordered_map<std::uint64_t, StaticVariantState> variantStates;
		// They required a variant version that was released.
		std::vector<std::uint64_t> packetsOfReleasedVariants;
		// How many variantStates name each model: its base asset goes with the last of them.
		std::unordered_map<std::string, std::size_t> variantsByModel;
		struct RegisteredTemplate
		{
			DirectStaticTemplateKey key;
			StaticTemplateRef ref;
		};
		std::unordered_map<const br::render::RootRecord*, RegisteredTemplate> templatesByRoot;
		// Let go of, but still listed in templateRefs until the map is copied next.
		std::vector<DirectStaticTemplateKey> goneTemplateKeys;
		// The revision for new requests of templates and variants. It rises when a finished one is released, so that a request
		// for the same address builds again instead of finding the old result.
		std::uint64_t artifactRequestRevision{ 1 };
		std::shared_ptr<StaticTemplateRefMap> templateRefs;
		StaticTemplateRefSnapshot templateSnapshot;
		std::unordered_set<DirectStaticTemplateKey, DirectStaticTemplateKeyHash> pendingTemplateKeys;
		std::unordered_set<DirectStaticTemplateKey, DirectStaticTemplateKeyHash> failedTemplateKeys;
		std::unordered_map<DirectStaticTemplateKey, br::render::ArtifactVersionHandle,
			DirectStaticTemplateKeyHash> templateArtifactVersions;
		std::unordered_map<DirectStaticTemplateKey, br::render::ArtifactAwaiter,
			DirectStaticTemplateKeyHash> templateArtifactAwaiters;
		std::unordered_set<std::string> pendingAssetPublishKeys;
		std::unordered_set<std::string> pendingMaterialVariantKeys;
		std::unordered_set<std::string> pendingShaderVariantKeys;
		// The host liveness generation the coordinator last took
		// (StaticImportPipelineState::staticImportHostLivenessGeneration); stamped on
		// the work it schedules.
		std::uint64_t hostLivenessGeneration{ 0 };
		std::chrono::steady_clock::time_point lastStatsPublish{};
		std::chrono::steady_clock::time_point lastBlockedHostKeyDiagnostic{};
		std::chrono::steady_clock::time_point lastPendingGroupDiagnostic{};
	};
}
