// slab-F1 (round 8): light transmitted through a closure under a coat is multiplied by the coat's interreflection scale for the base's
// specular reflection, so a clear coat over rough clear glass darkens what is seen through it, the more the rougher the glass.
//
// Expected value: the view ray crosses the coat once, before it reaches the glass, and the transmitted light leaves on the other side. The coat
// therefore takes its own reflection once, 1 - 0.04 at normal incidence (Schlick, index 1.5), whatever the roughness beneath. SlabCore's
// TransmissionThroughput and slabSurface.hlsli SlabSurfaceTransmissionThroughput say the same: weight times each cover's tau(v).
// Raster's factor also has the glass' own 1 - specular albedo, so it is compared to 0.96 times the uncoated rough glass'.
// Two partial coats pass the product of what each does, 1 - presence * 0.04. Light that leaves a subsurface medium beneath a coat is no crossing: it
// takes the attenuation of the diffuse lobe the medium stands in for, checked against that lobe's own, summed over cosine-weighted lights.
// Controls: the coat's own transmission is 0.96, and the coat over smooth glass (whose interreflection scale is nearly 1) passes it.
//
// GPU (WARP), one dispatch of one thread. Exit codes: 0 pass, 1 bug, 2 broken control or setup.

#include "SlabGpuHarness.h"

#include <ORGMaterials/MaterialKinds.h>
#include <ORGMaterials/Slab/SlabTables.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>

namespace {

	using slab_gpu_test::Bytes;

	constexpr float kCoat = 0.96f, kTolerance = 0.03f;
	constexpr size_t kResultWords = 36, kPoolWords = 1024;

	bool Near(float a, float b) { return std::abs(a - b) <= kTolerance; }

	int Run(const std::filesystem::path& generated) {
		// SPECULAR_TRANSMISSION is a registered kind: the shaders need the dispatch every host generates, not the staged stub.
		if (!org::materials::CloseKindsAndWriteDispatch(generated / "MaterialsKinds", {}).written) {
			std::printf("CONTROL broken: cannot write the registered kinds' dispatch\n");
			return 2;
		}
		const std::vector<std::wstring> includes = { generated.wstring(), GPU_TEST_INCLUDE_DIR };
		const std::vector<uint8_t> shader = slab_gpu_test::CompileComputeShader(SLAB_COATED_ROUGH_TRANSMISSION_SHADER, includes);
		const std::vector<float> inputs = { 0.06f, 0.5f, 0.0f, 0.0f };
		const org::materials::slab::SlabTables& tables = org::materials::slab::BakedSlabTables();
		const std::vector<uint8_t> out = slab_gpu_test::RunOnGpu(shader, { Bytes(inputs), Bytes(tables.ggx), Bytes(tables.fon), Bytes(tables.fuzz) },
			(kResultWords + kPoolWords) * sizeof(uint32_t), 1);
		float r[kResultWords];
		std::memcpy(r, out.data(), sizeof(r));
		const float coat = r[0], smooth = r[4], rough = r[8], rasterSmooth = r[12], rasterRough = r[16], rasterBare = r[20];
		const float twoCoats = r[24], medium = r[28], diffuseLobe = r[32];

		if (!Near(coat, kCoat) || !Near(smooth, kCoat) || !(rasterBare > 0.5f) || !(rasterSmooth > 0.5f) || !(diffuseLobe > 0.05f && diffuseLobe < 0.6f)) {
			std::printf("CONTROL broken: the coat passes %.4f and the transfer over smooth glass is %.4f, expected %.4f; raster passes %.4f through coated "
						"smooth glass and %.4f through bare rough glass; the diffuse lobe keeps %.4f under a coat of transmittance 0.5\n",
				coat, smooth, kCoat, rasterSmooth, rasterBare, diffuseLobe);
			return 2;
		}
		std::printf("CONTROL ok\n");
		int result = 0;
		if (!Near(rough, kCoat)) {
			std::printf("BUG slab-F1: the transmission transfer under a clear coat, base roughness 0.5: expected %.4f, got %.4f\n", kCoat, rough);
			result = 1;
		}
		if (!Near(rasterRough, kCoat * rasterBare)) {
			std::printf("BUG slab-F1: raster's background through coated glass of roughness 0.5: expected %.4f, got %.4f\n", kCoat * rasterBare, rasterRough);
			result = 1;
		}
		const float expectedTwo = (1.0f - 0.5f * 0.04f) * (1.0f - 0.75f * 0.04f);
		if (!Near(twoCoats, expectedTwo)) {
			std::printf("BUG slab-F1: the transfer under two partial coats: expected %.4f, got %.4f\n", expectedTwo, twoCoats);
			result = 1;
		}
		if (std::abs(medium - diffuseLobe) > 0.01f) {
			std::printf("BUG slab-F1: a coat over a subsurface medium: expected the diffuse lobe's %.4f, got %.4f\n", diffuseLobe, medium);
			result = 1;
		}
		if (result == 0) std::printf("PASS\n");
		return result;
	}
}

int main() {
	const std::filesystem::path generated =
		std::filesystem::temp_directory_path() / ("Regression_slab8_coated_rough_transmission-" + std::to_string(GetCurrentProcessId()));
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
