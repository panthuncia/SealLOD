#pragma once

#include <string_view>

#include "Render/RenderGraph/ModuleBindings.h"

namespace org::modules { class IShaderInterfaceService; }

// BasicRenderer's bindings for the CLod extensions: each logical name of CLodResourceNames.h ("CLod::Groups",
// "org::vsm::res::PageTable", "CLodRt::Tlas", "CLodIn::View::Cameras", ...) to the renderer's graph name for it, and the renderer's
// implementations of CLod's shader interfaces (CLodShaderInterfaces.h), which own the material data CLod's shaders read.
namespace br::render {

	// The renderer's graph name for CLod::Frame (CLod's per-frame constants). The renderer's own passes that run CLod HLSL reading
	// it (clodFetch.hlsli) declare it under this name.
	inline constexpr std::string_view kBrCLodFrameResource = "Builtin::CLod::Frame";

	// The bindings the renderer attaches to every CLod extension id (IsBrCLodExtensionId). Not strict: a name they do not map
	// passes through unchanged.
	//
	// In C7 stage 3a the CLod constants still hold the renderer's names, so CLod never looks a logical name up and these bindings
	// change no lookup: they are identity for everything CLod names. They start translating in stage 3b, when the constants
	// become logical names.
	org::ModuleBindings MakeBrCLodBindings();

	// Registers BasicRenderer's implementations of CLod's material shader interfaces (org::clod::kShaderInterfaces): for each, the
	// renderer's resources its HLSL reads by name, with the access CLod's passes have always declared them with. Call it on the
	// service CLod uses (CLodShaderInterfaceService): the module host's before the renderer builds its graph; CLod's own service
	// registers these itself.
	void RegisterBrCLodShaderInterfaces(org::modules::IShaderInterfaceService& service);
	// Registers (again) clod.material.displacement alone, with the provider resource sets the passes declare now
	// (BrProviderResources.h): the renderer calls it on the current module host's service when it requests a new set, before
	// the graph is rebuilt for it (RefreshBrCLodDisplacementInterface).
	void RegisterBrCLodDisplacementInterface(org::modules::IShaderInterfaceService& service);
	// The same on the service CLod uses now (org::clod::CLodShaderInterfaceService).
	void RefreshBrCLodDisplacementInterface();
	// clod.material.raster (a programmable coverage's raster buckets) likewise: with the provider resource sets the passes declare
	// now while the material programs have a coverage dispatch (OP9.2). The renderer refreshes it when the coverage dispatch
	// or the sets change, before the graph is rebuilt for them.
	void RegisterBrCLodRasterInterface(org::modules::IShaderInterfaceService& service);
	void RefreshBrCLodRasterInterface();

	// Whether an extension id is one of the renderer's CLod extensions: CLodOpaque, CLodAlpha, CLodShadow, CLodRayTracing,
	// CLodStreamingTail.
	inline bool IsBrCLodExtensionId(std::string_view id) noexcept
	{
		return id == "CLodOpaque" || id == "CLodAlpha" || id == "CLodShadow" || id == "CLodRayTracing" || id == "CLodStreamingTail";
	}

} // namespace br::render
