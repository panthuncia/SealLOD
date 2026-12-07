#pragma once

#include <memory>

#include "Render/RenderGraph/ModuleBindings.h"
#include <OIT/OitAvboitExtension.h>

namespace org::modules { class IModuleHost; }
namespace clod { struct CLodFrame; }

// BasicRenderer's bindings for the transparency module.
namespace br::render {

	// The transparency module's host imports (oit::in, OitResourceNames.h) bound to the renderer's resources: the HDR colour,
	// the debug target (oit.debug.v1, OitHost/oit_debug.hlsli), the primary linear depth. The module's own resources
	// (oit::res) are not listed: unmapped names pass through. For the OitAvboit extension and any transparency provider whose
	// passes declare oit::in names (the sample provider, OitSampleSpheres).
	org::ModuleBindings MakeBrOitBindings();

	// The host whose services the transparency module uses (OitAvboitOptions::host, OitSampleSpheresOptions::host): CLod's installed
	// module host, or BrDefaultModuleHost before CLod's services are installed.
	org::modules::IModuleHost& BrOitModuleHost();

	// Where the transparent tail goes in BasicRenderer's frame (OitAvboitOptions::tailInsertPoint, CLodExtensionOptions'
	// transparentTailInsertPoint): after light culling and the VSM's dirty bit clear, before screen-space reflections, upscaling
	// and the exposure histogram. The passes a recipe may lack are optional constraints.
	org::ExternalInsertPoint BrTransparentTailInsertPoint();
	// Where the transparent composite goes: after the opaque lighting's composites and the skybox, before the debug grid,
	// upscaling, the exposure histogram and tonemapping.
	org::ExternalInsertPoint BrTransparentCompositeInsertPoint();

	// The transparency module's frame (oit::Frame), from the frame's CLod frame: the primary view's camera, and the AVBOIT debug
	// views among BR's outputType values (OUTPUT_TRANSPARENT_VBOIT_*, 25-32, are oit::DebugView 1-8 in order). Made once per
	// frame by MakeBrModuleFrames.
	std::shared_ptr<const oit::Frame> MakeBrOitFrame(const clod::CLodFrame& clodFrame);

} // namespace br::render
