// slab-F1 (round 7): raster shows the background through glass at full strength whatever lies over the glass. A tinted coat over a
// transmitting base (OpenPBR coat_color with transmission_weight) must tint what is seen through it.
//
// Expected value: the coat is a purely absorbing medium of normal transmittance T, both interfaces reflect nothing (F0 = F90 = 0), the
// glass transmits everything (weight 1, colour 1), and the view is along the normal. By Beer-Lambert the background then
// arrives multiplied by T, exactly. The path tracer's factor for the same closure (MaterialsLightingTransmissionTransfer) is checked as a control.
//
// GPU (WARP), one dispatch of one thread. Exit codes: 0 pass, 1 bug, 2 broken control or setup.

#include "SlabGpuHarness.h"

#include <ORGMaterials/MaterialKinds.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>

namespace {

	constexpr float kTint[3] = { 0.25f, 0.5f, 0.75f };
	constexpr float kWhite[3] = { 1.0f, 1.0f, 1.0f };
	constexpr size_t kResultWords = 16, kPoolWords = 1024;

	bool Near(const float* a, const float (&b)[3]) {
		for (int c = 0; c < 3; ++c) {
			if (!(std::abs(a[c] - b[c]) <= 0.02f)) return false;
		}
		return true;
	}

	int Run(const std::filesystem::path& generated) {
		// SPECULAR_TRANSMISSION is a registered kind: the shaders need the dispatch every host generates, not the staged stub.
		const org::materials::KindsDispatchResult kinds = org::materials::CloseKindsAndWriteDispatch(generated / "MaterialsKinds", {});
		if (!kinds.written) {
			std::printf("CONTROL broken: cannot write the registered kinds' dispatch\n");
			return 2;
		}
		const std::vector<std::wstring> includes = { generated.wstring(), GPU_TEST_INCLUDE_DIR };
		const std::vector<uint8_t> shader = slab_gpu_test::CompileComputeShader(SLAB_COATED_TRANSMISSION_SHADER, includes);
		const std::vector<float> inputs = { kTint[0], kTint[1], kTint[2], 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f };
		const std::vector<uint8_t> out = slab_gpu_test::RunOnGpu(shader, { slab_gpu_test::Bytes(inputs) }, (kResultWords + kPoolWords) * sizeof(uint32_t), 1);
		float r[kResultWords];
		std::memcpy(r, out.data(), sizeof(r));

		if (!Near(r, kWhite) || !Near(r + 8, kTint)) {
			std::printf("CONTROL broken: bare glass passes (%.4f %.4f %.4f), expected 1; the coated glass' transmission transfer is (%.4f %.4f %.4f), expected "
						"(%.4f %.4f %.4f)\n",
				r[0], r[1], r[2], r[8], r[9], r[10], kTint[0], kTint[1], kTint[2]);
			return 2;
		}
		std::printf("CONTROL ok\n");
		int result = 0;
		const auto check = [&](const char* what, const float* got) {
			if (Near(got, kTint)) return;
			std::printf("BUG slab-F1: %s: expected (%.4f %.4f %.4f), got (%.4f %.4f %.4f)\n", what, kTint[0], kTint[1], kTint[2], got[0], got[1], got[2]);
			result = 1;
		};
		check("the background straight through coated thin glass", r + 4);
		check("the factor on the refracted background of a coated glass", r + 12);
		if (result == 0) std::printf("PASS\n");
		return result;
	}
}

int main() {
	const std::filesystem::path generated =
		std::filesystem::temp_directory_path() / ("Regression_slab7_coated_transmission-" + std::to_string(GetCurrentProcessId()));
	int result = 2;
	try {
		result = Run(generated);
	} catch (const std::exception& e) {
		std::printf("CONTROL broken: %s\n", e.what());
	}
	std::error_code ec;
	std::filesystem::remove_all(generated, ec);
	return result;
}
