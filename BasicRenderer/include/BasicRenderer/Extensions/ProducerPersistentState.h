#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <VSM/VsmAtlas.h>

namespace org { class Resource; }
class CLodStreamingSystem;
namespace vsm { class InvalidationQueue; }

// GPU-persistent producer ownership separated from RenderGraph topology and
// Renderer instances. A future SARP DLL can retain this object while swapping
// hosts or recipes; standalone BasicRenderer creates one by default.
struct ProducerPersistentState {
    // The directional virtual shadow map's persistent atlas (VSM/VsmAtlas.h): every graph binds the same objects.
    using DirectionalVsmResources = vsm::DirectionalAtlas;

    std::shared_ptr<CLodStreamingSystem> clodStreaming;
    // Where virtual shadow casters (SARP grass) queue invalidations. Each graph build has its own caster set over it.
    std::shared_ptr<vsm::InvalidationQueue> virtualShadowInvalidations;
    std::unordered_map<std::string, std::shared_ptr<org::Resource>> terrainRvtResources;
    DirectionalVsmResources directionalVsm;

    // Counts InvalidateTerrainRvt calls, so a graph build that copied the resources before one does not put them back.
    uint64_t terrainRvtGeneration = 0;

    void InvalidateTerrainRvt() { terrainRvtResources.clear(); ++terrainRvtGeneration; }
};
