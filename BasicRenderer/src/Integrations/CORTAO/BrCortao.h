#pragma once

#include <ORGCORTAO/Cortao.h>

// BasicRenderer's use of the CORTAO module (Plugins/CORTAO), which fills the screen-space AO slot when
// ambientOcclusionTechnique is CORTAO.
namespace br::render {

	// The module's options over the renderer: CLod's module host (BrDefaultModuleHost before one is installed), the primary
	// camera's linear depth and the canonical normals, the frame from the UpdateContext (the primary camera, the render size,
	// whether an upscaler runs), and the AO settings (the sample count now, the tuning every frame).
	org::cortao::Options MakeBrCortaoOptions();

} // namespace br::render
