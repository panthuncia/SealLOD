#pragma once

#include <cstdint>

#include "Render/RenderGraph/ModuleBindings.h"

namespace clod {

	// Which CLod extension a manifest describes. Each CLod extension id the host registers has one.
	enum class CLodManifestRole : uint8_t {
		Core,          // CLodExtension ("CLodOpaque"): culling, streaming, the visibility buffer raster; exports clod::kAnchors
		Alpha,         // CLodAlphaVariant ("CLodAlpha")
		Shadow,        // CLodShadowVariant ("CLodShadow")
		RayTracing,    // CLodRayTracingVariant ("CLodRayTracing")
		StreamingTail, // CLodStreamingTailExtension ("CLodStreamingTail")
	};

	// CLod's manifest for one of its extensions. Every import is a CLodIn constant (CLodResourceNames.h), logical name
	// "CLodIn::<contract>::<name>". Each pipeline role (Core, Alpha, Shadow, RayTracing) lists the imports of the passes it
	// builds, the union over its options. The Scene and View imports its passes always use are required, so a host that does
	// not register them fails the build; the rest (deformation, outputs, per-view targets used only under some options, and the
	// interface-owned material and transparent shading imports) are optional. Core also exports CLod's anchors. The streaming
	// tail imports nothing: it uses only CLod's own resources.
	org::ModuleManifest MakeCLodManifest(CLodManifestRole role);

} // namespace clod
