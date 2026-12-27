// A shadow ray through a thin film with no base (a THIN_MEDIUM closure alone) keeps the light that crosses it without scattering.
//
// Expected values: Beer-Lambert over the slanted path, e^{-tau / c} per channel, times the interface's share, which falls toward grazing
// angles as Schlick's (1 - c)^5 (SlabCore MaterialRayThrough::straight). A half-covering film keeps the uncovered half too.
// Controls: an opaque row keeps nothing; thin and thick glass keep their face's constant at any angle, and only thick glass is thick.
//
// GPU (WARP), one dispatch, a group per case. Exit codes: 0 pass, 1 bug, 2 broken control or setup.

#include "SlabGpuHarness.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

namespace {

	constexpr uint32_t kRayTranslucent = 4u; // clodMaterialSlot.hlsli: CLOD_RASTER_FLAG_RAY_TRANSLUCENT

	struct Case {
		float transmission[4]; // w: 0 thin, 1 thick, 2 a thin sheet
		float absorption[4];
		uint32_t rasterFlags;
		float factor, facing, unused;
	};
	static_assert(sizeof(Case) == 48);

	struct Result {
		float through[3];
		uint32_t thick;
	};
	static_assert(sizeof(Result) == 16);

	Case Film(float facing, float coverage = 1.0f) {
		return { { 0.96f, 0.95f, 0.94f, 2.0f }, { 0.1f, 0.4f, 1.2f, 0.8f }, kRayTranslucent, coverage, facing, 0.0f };
	}

	float Expected(const Case& c, int channel) {
		if (c.rasterFlags == 0u) return 0.0f;
		float through = c.transmission[channel];
		if (c.transmission[3] == 2.0f) {
			through *= (1.0f - c.absorption[3] * std::pow(1.0f - c.facing, 5.0f)) * std::exp(-c.absorption[channel] / c.facing);
		}
		return 1.0f - c.factor + c.factor * through;
	}
}

int main() {
	try {
		constexpr size_t kControls = 5;
		const std::vector<Case> cases = {
			{ { 0.0f, 0.0f, 0.0f, 0.0f }, {}, 0u, 1.0f, 1.0f, 0.0f }, // opaque
			{ { 0.9f, 0.8f, 0.7f, 0.0f }, {}, kRayTranslucent, 1.0f, 1.0f, 0.0f }, // thin glass, at two angles
			{ { 0.9f, 0.8f, 0.7f, 0.0f }, {}, kRayTranslucent, 1.0f, 0.3f, 0.0f },
			{ { 0.9f, 0.8f, 0.7f, 1.0f }, { 2.0f, 3.0f, 4.0f, 0.0f }, kRayTranslucent, 1.0f, 1.0f, 0.0f }, // thick glass, at two angles
			{ { 0.9f, 0.8f, 0.7f, 1.0f }, { 2.0f, 3.0f, 4.0f, 0.0f }, kRayTranslucent, 1.0f, 0.3f, 0.0f },
			Film(1.0f), Film(0.6f), Film(0.2f), Film(0.05f), Film(0.6f, 0.5f),
		};
		const std::vector<uint8_t> shader = slab_gpu_test::CompileComputeShader(FILM_SHADOW_RAY_SHADER,
			std::vector<std::wstring>{ FILM_BR_SHADERS_DIR, FILM_STAGE_DIR, GPU_TEST_INCLUDE_DIR }, {}, nullptr, L"cs_6_6");
		// The unused heap buffer selects the root signature that lets a shader index the descriptor heap (rt8_masked_transmission_cutoff.cpp).
		const std::vector<uint8_t> unused(16u, 0u);
		const std::vector<uint8_t> bytes = slab_gpu_test::RunOnGpu(shader, { slab_gpu_test::Bytes(cases) }, cases.size() * sizeof(Result),
			static_cast<uint32_t>(cases.size()), { unused });
		slab_gpu_test::Require(bytes.size() >= cases.size() * sizeof(Result), "the output is whole");
		std::vector<Result> results(cases.size());
		std::memcpy(results.data(), bytes.data(), results.size() * sizeof(Result));

		int bugs = 0;
		for (size_t i = 0; i < cases.size(); ++i) {
			bool ok = results[i].thick == (cases[i].transmission[3] == 1.0f ? 1u : 0u);
			for (int k = 0; k < 3; ++k) ok = ok && std::abs(results[i].through[k] - Expected(cases[i], k)) <= 1.0e-4f;
			if (ok) continue;
			std::printf("%s: case %zu, cosine %g: expected %.4f %.4f %.4f, got %.4f %.4f %.4f, thick %u\n", i < kControls ? "CONTROL broken" : "BUG film",
				i, cases[i].facing, Expected(cases[i], 0), Expected(cases[i], 1), Expected(cases[i], 2), results[i].through[0], results[i].through[1],
				results[i].through[2], results[i].thick);
			if (i < kControls) return 2;
			++bugs;
		}
		std::printf("CONTROL ok\n");
		if (bugs != 0) return 1;
		std::printf("PASS\n");
		return 0;
	} catch (const std::exception& e) {
		std::printf("CONTROL broken: %s\n", e.what());
		return 2;
	}
}
