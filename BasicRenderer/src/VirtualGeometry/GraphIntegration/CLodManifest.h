#pragma once

#include <cstdint>
#include <span>
#include <string_view>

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
	// interface-owned transparent shading imports) are optional. Core also exports CLod's anchors. The streaming tail imports
	// nothing: it uses only CLod's own resources.
	//
	// Material data is no import: CLod's passes declare it through the host's implementations of CLod's material shader
	// interfaces (CLodShaderInterfaces.h), whose resources are the host's names. CLodShaderInterfacesUsed lists them per role.
	org::ModuleManifest MakeCLodManifest(CLodManifestRole role);

	// The CLod shader interfaces (CLodShaderInterfaces.h) a role's passes declare, the union over its options. org::ModuleManifest
	// has no field for shader interfaces, so they are listed here: the host registers an implementation of each with its
	// org::modules::IShaderInterfaceService. An interface the host does not implement is declared by no pass (the passes declare
	// nothing of the host's for it).
	std::span<const std::string_view> CLodShaderInterfacesUsed(CLodManifestRole role);

} // namespace clod
