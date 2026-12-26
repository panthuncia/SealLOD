// slab-F1: a coated pixel whose record does not fit the record pool is stored as its simple projection
// (surfaceRecord.hlsli MaterialsEncodeTree without a record), which must show what the guide targets hold: the base's colours under the
// coat's normal and roughness, under a simple pixel's header and without a record. Keeping the coat alone, whose diffuse is 0, would
// turn the object black.
//
// Expected values: docs/material/Materials_Storage_Layout.md 2.2 ("a coated pixel shows the coat's normal and roughness and the base's
// colours"): the diffuse is the base closure's own albedo and F0 its own F0, both given here. The same values are what the encoder
// writes to the guide targets for the whole surface, checked first as a control.
//
// GPU (WARP), one dispatch of one thread. Exit codes: 0 pass, 1 bug, 2 broken control or setup.

#include "SlabGpuHarness.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <vector>

namespace {

	constexpr uint32_t kEncodings = 3, kEncodingWords = 18, kPoolWords = 1024;
	constexpr float kBaseDiffuse[3] = { 0.6f, 0.4f, 0.2f };
	constexpr float kBaseF0[3] = { 0.09f, 0.0625f, 0.04f };
	constexpr float kBaseRoughness = 0.7f, kCoatRoughness = 0.2f;

	struct Guide {
		float diffuse[3];
		float roughness;
		float f0[3];
		uint32_t header;
		uint32_t recordWords;
	};

	Guide GuideOf(const std::vector<uint8_t>& bytes, uint32_t index) {
		float words[kEncodingWords];
		std::memcpy(words, bytes.data() + size_t(index) * sizeof(words), sizeof(words));
		Guide g{};
		for (int c = 0; c < 3; ++c) {
			g.diffuse[c] = words[c];
			g.f0[c] = words[8 + c] * words[8 + c]; // SpecularAo holds sqrt(F0)
		}
		g.roughness = words[7];
		std::memcpy(&g.header, &words[16], sizeof(uint32_t));
		std::memcpy(&g.recordWords, &words[17], sizeof(uint32_t));
		return g;
	}

	bool Near(const float (&a)[3], const float (&b)[3]) {
		for (int c = 0; c < 3; ++c) {
			if (!(std::abs(a[c] - b[c]) <= 1.0f / 255.0f)) return false;
		}
		return true;
	}

	bool ShowsBase(const Guide& g, float roughness) {
		return Near(g.diffuse, kBaseDiffuse) && Near(g.f0, kBaseF0) && std::abs(g.roughness - roughness) <= 1.0e-3f;
	}

	void Print(const char* name, const Guide& g) {
		std::printf("%s: diffuse (%.4f %.4f %.4f), F0 (%.4f %.4f %.4f), roughness %.4f, header %08x, %u record words\n", name,
			g.diffuse[0], g.diffuse[1], g.diffuse[2], g.f0[0], g.f0[1], g.f0[2], g.roughness, g.header, g.recordWords);
	}
}

int main() {
	try {
		const std::vector<float> inputs = { kBaseDiffuse[0], kBaseDiffuse[1], kBaseDiffuse[2], kBaseRoughness, kBaseF0[0], kBaseF0[1], kBaseF0[2], 0.0f,
			1.0f, 1.0f, 1.0f, kCoatRoughness };
		const std::vector<uint8_t> shader = slab_gpu_test::CompileComputeShader(SLAB_SIMPLE_PROJECTION_SHADER, GPU_TEST_INCLUDE_DIR);
		const std::vector<uint8_t> out = slab_gpu_test::RunOnGpu(shader, { slab_gpu_test::Bytes(inputs) },
			size_t(kEncodings) * (kEncodingWords + kPoolWords) * sizeof(uint32_t), 1);

		const Guide bare = GuideOf(out, 0), whole = GuideOf(out, 1), projected = GuideOf(out, 2);
		if (!ShowsBase(bare, kBaseRoughness) || !ShowsBase(whole, kCoatRoughness) || whole.recordWords == 0) {
			Print("CONTROL broken, the base alone", bare);
			Print("CONTROL broken, the coated surface's guide", whole);
			return 2;
		}
		std::printf("CONTROL ok\n");
		if (!ShowsBase(projected, kCoatRoughness)) {
			std::printf("BUG slab-F1: expected the projected coated pixel to show the base: diffuse (%.4f %.4f %.4f), F0 (%.4f %.4f %.4f), roughness "
						"%.4f, got diffuse (%.4f %.4f %.4f), F0 (%.4f %.4f %.4f), roughness %.4f\n",
				kBaseDiffuse[0], kBaseDiffuse[1], kBaseDiffuse[2], kBaseF0[0], kBaseF0[1], kBaseF0[2], kCoatRoughness, projected.diffuse[0],
				projected.diffuse[1], projected.diffuse[2], projected.f0[0], projected.f0[1], projected.f0[2], projected.roughness);
			return 1;
		}
		// The bare base is a simple pixel already: the projection's header is that one, and it has no record.
		if (projected.header != bare.header || projected.recordWords != 0) {
			Print("BUG slab-F1: expected the header of a simple pixel and no record", projected);
			return 1;
		}
		std::printf("PASS\n");
		return 0;
	} catch (const std::exception& e) {
		std::printf("CONTROL broken: %s\n", e.what());
		return 2;
	}
}
