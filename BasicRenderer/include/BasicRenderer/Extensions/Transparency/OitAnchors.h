#pragma once

#include <string_view>

// The transparency module's phases, as the passes that bound them (OitAvboitExtension). A geometry provider places each of its
// transparent raster passes between a phase's begin and end (org::ExternalInsertPoint::Between):
// - occupancy: the provider's raster writes oit::res::Occupancy and OccupancySliceMask;
// - capture: it writes Occupancy, Extinction and ChromaticExtinction;
// - shade: it calls the host's shading (oit.shading.v1) and renders into Accumulation, Normalization and ShadingExtinction.
namespace oit {

	inline constexpr std::string_view kOccupancyBegin = "Oit::TransparentExtinctionAdaptiveFitPass";
	inline constexpr std::string_view kOccupancyEnd = "Oit::TransparentExtinctionOccupancyHistogramPass";
	inline constexpr std::string_view kCaptureBegin = "Oit::TransparentExtinctionSparseClearPass";
	inline constexpr std::string_view kCaptureEnd = "Oit::TransparentTransmittanceIntegratePass";
	inline constexpr std::string_view kShadeBegin = "Oit::TransparentVBOITEarlyDepthPass";
	inline constexpr std::string_view kShadeEnd = "Oit::TransparentVBOITResolvePass";

} // namespace oit
