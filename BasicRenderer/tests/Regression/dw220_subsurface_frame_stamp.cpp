// The subsurface passes write only the pixels that show subsurface, so what a pixel kept can be several frames old. Both passes take a
// pixel as last frame's only when last frame wrote it: the ray traced pass's reservoirs (rayTracedSubsurfaceReservoir.hlsli) and the
// screen-space pass's moments (screenSpaceSubsurface.hlsli).
//
// GPU (WARP), one dispatch. Exit codes: 0 pass, 1 bug, 2 broken setup.

#include "SlabGpuHarness.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <vector>

namespace {

	struct Case {
		float normal[3];
		float depth;
		uint32_t written, read, taps, pad;
	};
	static_assert(sizeof(Case) == 32);

	struct Result {
		uint32_t similar, empty;
		float depth, cosine, weight;
		uint32_t lastFrame;
		float taps;
		uint32_t pad;
	};
	static_assert(sizeof(Result) == 32);
}

int main() {
	try {
		// The passes keep two frames by the frame index's parity, so what is read is an odd number of frames old. The frames cross the
		// ends of the stamps' 8 and 16 bits and of the index itself.
		std::vector<Case> cases;
		for (const uint32_t read : { 1u, 2u, 100u, 255u, 256u, 257u, 65535u, 65536u, 65537u, 1000001u, 0x7fffffffu, 0xffffffffu }) {
			for (const uint32_t age : { 1u, 3u, 5u, 7u, 101u, 255u }) {
				for (const float depth : { 0.01f, 1.0f, 3.7f, 12345.678f }) {
					for (const uint32_t taps : { 4u, 37u, 64u }) {
						cases.push_back({ { 0.6f, 0.0f, 0.8f }, depth, read - age, read, taps, 0u });
					}
				}
			}
		}
		const std::vector<uint8_t> shader = slab_gpu_test::CompileComputeShader(DW220_SHADER,
			std::vector<std::wstring>{ DW220_BR_SHADERS_DIR, DW220_STAGE_DIR, GPU_TEST_INCLUDE_DIR }, {}, nullptr, L"cs_6_6");
		const std::vector<uint8_t> bytes =
			slab_gpu_test::RunOnGpu(shader, { slab_gpu_test::Bytes(cases) }, cases.size() * sizeof(Result), uint32_t(cases.size()));
		slab_gpu_test::Require(bytes.size() >= cases.size() * sizeof(Result), "the output is whole");
		std::vector<Result> results(cases.size());
		std::memcpy(results.data(), bytes.data(), results.size() * sizeof(Result));

		int bugs = 0;
		for (size_t i = 0; i < cases.size(); ++i) {
			const Case& k = cases[i];
			const Result& r = results[i];
			const uint32_t last = k.read - k.written == 1u ? 1u : 0u;
			const bool kept = std::abs(r.depth - k.depth) <= 1.0e-4f * k.depth && r.cosine > 0.9999f && r.weight == 2.5f && r.taps == float(k.taps);
			if ((r.similar != last || r.lastFrame != last || r.empty != 0u || !kept) && ++bugs <= 10) {
				std::printf("BUG: written in frame %u, read in frame %u: expected %u, got reservoir %u, moments %u, never written %u; depth %g as %g, "
							"normal's cosine %g, weight %g, taps %u as %g\n",
					k.written, k.read, last, r.similar, r.lastFrame, r.empty, k.depth, r.depth, r.cosine, r.weight, k.taps, r.taps);
			}
		}
		if (bugs != 0) {
			std::printf("%d of %zu cases failed\n", bugs, cases.size());
			return 1;
		}
		std::printf("PASS\n");
		return 0;
	} catch (const std::exception& e) {
		std::printf("CONTROL broken: %s\n", e.what());
		return 2;
	}
}
