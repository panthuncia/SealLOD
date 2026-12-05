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
	// "CLodIn::<path>", and optional: nothing is checked or required of the host yet. The pipeline roles (Core, Alpha, Shadow,
	// RayTracing) share the raster pipeline and its passes, so they list the same imports. Core also keeps its optional
	// visibility buffer import and exports CLod's anchors. The streaming tail imports nothing: it uses only CLod's own resources.
	org::ModuleManifest MakeCLodManifest(CLodManifestRole role);

} // namespace clod
