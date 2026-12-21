#pragma once

// The example module's names and CPU twins (ExampleProviders.h): plain C++, no renderer types, for a host's reference and the
// module's tests.

#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace example_providers {

	// The prefix the module's shaders are included under, and the folder name a host stages them in (example_providers_stage_shaders).
	inline constexpr std::string_view kShaderPrefix = "ExampleProvidersShaders/";
	// The provider library, a file in that folder.
	inline constexpr std::string_view kProviderLibrary = "example_providers.mtlx";

	// The providers' names (the declaration names a material's orgm_external names).
	inline constexpr std::string_view kRippleProvider = "example.ripple";
	inline constexpr std::string_view kWetnessProvider = "example.wetness";
	inline constexpr std::string_view kMaskStream = "example.mask";
	// The wetness view's resource set (its orgmresources).
	inline constexpr std::string_view kWetnessResources = "example.wetness";

	namespace res {
		inline constexpr std::string_view Wetness = "ExampleProviders::Wetness";
		inline constexpr std::string_view WetnessFallback = "ExampleProviders::WetnessFallback";
		inline constexpr std::string_view WetnessState = "ExampleProviders::WetnessState";
	} // namespace res

	// example.ripple: v = 0.5 + 0.5 cos(2 pi d / kRippleWavelength), d the distance from the world y axis (x and z), where
	// d <= kRippleRadius; no value past it. HLSL: shaders/exampleProviders.hlsli ExampleRipple.
	inline constexpr double kRippleRadius = 3.0;
	inline constexpr double kRippleWavelength = 0.35;
	inline bool RippleTwin(const std::array<double, 3>& worldPosition, double& value) {
		const double d = std::sqrt(worldPosition[0] * worldPosition[0] + worldPosition[2] * worldPosition[2]);
		if (d > kRippleRadius) return false;
		value = 0.5 + 0.5 * std::cos(6.283185307179586 * d / kRippleWavelength);
		return true;
	}

	// example.wetness: the texture's texel (x, y) at phase t holds w = 0.5 + 0.5 sin(2 pi (3 u + t)) cos(2 pi 3 v) in .x (u, v the
	// texel centre), over the square of side kWetnessExtent centred on the world origin in x and z (u along +x, v along +z).
	// HLSL: shaders/exampleWetness.hlsl.
	inline constexpr uint32_t kWetnessResolution = 128;
	inline constexpr float kWetnessExtent = 4.0f;
	inline constexpr float kWetnessFallback = 0.5f;
	inline float WetnessTexelTwin(uint32_t x, uint32_t y, float phase) {
		const double u = (x + 0.5) / kWetnessResolution, v = (y + 0.5) / kWetnessResolution;
		return static_cast<float>(0.5 + 0.5 * std::sin(6.283185307179586 * (3.0 * u + phase)) * std::cos(6.283185307179586 * 3.0 * v));
	}
	// The planar rows (U, V) the state holds.
	inline std::array<std::array<float, 4>, 2> WetnessPlanarRows() {
		const float s = 1.0f / kWetnessExtent;
		return { { { s, 0.0f, 0.0f, 0.5f }, { 0.0f, 0.0f, s, 0.5f } } };
	}

} // namespace example_providers
