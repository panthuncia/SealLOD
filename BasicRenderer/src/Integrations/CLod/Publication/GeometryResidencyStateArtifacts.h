#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "Runtime/StateGraph/AsyncStateGraph.h"

namespace org::clod { class PagePool; }
namespace org { class ResourceGroup; }

namespace br::render {

// A part that something draws, or can reach.
struct GeometryResidencyPart {
    std::uint32_t part = 0; // its CLodMeshMetadata row
    std::uint32_t maxTraversalDepth = 0;
};

enum class GeometryResidencyDeltaKind : std::uint8_t {
    AddOrReplace,
    Remove,
    Reset,
};

struct GeometryResidencyDelta {
    GeometryResidencyDeltaKind kind = GeometryResidencyDeltaKind::Reset;
    GeometryResidencyPart part;
};

// The changes since the predecessor version, in order. A burst of mesh registrations
// arrives as one version rather than a version per mesh.
struct GeometryResidencyDeltaInput {
    std::vector<GeometryResidencyDelta> deltas;
    std::shared_ptr<org::clod::PagePool> pagePool;
    std::shared_ptr<org::ResourceGroup> slabResources;
    std::uint64_t storageGeneration = 0;
};

struct PublishedGeometryResidencyState {
    std::uint64_t revision = 0;
    std::uint32_t maxTraversalDepth = 0;
    std::vector<GeometryResidencyPart> activeParts; // sorted by part
    // These retained owners make the publication self-contained. A frame that
    // selected this artifact remains valid even after a successor residency
    // generation is published or the manager facade is torn down.
    std::shared_ptr<org::clod::PagePool> pagePool;
    std::shared_ptr<org::ResourceGroup> slabResources;
    std::uint64_t storageGeneration = 0;
};

void RegisterGeometryResidencyStateProducer(AsyncStateGraph& graph);

} // namespace br::render
