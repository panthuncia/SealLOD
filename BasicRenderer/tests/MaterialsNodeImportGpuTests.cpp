// MaterialsNodeImportGpuTests (docs/material/Materials_Overhaul_Plan.md §4.3, OP3 stage 1): the MaterialX node functions
// imported by MaterialsNodeImport (Plugins/Materials/shaders/include/mxStdlib.hlsli), compiled with the vendored DXC and run
// on WARP, against their C++ twins (the same generated source compiled as C++ in SlabCore, EvaluateImported).
//
// Every imported function is called through the generated dispatch (mxStdlibDispatch.hlsli), so every one is instantiated;
// the shader is also compiled at the renderer's default profile (cs_6_6) to check the library there. Inputs are seeded random
// values per parameter, a third of them on a quarter grid (noise cell boundaries), gradients zero or small, and edge cases
// (NaN, values beyond int range) for the noise inputs, which exercise D3D's float-to-int rule (mx_int).
//
// The two sides share their source, so this checks the translation's two compilations against each other (HLSL semantics
// against MaterialHlslTypes.h's), not MaterialX itself. Golden values from MaterialX's own renderer remain out of reach offline
// (plan §4.3, OP1).

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <future>
#include <random>
#include <string>
#include <vector>

#include <ORGMaterials/Graph/MaterialNodeImport.h>
#include "SlabGpuHarness.h"

using namespace org::materials::graph;
using namespace slab_gpu_test;

namespace {

	constexpr uint32_t kSamplesPerFunction = 96;

	struct Case {
		uint32_t function = 0;
		std::vector<uint32_t> in;
	};

	bool IsNoiseCoordinate(const ImportedFunction& f, const ImportedParam& p) {
		return (p.port == "texcoord" || p.port == "position") && f.node.find("noise") != std::string_view::npos;
	}

	// The input words of one sample of function f.
	std::vector<uint32_t> SampleInputs(const ImportedFunction& f, uint32_t sample, std::mt19937& rng) {
		std::uniform_real_distribution<float> wide(-2.5f, 2.5f);
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		std::uniform_real_distribution<float> gradient(-0.05f, 0.05f);
		const bool hair = f.node.find("hair") != std::string_view::npos;
		std::vector<uint32_t> words;
		for (const ImportedParam& p : ImportedParams(f)) {
			if (p.role == ImportedRole::Output) {
				continue;
			}
			const uint32_t n = ImportedTypeWords(p.type);
			for (uint32_t k = 0; k < n; ++k) {
				if (p.type == ImportedType::Integer) {
					const int32_t v = p.port == "octaves" ? int32_t(rng() % 6) : int32_t(rng() % 2);
					words.push_back(static_cast<uint32_t>(v));
					continue;
				}
				if (p.type == ImportedType::Boolean) {
					words.push_back(rng() & 1u);
					continue;
				}
				float x = wide(rng);
				if (p.role != ImportedRole::Input) {
					x = sample % 2 == 0 ? 0.0f : gradient(rng);
				} else if (p.port == "temperature") {
					x = 500.0f + 30000.0f * unit(rng);
				} else if (hair || p.port == "reflectivity" || p.port == "edge_color" || p.port == "coverage" || p.port == "roughness") {
					x = unit(rng);
				} else if (p.port == "size") {
					x = 0.05f + unit(rng);
				} else if (sample % 3 == 0) {
					x = std::floor(x * 4.0f) / 4.0f;
				}
				// Edge cases for noise coordinates: NaN, beyond int range, huge.
				if (IsNoiseCoordinate(f, p) && sample >= kSamplesPerFunction - 4) {
					const float edges[] = { std::nanf(""), 3.0e9f, -3.0e9f, 1.0e30f };
					x = edges[sample - (kSamplesPerFunction - 4)];
				}
				words.push_back(std::bit_cast<uint32_t>(x));
			}
		}
		return words;
	}

	// Integer outputs computed from a float rather than a hash may differ by one: flake's id is int(rand * 16777215), and
	// rand = float(bits) / float(0xffffffff) may differ by an ulp (D3D allows 2.5 ulp for a division). Measured 2026-12-09:
	// 9 of 192 flake samples off by one, rand itself within tolerance.
	bool FloatDerivedInteger(const ImportedFunction& f, const ImportedParam& p) {
		return (f.node == "flake2d" || f.node == "flake3d") && p.port == "id";
	}

	// Distance between the GPU's and the twin's output word of type `type`: 0 when equal (NaN matches NaN, integers and
	// booleans bit-exact unless float-derived), else the absolute difference (infinite for a mismatched class).
	double WordError(ImportedType type, uint32_t gpu, uint32_t cpu, bool floatDerived) {
		if (type == ImportedType::Integer || type == ImportedType::Boolean) {
			const int64_t d = int64_t(int32_t(gpu)) - int64_t(int32_t(cpu));
			return d == 0 || (floatDerived && (d == 1 || d == -1)) ? 0.0 : INFINITY;
		}
		const float g = std::bit_cast<float>(gpu);
		const float c = std::bit_cast<float>(cpu);
		if (std::isnan(g) || std::isnan(c)) {
			return std::isnan(g) && std::isnan(c) ? 0.0 : INFINITY;
		}
		if (std::isinf(g) || std::isinf(c)) {
			return g == c ? 0.0 : INFINITY;
		}
		return std::abs(double(g) - double(c));
	}

} // namespace

