#include "Scene/Objects/IndirectStateArtifacts.h"

#include <algorithm>
#include <limits>
#include <ranges>

#include <BasicRenderer/Extensions/IndirectCommand.h>
#include "Scene/Objects/ObjectBufferStateArtifacts.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Resources/Buffers/Buffer.h"
#include "Resources/GloballyIndexedResource.h"

namespace br::render {
namespace {

ArtifactBuildResult BuildViewLifetime(const ArtifactBuildContext& context) {
    const auto input = context.input.Get<ViewLifetimeArtifact>();
    if (!input || input->viewID != context.key.primaryID ||
        input->lifetimeRevision != context.revision) {
        return ArtifactBuildResult::Failure("view-lifetime identity/revision mismatch");
    }
    return ArtifactBuildResult::Ready(
        ArtifactPayload::Make<ViewLifetimeArtifact>(input));
}

ArtifactBuildResult BuildIndirectState(const ArtifactBuildContext& context) {
    const auto input = context.input.Get<IndirectStateBuildInput>();
    if (!input) {
        return ArtifactBuildResult::Failure("indirect-state immutable input missing");
    }

    org::Resource::ScopedECSRegistrationSuppression suppressECS;
    auto state = std::make_shared<PublishedIndirectState>();
    auto root = std::make_shared<RendererStateFragmentArtifact>();
    root->kind = PublishedFragmentKind::IndirectWorkloads;
    root->catalogOwnerMask = PublishedFragmentMask(PublishedFragmentKind::IndirectWorkloads) |
        PublishedFragmentMask(PublishedFragmentKind::ActiveDrawLists);
    root->fragment.revision = context.revision;
	// ReadyGate dependencies authorize this build but do not form an exact
	// publication constraint. Keeping the material root in the immutable closure
	// pinned the active manifest to the material revision that happened to be
	// ready when indirect state was built, preventing every later material table
	// from publishing. View lifetimes have the same gate-only semantics. Buffer
	// artifacts remain in the closure because they are exact resource inputs.
	// DrawRecordPage is different from the other ready gates: active-list entries
	// carry generations that must be interpreted with the exact draw-record and
	// visibility-generation snapshot selected for this indirect root. Retain that
	// resolved root in the publication closure so the manifest advances both
	// fragments atomically. BuildManifest keeps historical ready roots available,
	// so a newer desired DrawRecordPage does not invalidate this coherent pair.
	for (const auto& dependency : context.dependencies) {
		if (dependency.key.kind == ArtifactKind::MaterialTable ||
			dependency.key.kind == ArtifactKind::ViewLifetime) continue;
		root->fragment.dependencyClosure.push_back(dependency);
	}

    const auto drawRecords = std::ranges::find_if(context.dependencies,
        [](const ArtifactSnapshot& dependency) {
            return dependency.key.kind == ArtifactKind::DrawRecordPage;
        });
    const auto drawRoot = drawRecords != context.dependencies.end()
        ? drawRecords->payload.Get<RendererStateFragmentArtifact>() : nullptr;
    if (!drawRoot) {
        return ArtifactBuildResult::Failure(
            "indirect workload exact draw-record dependency missing");
    }
    state->drawRecordsRoot = drawRecords->Version();
    const auto visibility = std::ranges::find_if(drawRoot->catalogEntries,
        [](const auto& entry) {
            return entry.first.owner == PublishedFragmentKind::DrawRecords &&
                entry.first.usage == PublishedResourceUsage::ShaderResource &&
                entry.first.variant == kObjectVisibilityGenerationVariant;
        });
    if (visibility == drawRoot->catalogEntries.end() || !visibility->second ||
        visibility->second->empty()) {
        return ArtifactBuildResult::Failure(
            "indirect workload visibility-generation dependency missing");
    }
    state->visibilityGenerations = std::dynamic_pointer_cast<org::GloballyIndexedResource>(
        visibility->second->front());
    if (!state->visibilityGenerations) {
        return ArtifactBuildResult::Failure(
            "indirect workload visibility-generation dependency type mismatch");
    }
    state->visibilityGenerationsSRVIndex =
        state->visibilityGenerations->GetSRVInfo(0).slot.index;
    const auto objectState = drawRoot->fragment.payload.Get<PublishedObjectBufferState>();
    const auto generationVersion = objectState
        ? objectState->FindVersion(kObjectVisibilityGenerationVariant) : nullptr;
    if (!generationVersion) {
        return ArtifactBuildResult::Failure(
            "indirect workload visibility-generation version missing");
    }
    state->visibilityGenerationCount = static_cast<std::uint32_t>((std::min<std::uint64_t>)(
        generationVersion->elementCount, (std::numeric_limits<std::uint32_t>::max)()));
    state->visibilityWriteSequence = generationVersion->writeSequence;

    for (const auto& workload : input->workloads) {
        const auto logicalCount = workload.logicalEntryCount;
        // Not bounded by the number of draw records: a list keeps the entries of removed draws until it is compacted, so it can
        // hold more entries than there are records. Culling skips entries whose record or generation does not match.
        const auto safeCount64 = workload.residentDrawRecordCount == 0u ? 0u
            : (std::min)(static_cast<std::uint64_t>(workload.requestedCount), logicalCount);
        const auto safeCount = static_cast<std::uint32_t>(safeCount64);
        if (safeCount64 < logicalCount) state->activeListsComplete = false;
        if (safeCount == 0) continue;

        // The argument buffers are requested with minimumCapacity: a larger capacity here could not be met by them.
        const auto capacity = (std::max)(workload.minimumCapacity, safeCount);
        const auto dependency = std::ranges::find_if(context.dependencies, [&](const auto& candidate) {
            return candidate.key == workload.activeListArtifactKey;
        });
        if (dependency == context.dependencies.end()) {
            return ArtifactBuildResult::Failure("indirect workload active-list dependency missing");
        }
        const auto dependencyRoot = dependency->payload.Get<RendererStateFragmentArtifact>();
        const auto version = dependencyRoot
            ? dependencyRoot->fragment.payload.Get<PublishedGpuBufferVersion>() : nullptr;
        if (!version || !version->resource || version->elementStride != sizeof(ActiveDrawEntryDTO)) {
            return ArtifactBuildResult::Failure("indirect workload active-list dependency type/ABI mismatch");
        }
        const auto activeBuffer = version->resource;
        state->activeListVersions.push_back({ workload.activeListArtifactKey.primaryID, version });
        for (const auto viewID : input->viewIDs) {
            std::shared_ptr<org::GloballyIndexedResource> dynamicArgs;
            const auto argument = std::ranges::find_if(workload.argumentArtifacts,
                [viewID](const auto& candidate) { return candidate.viewID == viewID; });
            // Shadow/reflection/probe views participate in culling, but do
            // not execute indirect command buffers.
            // Their workload rows intentionally carry no argument artifact.
            if (argument != workload.argumentArtifacts.end()) {
                const auto argumentDependency = std::ranges::find_if(context.dependencies, [&](const auto& candidate) {
                    return candidate.key == argument->key;
                });
                const auto argumentRoot = argumentDependency != context.dependencies.end()
                    ? argumentDependency->payload.Get<RendererStateFragmentArtifact>() : nullptr;
                const auto argumentVersion = argumentRoot
                    ? argumentRoot->fragment.payload.Get<PublishedGpuBufferVersion>() : nullptr;
                if (!argumentVersion || !argumentVersion->resource ||
                    argumentVersion->elementStride != sizeof(DispatchMeshIndirectCommand) ||
                    argumentVersion->capacity < capacity) {
                    return ArtifactBuildResult::Failure("indirect argument dependency type/capacity mismatch");
                }
                dynamicArgs = argumentVersion->resource;
                // The version's lease keeps the argument backing out of reuse while this fragment (and every frame
                // selecting it) names the buffer. A newer argument version supersedes this one in the artifact graph, so
                // nothing else holds it.
                root->fragment.resourceHolds.push_back(argumentVersion);
            }
            state->workloads.push_back(PublishedIndirectWorkload{
                viewID, workload.key, dynamicArgs, activeBuffer,
                activeBuffer->GetSRVInfo(0).slot.index, safeCount, capacity,
                workload.activeListRevision });

            if (dynamicArgs) {
                auto argsResources = std::make_shared<PublishedResourceCatalog::ResourceList>();
                argsResources->push_back(dynamicArgs);
                root->catalogEntries.emplace_back(PublishedResourceKey{
                    PublishedFragmentKind::IndirectWorkloads, PublishedResourceUsage::IndirectArguments,
                    workload.key.renderPhase.hash, viewID,
                    static_cast<std::uint64_t>(workload.key.BlendBits()) |
                        (static_cast<std::uint64_t>(workload.key.skinnedShadowCaster) << 62u) |
                        (static_cast<std::uint64_t>(workload.key.clodOnly) << 63u) }, argsResources);
            }
        }

        if (activeBuffer) {
            auto activeResources = std::make_shared<PublishedResourceCatalog::ResourceList>();
            activeResources->push_back(activeBuffer);
            root->catalogEntries.emplace_back(PublishedResourceKey{
                PublishedFragmentKind::ActiveDrawLists, PublishedResourceUsage::ActiveDrawList,
                workload.key.renderPhase.hash, 0,
                static_cast<std::uint64_t>(workload.key.BlendBits()) |
                    (static_cast<std::uint64_t>(workload.key.skinnedShadowCaster) << 62u) |
                    (static_cast<std::uint64_t>(workload.key.clodOnly) << 63u) }, activeResources);
        }
    }

    root->fragment.payload = ArtifactPayload::Make<PublishedIndirectState>(std::move(state));
    return ArtifactBuildResult::Ready(
        ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(root)));
}

} // namespace

std::vector<const PublishedIndirectWorkload*> PublishedIndirectState::Find(
    std::uint64_t viewID, const RenderPhase& phase, bool clodOnly) const {
    std::vector<const PublishedIndirectWorkload*> result;
    for (const auto& workload : workloads) {
        if (workload.viewID == viewID && workload.key.renderPhase == phase &&
            workload.key.clodOnly == clodOnly && workload.count != 0) result.push_back(&workload);
    }
    return result;
}

void RegisterIndirectStateProducer(AsyncStateGraph& graph) {
    graph.RegisterProducer(ArtifactKind::ViewLifetime, {
        TaskLane::FrameCritical, TaskDomain::GraphPublication,
        "ViewLifetimeArtifact::Build", BuildViewLifetime });
    graph.RegisterProducer(ArtifactKind::IndirectWorkload, {
        TaskLane::FrameCritical, TaskDomain::GraphPublication,
        "IndirectStateArtifact::Build", BuildIndirectState });
}

} // namespace br::render
