#pragma once
// Run-time composition's overlay sources in BasicRenderer (docs/material/Materials_Overhaul_Plan.md §7, OP7.1).

#include <string>

#include <Materials/OverlaySources.h>

namespace br::render {

	// Registers an overlay source (Materials/OverlaySources.h) for the process: every program compiled afterwards carries its
	// overlay plans, and every program bin, ray hit variant and path tracer kernel composes the overlay an instance opted into
	// (Renderer::SetInstanceMaterialOverlay). Sources are registered before the first program compiles (at startup, before a
	// scene loads); later registrations are refused with `error` set. A process with no source compiles no compose step.
	bool RegisterMaterialOverlaySource(::materials::OverlaySourceDesc source, std::string* error = nullptr);
	// The registered sources. The first call (the first program's compile options) seals the set.
	const ::materials::OverlaySourceSet& MaterialOverlaySources();

} // namespace br::render
