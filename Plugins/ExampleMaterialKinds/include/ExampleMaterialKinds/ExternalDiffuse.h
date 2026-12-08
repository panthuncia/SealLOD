#pragma once

// An example of a slab closure kind defined outside the materials module and registered with it (P5b.5; BasicRenderer's
// docs/material/Materials_Module_Plan.md stage 11): EXTERNAL_DIFFUSE, the Fujii Oren-Nayar diffuse lobe (FON, as Portsmouth,
// Kutz and Hill 2024, "EON: A practical energy-preserving rough diffuse BRDF", define it, without EON's energy compensation):
//
//   f = rho / pi * A (1 + sigma s / t),  A = 1 / (1 + c1 sigma),  c1 = 1/2 - 2 / (3 pi)
//   s = l.v - mu_l mu_v,  s / t = s / max(mu_l, mu_v) where s > 0, else s
//   E(mu) = A + sigma A G(mu) / pi   (rho = 1),  E_avg = A (1 + c2 sigma),  c2 = 2/3 - 28 / (15 pi)
//
// Lobe 1 (diffuse) holds it, sampled by the cosine; lobe 0 is empty. Payload: p0 = (rho, sigma). Its record (EncodeRecord of a
// material's parameters: sigma, then an RGB tint) turns a Slab closure into it (FromBase): rho = the base's diffuse albedo times
// the tint, the base's normal, weight and cover. Its HLSL twin is shaders/externalDiffuse.hlsli, included as
// "ExampleKindsShaders/externalDiffuse.hlsli".
//
// The materials module's generic kind tests (tests/SlabKindGenericTests.cpp, BasicRenderer's SlabKindGenericGpuTests) run
// over it like any built-in kind.

#include <SlabCore/SlabKinds.h>

#include <filesystem>
#include <string_view>

namespace example_kinds {

	inline constexpr slab::ClosureKind kExternalDiffuseId = static_cast<slab::ClosureKind>(16);
	inline constexpr std::string_view kExternalDiffuseName = "EXTERNAL_DIFFUSE";
	// The shader prefix the kind's HLSL is included under, and the folder name a host stages it in (its runtime root's).
	inline constexpr std::string_view kShaderPrefix = "ExampleKindsShaders/";

	const slab::ClosureKindModel& ExternalDiffuseKind();

	slab::SurfaceClosure MakeExternalDiffuseClosure(slab::Vec3 albedo, double sigma, slab::Vec3 normal = { 0.0, 0.0, 1.0 }, double weight = 1.0,
		int cover = slab::kSurfaceNoCover);

	// Registers EXTERNAL_DIFFUSE with the materials module, its HLSL under shaderDirectory (the staged shaders/ folder).
	void RegisterExampleKinds(const std::filesystem::path& shaderDirectory);

} // namespace example_kinds
