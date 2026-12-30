#include "Integrations/CLod/Publication/GeometryResidencyStateArtifacts.h"

#include <algorithm>

#include <BasicRenderer/Streaming/PublishedRendererState.h>

namespace br::render {
namespace {

ArtifactBuildResult BuildGeometryResidencyState(const ArtifactBuildContext& context) {
    const auto input = context.input.Get<GeometryResidencyDeltaInput>();
    if (!input || context.revision == 0) {
        return ArtifactBuildResult::Failure("geometry-residency input mismatch");
    }

    auto state = std::make_shared<PublishedGeometryResidencyState>();
    for (const auto& dependency : context.dependencies) {
        if (dependency.key.kind != ArtifactKind::GeometryResidency) continue;
        const auto predecessorRoot = dependency.payload.Get<RendererStateFragmentArtifact>();
        const auto predecessor = predecessorRoot
            ? predecessorRoot->fragment.payload.Get<PublishedGeometryResidencyState>() : nullptr;
        if (predecessor) {
            *state = *predecessor;
            break;
        }
    }

    // Every published state keeps activeParts sorted by part, so a delta
    // edits the predecessor in place instead of scanning and re-sorting it.
    for (const auto& delta : input->deltas) {
        if (delta.kind == GeometryResidencyDeltaKind::Reset) {
            state->activeParts.clear();
            continue;
        }
        auto existing = std::ranges::lower_bound(state->activeParts,
            delta.part.part, {}, &GeometryResidencyPart::part);
        const bool found = existing != state->activeParts.end() && existing->part == delta.part.part;
        if (delta.kind == GeometryResidencyDeltaKind::Remove) {
            if (found) state->activeParts.erase(existing);
        } else {
            if (found) *existing = delta.part;
            else state->activeParts.insert(existing, delta.part);
        }
    }

    if (input->pagePool) state->pagePool = input->pagePool;
    if (input->slabResources) state->slabResources = input->slabResources;
    state->storageGeneration = input->storageGeneration;

    state->revision = context.revision;
    state->maxTraversalDepth = 0;
    for (const auto& part : state->activeParts) state->maxTraversalDepth = std::max(state->maxTraversalDepth, part.maxTraversalDepth);

    auto root = std::make_shared<RendererStateFragmentArtifact>();
    root->kind = PublishedFragmentKind::GeometryResidency;
    root->fragment.revision = context.revision;
    // The predecessor is build history, not a publication dependency. The
    // successor owns a complete immutable value and can retire independently.
    root->fragment.payload = ArtifactPayload::Make<PublishedGeometryResidencyState>(state);
    return ArtifactBuildResult::Ready(
        ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(root)));
}

} // namespace

void RegisterGeometryResidencyStateProducer(AsyncStateGraph& graph) {
    graph.RegisterProducer(ArtifactKind::GeometryResidency, {
        TaskLane::Streaming, TaskDomain::GraphPublication,
        "GeometryResidencyStateArtifact::Build", BuildGeometryResidencyState });
}

} // namespace br::render
