#pragma once

#include <optional>

#include "Render/RenderGraph/ModuleBindings.h"
#include <OIT/OitAvboitExtension.h>

namespace org::modules { class IModuleHost; }

// BasicRenderer's bindings for the transparency module.
namespace br::render {

	// The transparency module's host imports (oit::in, OitResourceNames.h) bound to the renderer's resources: the HDR colour,
	// the view constants and cameras oit.view.v1 reads, the debug target, the primary linear depth. The module's own resources
	// (oit::res) are not listed: unmapped names pass through. For the OitAvboit extension and any transparency provider whose
	// passes declare oit::in names (the sample provider, OitSampleSpheres).
	org::ModuleBindings MakeBrOitBindings();

	// The host whose services the transparency module uses (OitAvboitOptions::host, OitSampleSpheresOptions::host): CLod's installed
	// module host, or BrDefaultModuleHost before CLod's services are installed.
	org::modules::IModuleHost& BrOitModuleHost();

	// The primary view's depth range for a pass's host data (OitAvboitOptions::primaryViewDepthRange), from the frame CLod reads.
	std::optional<oit::ViewDepthRange> BrOitPrimaryViewDepthRange(const org::IHostExecutionData* hostData);

} // namespace br::render
