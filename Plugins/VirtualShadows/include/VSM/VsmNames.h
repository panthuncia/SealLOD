#pragma once

#include <string_view>

#include "VSM/VsmWriter.h"

// The names the virtual shadow map goes by in a host's graph: its passes ("Vsm::*"), the passes behind its anchors, and the
// logical names of the resources writers and receivers read ("Vsm::*", in C++ and in shaders' ResourceDescriptorIndex). A host
// maps the logical names to its own through org::ModuleBindings.
namespace vsm {

	// Every VSM pass is named "Vsm::<suffix>".
	inline constexpr std::string_view kPassPrefix = "Vsm::";

	// The concrete pass behind one of the VSM's anchors (VsmWriter.h), or "" for a name that is not one. A module that orders
	// a pass of its own against the VSM binds the anchor to this in its org::ModuleBindings.
	inline constexpr std::string_view AnchorPassName(std::string_view anchor) {
		if (anchor == kAnchorPrepare) return "Vsm::FreeWrappedPagesPass";
		if (anchor == kAnchorRasterBegin) return "Vsm::DirtyHierarchyPass";
		if (anchor == kAnchorRasterEnd) return "Vsm::FinalizeFallbackPagesPass";
		if (anchor == kAnchorFinalize) return "Vsm::ComposePagesPass";
		return {};
	}

} // namespace vsm

// The VSM's resources by logical name.
namespace Vsm {
	inline constexpr std::string_view ClipmapInfo = "Vsm::ClipmapInfo";
	inline constexpr std::string_view PhysicalPages = "Vsm::PhysicalPages";
	inline constexpr std::string_view PageTable = "Vsm::PageTable";
	inline constexpr std::string_view PageMetadata = "Vsm::PageMetadata";
	inline constexpr std::string_view Stats = "Vsm::Stats";
	inline constexpr std::string_view DirectionalPageViewInfo = "Vsm::DirectionalPageViewInfo";
	inline constexpr std::string_view CompactMainCamera = "Vsm::CompactMainCamera";
	inline constexpr std::string_view CompactShadowCameras = "Vsm::CompactShadowCameras";
} // namespace Vsm

// What the VSM's page management reads from the host's views and frame (the VSM host view interface,
// shaders/host/vsm_view.hlsli). A host binds each to its own resource through org::ModuleBindings.
namespace VsmIn::View {
	// Camera buffer rows (VsmCamera): the shadow views' world-to-view matrices.
	inline constexpr std::string_view Cameras = "VsmIn::View::Cameras";
	// The frame's constants (VsmFrameConstants): frame index, directional clipmap count.
	inline constexpr std::string_view FrameConstants = "VsmIn::View::FrameConstants";
	// The primary view's linear depth, which page marking reads.
	inline constexpr std::string_view PrimaryLinearDepth = "VsmIn::View::PrimaryLinearDepth";
} // namespace VsmIn::View