int main() {
	try {
		const auto functions = ImportedFunctions();
		const uint32_t inWords = ImportedMaxInWords();
		const uint32_t outWords = ImportedMaxOutWords();
		const uint32_t caseWords = 1 + inWords;
		const uint32_t resultWords = 1 + outWords;
		Require(!functions.empty(), "no imported functions");

		std::mt19937 rng(20261209u);
		std::vector<Case> cases;
		for (uint32_t i = 0; i < functions.size(); ++i) {
			for (uint32_t s = 0; s < kSamplesPerFunction; ++s) {
				cases.push_back({ i, SampleInputs(functions[i], s, rng) });
			}
		}
		std::vector<uint32_t> packed(cases.size() * caseWords, 0u);
		for (size_t c = 0; c < cases.size(); ++c) {
			packed[c * caseWords] = cases[c].function;
			std::copy(cases[c].in.begin(), cases[c].in.end(), packed.begin() + c * caseWords + 1);
		}

		// The renderer's default compute profile: compile only. Then cs_6_0, which every WARP runs.
		auto check66 = std::async(std::launch::async, [] {
			uint32_t instructions = 0;
			CompileComputeShader(MX_STDLIB_TEST_SHADER, std::vector<std::wstring>{ SLAB_GPU_TEST_INCLUDE_DIR }, {}, &instructions, L"cs_6_6");
			return instructions;
		});
		uint32_t instructions = 0;
		const auto shader = CompileComputeShader(MX_STDLIB_TEST_SHADER, std::vector<std::wstring>{ SLAB_GPU_TEST_INCLUDE_DIR }, {}, &instructions);
		const uint32_t instructions66 = check66.get();
		std::printf("mx_stdlib_test.hlsl: %u DXIL instructions (cs_6_0), %u (cs_6_6)\n", instructions, instructions66);
		std::fflush(stdout);

		const std::vector<uint8_t> bytes = RunOnGpu(shader, { Bytes(packed) }, cases.size() * resultWords * sizeof(uint32_t),
			static_cast<uint32_t>((cases.size() + 63) / 64));
		std::vector<uint32_t> gpu(cases.size() * resultWords);
		std::memcpy(gpu.data(), bytes.data(), bytes.size());

		// Tolerance: the twins share their source, so the differences are the intrinsics' (sin, cos, log, pow, sqrt and DXC's
		// expansions) and contraction. Absolute plus relative, for the outputs that are not O(1) (artistic_ior's extinction,
		// unpremult). Measured 2026-12-09 on WARP: worst 0.58 of this (flake3d's normal through sin, cos and sqrt), rotate2d
		// 0.41, splits 0.36 (smoothstep), noise and worley about 0.02; every other function exact. Hardware intrinsics are only
		// as precise as D3D requires, so a hardware device gets 1e-4: measured 2026-12-10 on an RTX 5070 Laptop GPU, worst 3.34 of
		// 1e-5 (artistic_ior's extinction through log), fractal2d 2.42.
		const double kAbsolute = TestDeviceIsWarp() ? 1.0e-5 : 1.0e-4;
		const double kRelative = kAbsolute;
		size_t failures = 0;
		double worstOverall = 0.0;
		for (uint32_t i = 0; i < functions.size(); ++i) {
			const ImportedFunction& f = functions[i];
			double worst = 0.0;
			for (uint32_t s = 0; s < kSamplesPerFunction; ++s) {
				const size_t c = size_t(i) * kSamplesPerFunction + s;
				const uint32_t* g = &gpu[c * resultWords];
				std::vector<uint32_t> cpu(f.outWords, 0u);
				Require(EvaluateImported(i, cases[c].in, cpu), std::string(f.function) + ": the C++ twin did not evaluate");
				if (g[0] != 1u) {
					if (failures++ < 20) {
						std::printf("FAIL %s sample %u: the GPU dispatch did not run the function\n", std::string(f.nodedef).c_str(), s);
					}
					continue;
				}
				uint32_t w = 0;
				for (const ImportedParam& p : ImportedParams(f)) {
					if (p.role != ImportedRole::Output) {
						continue;
					}
					for (uint32_t k = 0; k < ImportedTypeWords(p.type); ++k, ++w) {
						const double error = WordError(p.type, g[1 + w], cpu[w], FloatDerivedInteger(f, p));
						const bool isFloat = p.type != ImportedType::Integer && p.type != ImportedType::Boolean;
						const double scale = isFloat ? std::abs(double(std::bit_cast<float>(cpu[w]))) : 0.0;
						const double normalized = error / (kAbsolute + kRelative * (std::isfinite(scale) ? scale : 0.0));
						worst = (std::max)(worst, normalized);
						if (normalized > 1.0) {
							if (failures++ < 20) {
								std::printf("FAIL %s sample %u output %s[%u]: gpu %.9g (0x%08x) cpu %.9g (0x%08x)\n", std::string(f.nodedef).c_str(), s,
									std::string(p.port).c_str(), k, std::bit_cast<float>(g[1 + w]), g[1 + w], std::bit_cast<float>(cpu[w]), cpu[w]);
							}
						}
					}
				}
			}
			worstOverall = (std::max)(worstOverall, worst);
			std::printf("  %-40s worst %.3g of tolerance\n", std::string(f.nodedef).c_str(), worst);
		}
		std::printf("%zu functions, %zu cases: worst error %.3g of tolerance (absolute %.0e + relative %.0e)\n", functions.size(), cases.size(),
			worstOverall, kAbsolute, kRelative);
		Require(failures == 0, std::to_string(failures) + " outputs outside tolerance");
		std::puts("MaterialsNodeImportGpuTests passed");
		return 0;
	}
	catch (const std::exception& e) {
		std::fprintf(stderr, "MaterialsNodeImportGpuTests failed: %s\n", e.what());
		return 1;
	}
}
