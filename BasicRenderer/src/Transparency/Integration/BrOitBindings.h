#pragma once

#include "Render/RenderGraph/ModuleBindings.h"

// BasicRenderer's bindings for the transparency module.
namespace br::render {

	// The transparency module's host imports (oit::in, OitResourceNames.h) bound to the renderer's resources: the HDR colour,
	// the view constants and cameras oit.view.v1 reads, the debug target, the primary linear depth. The module's own resources
	// (oit::res) are not listed: unmapped names pass through. For the OitAvboit extension and any transparency provider whose
	// passes declare oit::in names (the sample provider, OitSampleSpheres).
	org::ModuleBindings MakeBrOitBindings();

} // namespace br::render
