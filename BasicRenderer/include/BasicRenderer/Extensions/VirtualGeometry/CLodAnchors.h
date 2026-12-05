#pragma once

#include <string_view>

// The symbolic anchors CLod exports: points in its schedule that other modules place passes against through
// org::ModuleBindings. CLodAnchorPassName gives the pass that guarantees each one, which a host maps them to.
namespace clod {

	// CLod streaming's frame head, the first CLod pass of the visibility epoch.
	inline constexpr std::string_view kAnchorStreamingBegin = "clod.streaming-begin";
	// Phase-1 hierarchical culling of the opaque views.
	inline constexpr std::string_view kAnchorBeforeCulling = "clod.before-culling";
	// The end of each opaque raster phase.
	inline constexpr std::string_view kAnchorAfterRasterPhase1 = "clod.after-raster-phase1";
	inline constexpr std::string_view kAnchorAfterRasterPhase2 = "clod.after-raster-phase2";
	// The opaque views' last linear depth copy and downsample, after both raster phases.
	inline constexpr std::string_view kAnchorAfterDepthCopy = "clod.after-depth-copy";
	inline constexpr std::string_view kAnchorAfterDepthDownsample = "clod.after-depth-downsample";

	inline constexpr std::string_view kAnchors[] = {
		kAnchorStreamingBegin, kAnchorBeforeCulling, kAnchorAfterRasterPhase1, kAnchorAfterRasterPhase2,
		kAnchorAfterDepthCopy, kAnchorAfterDepthDownsample,
	};

	// The concrete pass behind an anchor, or "" for a name that is not one of CLod's anchors.
	inline constexpr std::string_view CLodAnchorPassName(std::string_view anchor) {
		if (anchor == kAnchorStreamingBegin) return "CLod::StreamingBeginFramePass";
		if (anchor == kAnchorBeforeCulling) return "CLodOpaque::HierarchicalCullingPass1";
		if (anchor == kAnchorAfterRasterPhase1) return "CLodOpaque::RasterizeClustersPass1";
		if (anchor == kAnchorAfterRasterPhase2) return "CLodOpaque::RasterizeClustersPass2";
		if (anchor == kAnchorAfterDepthCopy) return "CLodOpaque::LinearDepthCopyPass2";
		if (anchor == kAnchorAfterDepthDownsample) return "CLodOpaque::LinearDepthDownsamplePass2";
		return {};
	}

} // namespace clod
