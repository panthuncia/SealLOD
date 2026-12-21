#pragma once
// Run-time composition's overlay sources in BasicRenderer (docs/material/Materials_Overhaul_Plan.md §7, OP7.1, OP7.4 and OP7.6).

#include <memory>
#include <string>

#include <ORGMaterials/OverlaySources.h>

namespace br::render {

	// Registers an overlay source (ORGMaterials/OverlaySources.h) for the process, at any time. No program's identity depends on
	// the sources: the module's Field compose passes compose a source over the primary pixels of the objects that opt in
	// (Renderer::SetInstanceMaterialOverlay), after evaluation (OP7.6); opting in compiles nothing. False, with `error` set,
	// for a source the set refuses (a name already registered, no function).
	bool RegisterMaterialOverlaySource(::org::materials::OverlaySourceDesc source, std::string* error = nullptr);
	// The registered sources: a snapshot, which a later registration does not change.
	std::shared_ptr<const ::org::materials::OverlaySourceSet> MaterialOverlaySources();

} // namespace br::render
