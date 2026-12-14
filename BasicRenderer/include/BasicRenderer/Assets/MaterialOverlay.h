#pragma once
// Run-time composition's overlay sources in BasicRenderer (docs/material/Materials_Overhaul_Plan.md §7, OP7.1 and OP7.4).

#include <memory>
#include <string>

#include <Materials/OverlaySources.h>

namespace br::render {

	// Registers an overlay source (Materials/OverlaySources.h) for the process, at any time. No program's identity depends on
	// the sources: a row whose object opts into a source (Renderer::SetInstanceMaterialOverlay) draws through its program's
	// compose variant, whose bin, ray hit variant and path tracer kernel compose the overlay; every other row keeps its program
	// and pays nothing. False, with `error` set, for a source the set refuses (a name already registered, no function).
	bool RegisterMaterialOverlaySource(::materials::OverlaySourceDesc source, std::string* error = nullptr);
	// The registered sources: a snapshot, which a later registration does not change.
	std::shared_ptr<const ::materials::OverlaySourceSet> MaterialOverlaySources();

} // namespace br::render
