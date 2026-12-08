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
namespace terrain { struct Persistent; }
namespace oit { struct OitAvboitPersistentState; }

// GPU-persistent producer ownership separated from RenderGraph topology and
// Renderer instances. A future SARP DLL can retain this object while swapping
// hosts or recipes; standalone BasicRenderer creates one by default.
struct ProducerPersistentState {
    // The directional virtual shadow map's persistent atlas (VSM/VsmAtlas.h): every graph binds the same objects.
    using DirectionalVsmResources = vsm::DirectionalAtlas;

    std::shared_ptr<CLodStreamingSystem> clodStreaming;
    // Where virtual shadow casters (SARP grass) queue invalidations. Each graph build has its own caster set over it.
    std::shared_ptr<vsm::InvalidationQueue> virtualShadowInvalidations;
    // The terrain module's frame buffer and RVT pages (Terrain/Terrain.h): made before each build (EnsureBrTerrainPersistent),
    // bound by every graph that samples the terrain.
    std::shared_ptr<terrain::Persistent> terrain;
    // The transparency module's AVBOIT adaptive fit (OIT/OitAvboitExtension.h): kept across builds so the fit carries on.
    std::shared_ptr<oit::OitAvboitPersistentState> oitAvboit;
    DirectionalVsmResources directionalVsm;

    // Drops the terrain's GPU objects, the RVT's pages with them: the next build makes them again, empty. Inline, because SARP's
    // producer (which does not link BasicRenderer) calls it on device loss.
    void InvalidateTerrainRvt() { terrain.reset(); }
};
