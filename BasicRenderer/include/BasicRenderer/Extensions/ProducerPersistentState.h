#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <ORGVirtualShadowMaps/VsmAtlas.h>

namespace org { class Resource; }
namespace org::clod { class CLodStreamingSystem; }
namespace org::vsm { class InvalidationQueue; }
namespace org::terrain { struct Persistent; }

// GPU-persistent producer ownership separated from RenderGraph topology and
// Renderer instances. A future SARP DLL can retain this object while swapping
// hosts or recipes; standalone BasicRenderer creates one by default.
struct ProducerPersistentState {
    // The directional virtual shadow map's persistent atlas (ORGVirtualShadowMaps/VsmAtlas.h): every graph binds the same objects.
    using DirectionalVsmResources = org::vsm::DirectionalAtlas;

    std::shared_ptr<org::clod::CLodStreamingSystem> clodStreaming;
    // Where virtual shadow casters (SARP grass) queue invalidations. Each graph build has its own caster set over it.
    std::shared_ptr<org::vsm::InvalidationQueue> virtualShadowInvalidations;
    // The terrain module's frame buffer and RVT pages (ORGTerrainRVT/Terrain.h): made before each build (EnsureBrTerrainPersistent),
    // bound by every graph that samples the terrain.
    std::shared_ptr<org::terrain::Persistent> terrain;
    DirectionalVsmResources directionalVsm;

    // Drops the terrain's GPU objects, the RVT's pages with them: the next build makes them again, empty. Inline, because SARP's
    // producer (which does not link BasicRenderer) calls it on device loss.
    void InvalidateTerrainRvt() { terrain.reset(); }
};
