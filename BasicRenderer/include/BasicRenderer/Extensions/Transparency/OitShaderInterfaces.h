#pragma once

#include <string_view>

// The transparency module's shader interfaces (org::modules::IShaderInterfaceService). Transparency owns the ids and versions
// them (a change to the functions or to what a pass expects of them is a new id). The host registers each id it implements
// with the resources its HLSL reads by name, the access each needs, and the include path; the passes that include the
// interface declare exactly that list.
namespace oit {

	// host/oit_shading.hlsli: the host's shading of a transparent surface sample (OitHostPrepareShadingPoint, OitHostShade,
	// alpha, albedo and the transparency debug views). CLod's AVBOIT shading raster and deep visibility resolve call it;
	// CLod keeps no light loop of its own. BasicRenderer's implementation reads its lights, environment, OpenPBR tables and
	// blue noise (br::render::RegisterBrOitShaderInterfaces).
	inline constexpr std::string_view kShaderInterfaceShading = "oit.shading.v1";

} // namespace oit
