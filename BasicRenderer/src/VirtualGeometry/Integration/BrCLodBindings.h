#pragma once

#include <string_view>

#include "Render/RenderGraph/ModuleBindings.h"

// BasicRenderer's bindings for the CLod extensions: each logical name of CLodResourceNames.h ("CLod::Groups",
// "CLodVsm::PageTable", "CLodRt::Tlas", "CLodIn::Material::Terrain::RvtInfo", ...) to the renderer's graph name for it.
namespace br::render {

	// The bindings the renderer attaches to every CLod extension id (IsBrCLodExtensionId). Not strict: a name they do not map
	// passes through unchanged.
	//
	// In C7 stage 3a the CLod constants still hold the renderer's names, so CLod never looks a logical name up and these bindings
	// change no lookup: they are identity for everything CLod names. They start translating in stage 3b, when the constants
	// become logical names.
	org::ModuleBindings MakeBrCLodBindings();

	// Whether an extension id is one of the renderer's CLod extensions: CLodOpaque, CLodAlpha, CLodShadow, CLodRayTracing,
	// CLodStreamingTail.
	inline bool IsBrCLodExtensionId(std::string_view id) noexcept
	{
		return id == "CLodOpaque" || id == "CLodAlpha" || id == "CLodShadow" || id == "CLodRayTracing" || id == "CLodStreamingTail";
	}

} // namespace br::render
