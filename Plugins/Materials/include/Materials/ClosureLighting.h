#pragma once

// What a pass that lights slab closures declares (BasicRenderer docs/material/Materials_Module_Plan.md §3.1, stage 4): the
// closure lookup tables and, when it reads the canonical surface, the surface planes the closure lighting loads. One list, so
// a new plane or table reaches every lighting pass at once instead of each pass's hand-written declarations.

#include <span>
#include <string_view>

#include "Materials/SurfaceContract.h"

namespace org {
class RenderPassBuilder;
}

namespace materials {

struct ClosureLightingUse {
    // The pass loads the stored surface (FormSurfaceLoad, storage layout 7: deferred, specular IBL, stochastic lighting). False: it
    // lights trees in registers (ray and path-traced hits, forward shading) and reads only the tables.
    bool surface = true;
    // The host's (or the pass's) names for the surface planes it reads (surface::HostNaming; empty: the primary export names).
    surface::HostNaming naming;
};

// The closure lookup tables (res::Slab: GGX albedo, FON albedo, specular moments, the fuzz table): every closure evaluation
// reads them.
std::span<const std::string_view> ClosureTableNames();

// Declares, as shader resources, the closure tables and, with use.surface, every surface plane the closure lighting reads
// (surface::Targets() with kLightingRead) under use.naming.
void DeclareClosureLighting(org::RenderPassBuilder& builder, const ClosureLightingUse& use);

} // namespace materials
