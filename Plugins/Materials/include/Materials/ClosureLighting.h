#pragma once

// What a pass that lights slab closures declares (BasicRenderer docs/material/Materials_Module_Plan.md §3.1, stage 4): the
// closure lookup tables and, when it reads the canonical surface, the surface planes the closure lighting loads. One list, so
// a new plane or table reaches every lighting pass at once instead of each pass's hand-written declarations.

#include <span>
#include <string_view>

namespace org {
class RenderPassBuilder;
}

namespace materials {

struct ClosureLightingUse {
    // The pass loads the stored surface (FormSurfaceLoad, storage layout 7: deferred, specular IBL, stochastic lighting). False: it
    // builds its closures from the material (BuildSlabMaterialSurface: ray and path-traced hits, forward shading) and reads the
    // tables and the slab rows (ClosureMaterialRowNames).
    bool surface = true;
};

// The closure lookup tables (res::Slab: GGX albedo, FON albedo, specular moments, the fuzz table): every closure evaluation
// reads them.
std::span<const std::string_view> ClosureTableNames();

// What a pass that builds closures from the material reads besides the tables: the slab rows (res::Rows::Slab), which carry a
// registered closure kind and its record (P5b.5). Bound through an interface rather than DeclareClosureLighting, as CLod's
// shade interface is, a pass lists these too.
std::span<const std::string_view> ClosureMaterialRowNames();

// Declares, as shader resources, the closure tables and, with use.surface, every surface plane the closure lighting reads
// (surface::Targets() with kLightingRead); without it, the slab rows (ClosureMaterialRowNames).
void DeclareClosureLighting(org::RenderPassBuilder& builder, const ClosureLightingUse& use);

} // namespace materials
