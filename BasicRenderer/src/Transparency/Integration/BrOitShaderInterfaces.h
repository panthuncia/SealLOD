#pragma once

namespace org::modules { class IShaderInterfaceService; }

// BasicRenderer's implementations of the transparency module's shader interfaces (OitShaderInterfaces.h).
namespace br::render {

	// Registers BasicRenderer's implementation of oit.shading.v1 (shaders/host/oit_shading.hlsli, include/oit/brOitShading.hlsli):
	// the renderer's resources its transparent shading HLSL reads by name, with the access the passes have always declared them
	// with. Call it on the service the transparency users look their interfaces up in (CLodShaderInterfaceService for CLod's
	// passes): the module host's before the renderer builds its graph; CLod's own service registers it itself.
	void RegisterBrOitShaderInterfaces(org::modules::IShaderInterfaceService& service);

} // namespace br::render
