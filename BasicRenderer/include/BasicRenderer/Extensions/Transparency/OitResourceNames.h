#pragma once

#include <string_view>

// The transparency module's resources (AVBOIT), by the names its extension provides them under (OitAvboitExtension). A
// geometry provider's transparent raster passes declare the ones their fragments read and write by these names.
// The host resources the transparency module imports, by logical name: the host binds each to its own resource (BasicRenderer:
// MakeBrOitBindings), and the transparency shaders read them by the same name (ResourceDescriptorIndex(OitIn::HDRColor)).
namespace oit::in {

	// The lit HDR colour the resolve composites the transparent layer into (read and written).
	inline constexpr std::string_view HDRColor = "OitIn::HDRColor";
	// What the host's view interface (oit.view.v1, host/oit_view.hlsli) reads: its per-frame view constants and cameras.
	inline constexpr std::string_view FrameConstants = "OitIn::FrameConstants";
	inline constexpr std::string_view Cameras = "OitIn::Cameras";
	// The debug target oit.shading.v1's debug views write (OitHostDebugTarget), written by the integration pass.
	inline constexpr std::string_view DebugTarget = "OitIn::DebugTarget";
	// The opaque frame's linear depth (view-space distance; the far value where nothing is drawn). Optional: only providers
	// that test their fragments against it with this slot read it (the sample provider, shaders/oit/samples).
	inline constexpr std::string_view LinearDepth = "OitIn::LinearDepth";

} // namespace oit::in

namespace oit::res {

	// The frame's AVBOIT configuration (CLodAVBOITConfig: sizes, slice layout, and the descriptor indices of the textures
	// below, which the fragment code reads through it).
	inline constexpr std::string_view Config = "Oit::Config";
	inline constexpr std::string_view OccupancyHistogram = "Oit::OccupancyHistogram";
	inline constexpr std::string_view DepthWarpLUT = "Oit::DepthWarpLUT";
	inline constexpr std::string_view FitState = "Oit::FitState";
	inline constexpr std::string_view EarlyDepthTileCommands = "Oit::EarlyDepthTileCommands";
	inline constexpr std::string_view EarlyDepthTileCount = "Oit::EarlyDepthTileCount";

	// Occupancy phase: a provider's raster writes occupancy and the slice mask.
	inline constexpr std::string_view Occupancy = "Oit::Occupancy";
	inline constexpr std::string_view Coverage = "Oit::Coverage";
	inline constexpr std::string_view OccupancySliceMask = "Oit::OccupancySliceMask";
	// Capture phase: a provider's raster writes occupancy and the scalar and chromatic extinction slices.
	inline constexpr std::string_view Extinction = "Oit::Extinction";
	inline constexpr std::string_view ChromaticExtinction = "Oit::ChromaticExtinction";
	// Shade phase: a provider's raster reads these two and renders into the three targets below, depth-tested against
	// EarlyDepth.
	inline constexpr std::string_view IntegratedTransmittance = "Oit::IntegratedTransmittance";
	inline constexpr std::string_view ZeroTransmittanceSlice = "Oit::ZeroTransmittanceSlice";
	inline constexpr std::string_view Accumulation = "Oit::Accumulation";
	inline constexpr std::string_view Normalization = "Oit::Normalization";
	inline constexpr std::string_view ShadingExtinction = "Oit::ShadingExtinction";
	inline constexpr std::string_view EarlyDepth = "Oit::EarlyDepth";

} // namespace oit::res
