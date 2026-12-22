#pragma once

// The example module's material kinds (P5b.5, OP8.1; BasicRenderer's docs/material/Materials_Overhaul_Plan.md §11.4) and their
// registration: what a module outside the materials module adds to it, each a CPU twin (src/) and an HLSL struct (shaders/,
// included as "ExampleKindsShaders/..."), passing the materials module's generic kind tests (tests/SlabKindGenericTests.cpp,
// BasicRenderer's SlabKindGenericGpuTests) like any built-in kind.
//
//   EXTERNAL_DIFFUSE   (closure kind 16, 16-byte record) the Fujii Oren-Nayar diffuse lobe; ExternalDiffuse.h
//   EXTERNAL_TWO_TONE  (closure kind 17, 32-byte record) a reciprocal two-colour diffuse; below
//   EXAMPLE_BRUSH      (Distribution extension 16, one unit) a mean-1 brushed modulation of D; below
//
// A host stages the shaders (CMake example_material_kinds_stage_shaders) and calls RegisterExampleKinds before its first shader
// compiles; BasicRenderer's demo does at startup. Registering them changes every shader that lights a slab (the generated
// dispatch, SLAB_EXTENSION_SLOTS 2 and SLAB_REGISTERED_RECORD_WORDS 8), so a host that does not use them does not register them.

#include <ExampleMaterialKinds/ExternalDiffuse.h>
#include <ORGMaterials/Slab/SlabKinds.h>

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace example_kinds {

	// The shader prefix the kinds' HLSL is included under, and the folder name a host stages it in (its runtime root's).
	inline constexpr std::string_view kShaderPrefix = "ExampleKindsShaders/";

	// EXTERNAL_TWO_TONE: a diffuse whose colour turns from A toward B where light and view both graze,
	//
	//   f = (1 / pi) lerp(A, B, (1 - mu_l)(1 - mu_v)),  A, B in [0, 1]^3
	//   E(mu_v) = A + (B - A)(1 - mu_v) / 3,  E_avg = A + (B - A) / 9
	//
	// symmetric in l and v (reciprocal), E <= (2 A + B) / 3 <= 1 (energy bounded), sampled by the cosine. Lobe 1 (diffuse) holds
	// it; lobe 0 is empty. Payload: p0 = (A, 0), p1 = (B, 0). Its record is 32 bytes (8 words: A in words 0-2, B in words 4-6, as
	// floats), the record inputs color_a and color_b (six floats); FromBase keeps the base's normal, weight and cover and takes
	// its colours from the record alone. It keeps the default cover role (a Dielectric cover of its base). HLSL twin:
	// shaders/externalTwoTone.hlsli.
	inline constexpr org::materials::slab::ClosureKind kExternalTwoToneId = static_cast<org::materials::slab::ClosureKind>(17);
	inline constexpr std::string_view kExternalTwoToneName = "EXTERNAL_TWO_TONE";
	const org::materials::slab::ClosureKindModel& ExternalTwoToneKind();
	org::materials::slab::SurfaceClosure MakeExternalTwoToneClosure(org::materials::slab::Vec3 a, org::materials::slab::Vec3 b, org::materials::slab::Vec3 normal = { 0.0, 0.0, 1.0 }, double weight = 1.0,
		int cover = org::materials::slab::kSurfaceNoCover);

	// EXAMPLE_BRUSH: a Distribution extension (one unit) that brushes a closure's highlight along a world direction d,
	//
	//   S(h) = 1 + a cos(2 phi_h),  0 <= a <= kExampleBrushMaxAmplitude < 1
	//
	// phi_h the half vector's azimuth about the closure's normal measured from d's projection into the tangent plane (S = 1 where
	// d is parallel to the normal: a fades out as the projection falls below 1% of d, so S stays continuous). S >= 1 - a > 0, and the mean of cos(2 phi) over the azimuth is 0, so S has mean exactly 1
	// under any isotropic D. Parameters (orgm_ext_example_brush): amplitude (float, default 0.5) and direction (vector3, world,
	// default (1, 0, 0)). Stored words: word 1 the amplitude (a float), word 2 the direction octahedral (two 16-bit snorms, x
	// low), words 0 and 3 zero (word 0's bits 26-31 are the strength). Payload p0 = (a, d) with d unit length. HLSL twin:
	// shaders/exampleBrush.hlsli.
	inline constexpr org::materials::slab::ExtensionKind kExampleBrushId = static_cast<org::materials::slab::ExtensionKind>(16);
	inline constexpr std::string_view kExampleBrushName = "EXAMPLE_BRUSH";
	inline constexpr float kExampleBrushMaxAmplitude = 0.95f;
	const org::materials::slab::ExtensionKindModel& ExampleBrushExtension();
	org::materials::slab::SurfaceExtension MakeExampleBrushExtension(double amplitude, org::materials::slab::Vec3 direction, uint32_t closure = 0, double strength = 1.0);

	// Registers EXTERNAL_DIFFUSE, EXTERNAL_TWO_TONE and EXAMPLE_BRUSH (and their node definitions) with the materials module, their
	// HLSL under shaderDirectory (the staged ExampleKindsShaders/ folder). Call once, before the host's first shader compile.
	void RegisterExampleKinds(const std::filesystem::path& shaderDirectory);

} // namespace example_kinds
