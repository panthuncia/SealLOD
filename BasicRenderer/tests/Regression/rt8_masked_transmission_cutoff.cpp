// rt-F1: a material that is alpha tested and transmits (glTF alphaMode MASK with KHR_materials_transmission) is cut at its cutoff by
// raster, but rays take its alpha as blending.
//
// Expected values: glTF 2.0, 3.9.4 "Alpha Coverage": in MASK mode the output is fully opaque where alpha >= alphaCutoff and fully
// transparent below it. So a ray meets a covered share of 1 or 0, never the alpha itself. Raster's test is the same comparison
// (CLodRtAlphaIsOpaque).
// Nor may micromaps answer for such a row: their known opaque micro-triangles end a ray before any-hit can say what the surface
// transmits, so its micromap identity is 0. A row that is only alpha tested keeps its identity.
//
// GPU (WARP), one dispatch of six groups. Exit codes: 0 pass, 1 bug, 2 broken control or setup.

#include "SlabGpuHarness.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

namespace {

	// clodMaterialSlot.hlsli: CLOD_RASTER_FLAG_ALPHA_TEST, CLOD_RASTER_FLAG_RAY_TRANSLUCENT.
	constexpr uint32_t kAlphaTest = 1u, kRayTranslucent = 4u;
	constexpr uint32_t kMicromaps = 0x1234u; // any identity but 0

	struct Case {
		uint32_t rasterFlags;
		float factor, cutoff;
		uint32_t ommIdentity;
	};
	static_assert(sizeof(Case) == 16);

	struct Result {
		uint32_t transparent, translucent;
		float opacity;
		uint32_t ommIdentity;
	};
	static_assert(sizeof(Result) == 16);

	// The share of the ray the hit covers, whichever way the shader says it.
	float Covered(const Result& r) {
		if (r.transparent != 0u) return 0.0f;
		return r.translucent != 0u ? r.opacity : 1.0f;
	}
}

int main() {
	try {
		const std::vector<Case> cases = {
			{ kAlphaTest, 0.3f, 0.5f, kMicromaps }, // control: cut out
			{ kAlphaTest, 0.7f, 0.5f, kMicromaps }, // control: kept
			{ kRayTranslucent, 0.3f, 0.5f, 0u }, // control: blended, no test
			{ kRayTranslucent, 0.7f, 0.5f, 0u },
			{ kAlphaTest | kRayTranslucent, 0.3f, 0.5f, kMicromaps }, // rt-F1
			{ kAlphaTest | kRayTranslucent, 0.7f, 0.5f, kMicromaps },
		};
		const float expected[] = { 0.0f, 1.0f, 0.3f, 0.7f, 0.0f, 1.0f };

		const std::vector<uint8_t> shader = slab_gpu_test::CompileComputeShader(RT8_SHADER,
			std::vector<std::wstring>{ RT8_BR_SHADERS_DIR, RT8_STAGE_DIR, GPU_TEST_INCLUDE_DIR }, {}, nullptr, L"cs_6_6");
		// The unused heap buffer selects the root signature that lets a shader index the descriptor heap, should the compiler keep a
		// (never taken) texture read of the included code.
		const std::vector<uint8_t> unused(16u, 0u);
		const std::vector<uint8_t> bytes = slab_gpu_test::RunOnGpu(shader, { slab_gpu_test::Bytes(cases) }, cases.size() * sizeof(Result),
			static_cast<uint32_t>(cases.size()), { unused });
		slab_gpu_test::Require(bytes.size() >= cases.size() * sizeof(Result), "the output is whole");
		std::vector<Result> results(cases.size());
		std::memcpy(results.data(), bytes.data(), results.size() * sizeof(Result));

		const auto matches = [&](size_t i) { return std::abs(Covered(results[i]) - expected[i]) <= 1.0e-6f; };
		for (size_t i = 0; i < 2; ++i) {
			if (results[i].ommIdentity != kMicromaps) {
				std::printf("CONTROL broken: case %zu expected micromap identity %u, got %u\n", i, kMicromaps, results[i].ommIdentity);
				return 2;
			}
		}
		for (size_t i = 0; i < 4; ++i) {
			if (!matches(i)) {
				std::printf("CONTROL broken: case %zu expected coverage %g, got %g\n", i, expected[i], Covered(results[i]));
				return 2;
			}
		}
		std::printf("CONTROL ok\n");

		int bugs = 0;
		for (size_t i = 4; i < cases.size(); ++i) {
			if (!matches(i)) {
				std::printf("BUG rt-F1: masked transmitting material, alpha %g, cutoff %g: expected coverage %g, got %g\n", cases[i].factor,
					cases[i].cutoff, expected[i], Covered(results[i]));
				++bugs;
			}
			if (results[i].ommIdentity != 0u) {
				std::printf("BUG rt-F1: masked transmitting material: expected no micromaps (identity 0), got %u\n", results[i].ommIdentity);
				++bugs;
			}
		}
		if (bugs != 0) return 1;
		std::printf("PASS\n");
		return 0;
	} catch (const std::exception& e) {
		std::printf("CONTROL broken: %s\n", e.what());
		return 2;
	}
}
