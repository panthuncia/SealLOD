// SlabGpuTests (docs/material/Slab_Implementation_Plan.md P1.5): slabClosureEval.hlsli, compiled with the vendored DXC and run
// on WARP, against SlabCore's f64 SlabReferenceModel over a parameter grid and a direction sweep. Both sides get the same
// directional-albedo terms (SlabCore's quadratures), so the comparison isolates the closed-form BSDF and its float32 error
// from table resolution, which the in-app furnace (P1.6) measures. Plain D3D12: no renderer device or shader cache.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <array>
#include <cstring>
#include <future>
#include <string>
#include <vector>

#include <ORGMaterials/Slab/SlabReference.h>
#include <ORGMaterials/Slab/SlabGlint.h>
#include <ORGMaterials/Slab/SlabStorage.h>
#include "SlabGpuHarness.h"
#include <ORGMaterials/MaterialBindingSpans.h>

using namespace org::materials::slab;
using namespace slab_gpu_test;

namespace {

	// Mirrors SlabGpuCase in tests/data/slab_gpu_test.hlsl.
	struct SlabGpuCase {
		float diffuseAlbedoAlpha[4];
		float f0Sigma[4];
		float f90[4];
		float l[4];
		float v[4];
		float ggx[4];
		float specularAverage[4];
		float fon[4];
	};
	static_assert(sizeof(SlabGpuCase) == 128);

	struct Expected {
		Vec3 value;
		std::string label;
	};

	Vec3 Direction(double thetaDegrees, double phiDegrees) {
		const double theta = thetaDegrees * kPi / 180.0;
		const double phi = phiDegrees * kPi / 180.0;
		return { std::sin(theta) * std::cos(phi), std::sin(theta) * std::sin(phi), std::cos(theta) };
	}

	void BuildCases(std::vector<SlabGpuCase>& cases, std::vector<Expected>& expected) {
		const Vec3 f0s[] = { Splat(0.04), { 1.0, 0.78, 0.34 }, { 0.2, 0.5, 0.9 } };
		const Vec3 f90s[] = { Splat(1.0), Splat(0.5) };
		const double roughnesses[] = { 0.06, 0.2, 0.5, 1.0 };
		const Vec3 diffuses[] = { Splat(0.8), Splat(0.0), { 0.7, 0.08, 0.05 } };
		const double sigmas[] = { 0.0, 0.5, 1.0 };
		const double thetas[] = { 0.0, 30.0, 60.0, 85.0 };
		const double phis[] = { 0.0, 90.0, 180.0 };
		for (const Vec3& f0 : f0s) {
			for (const Vec3& f90 : f90s) {
				for (double roughness : roughnesses) {
					for (const Vec3& diffuse : diffuses) {
						for (double sigma : sigmas) {
							SlabParameters p;
							p.diffuseAlbedo = diffuse;
							p.f0 = f0;
							p.f90 = f90;
							p.roughness = roughness;
							p.diffuseRoughness = sigma;
							const SlabReferenceModel model(p);
							const Vec3 average = model.SpecularAverageAlbedo();
							for (double thetaV : thetas) {
								for (double thetaL : thetas) {
									for (double phi : phis) {
										const Vec3 v = Direction(thetaV, 0.0);
										const Vec3 l = Direction(thetaL, phi);
										const GgxAlbedoTerms tv = GgxDirectionalAlbedoTerms(model.Alpha(), v.z);
										const GgxAlbedoTerms tl = GgxDirectionalAlbedoTerms(model.Alpha(), l.z);
										SlabGpuCase c{};
										const auto put = [](float* out, Vec3 a, double w) {
											out[0] = float(a.x); out[1] = float(a.y); out[2] = float(a.z); out[3] = float(w);
										};
										put(c.diffuseAlbedoAlpha, diffuse, model.Alpha());
										put(c.f0Sigma, f0, sigma);
										put(c.f90, f90, 0.0);
										put(c.l, l, 0.0);
										put(c.v, v, 0.0);
										c.ggx[0] = float(tv.a); c.ggx[1] = float(tv.b); c.ggx[2] = float(tl.a); c.ggx[3] = float(tl.b);
										put(c.specularAverage, average, 1.0 - model.GgxAverageAlbedo());
										c.fon[0] = float(FonDirectionalAlbedo(sigma, v.z));
										c.fon[1] = float(FonDirectionalAlbedo(sigma, l.z));
										c.fon[2] = float(FonAverageAlbedo(sigma));
										cases.push_back(c);
										char label[192];
										std::snprintf(label, sizeof(label), "f0 (%.2f %.2f %.2f) f90 %.1f r %.2f rho (%.2f %.2f %.2f) sigma %.1f thV %.0f thL %.0f phi %.0f",
											f0.x, f0.y, f0.z, f90.x, roughness, diffuse.x, diffuse.y, diffuse.z, sigma, thetaV, thetaL, phi);
										expected.push_back({ model.Evaluate(l, v), label });
									}
								}
							}
						}
					}
				}
			}
		}
	}

	// Mirror StorageCase and StorageResult in tests/data/slab_storage_test.hlsl.
	struct SlabStoredCoverCheck {
		StoredCover cover;
		SlabHeader header;
		StoredFuzz fuzz;
		GlintParameters glint;
		std::array<double, 2> uv, dUVdx, dUVdy;
	};

	struct StorageCase {
		float transmittanceCoverage[4];
		float f0Roughness[4];
		float normal[4];
		uint32_t fields[4];
		uint32_t flags[4];
		float fuzzColorWeight[4];
		float fuzzRoughness[4];
		float glintParameters[4]; // density, microRoughness, filterWidth, glint flag
		float glintUv[4];         // uv, dUVdx
		float glintDUVdy[4];
	};
	struct StorageResult {
		uint32_t halves[4];
		uint32_t header;
		uint32_t headerRoundTrip;
		uint32_t fuzz[2];
		float decodedNormal[4];
		uint32_t glint[4];        // SlabEncodeGlint(SlabGlintPrepare(...))
		uint32_t glintRoundTrip[4]; // SlabEncodeGlint(SlabDecodeGlint(glint))
	};
	static_assert(sizeof(StorageCase) == 160 && sizeof(StorageResult) == 80);

	// P3.5: slabStorage.hlsli packs what SlabStorage.h packs. Header bits must match exactly. The stored halves may differ by
	// one ULP: WARP's f32tof16 truncates where the CPU rounds to nearest even, which doubles the octahedral normal's error to
	// 1.9e-3 rad (0.11 degrees) measured; the bound is 2.5e-3 rad (SlabStorage.h).
	void RunStorageTest() {
		std::vector<StorageCase> cases;
		std::vector<SlabStoredCoverCheck> checks;
		uint32_t state = 777u;
		auto next = [&]() {
			state = state * 1664525u + 1013904223u;
			return (state >> 8) / 16777216.0;
		};
		for (uint32_t i = 0; i < 4096; ++i) {
			StoredCover cover;
			cover.transmittance = { next(), next(), next() };
			cover.coverage = next();
			cover.f0 = next() * 0.2;
			cover.baseRoughness = next();
			cover.baseNormal = DirectionFromAngles(std::acos(2.0 * next() - 1.0), 2.0 * kPi * next());
			if (i < 6) { // the poles and axes, where the octahedral fold has its edges
				const Vec3 axes[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
				cover.baseNormal = axes[i];
			}
			SlabHeader header{ kSlabStorageLayoutVersion, 1 + i % 4, i % 6, (i / 4) % 3, 1 + (i / 3) % 7, (i & 8) != 0, (i & 16) != 0, (i & 64) != 0,
				(i & 128) != 0, (i & 32) != 0, (i & 256) != 0, (i & 512) != 0 ? 16u + (i >> 10) % 16u : 0u };
			StoredFuzz fuzz;
			fuzz.color = { float(next()), float(next() * next()), float(next()) };
			fuzz.weight = float(next());
			fuzz.roughness = float(next());
			StorageCase c{};
			c.transmittanceCoverage[0] = float(cover.transmittance.x);
			c.transmittanceCoverage[1] = float(cover.transmittance.y);
			c.transmittanceCoverage[2] = float(cover.transmittance.z);
			c.transmittanceCoverage[3] = float(cover.coverage);
			c.f0Roughness[0] = float(cover.f0);
			c.f0Roughness[1] = float(cover.baseRoughness);
			c.normal[0] = float(cover.baseNormal.x);
			c.normal[1] = float(cover.baseNormal.y);
			c.normal[2] = float(cover.baseNormal.z);
			c.fields[0] = header.closureCount;
			c.fields[1] = header.programTemplate;
			c.fields[2] = header.tier;
			c.fields[3] = header.basisCount;
			c.flags[0] = header.multipleNormals;
			c.flags[1] = header.coloredTransmission;
			c.flags[2] = header.written;
			c.flags[3] = header.fuzz;
			c.fuzzColorWeight[0] = float(fuzz.color.x);
			c.fuzzColorWeight[1] = float(fuzz.color.y);
			c.fuzzColorWeight[2] = float(fuzz.color.z);
			c.fuzzColorWeight[3] = float(fuzz.weight);
			c.fuzzRoughness[0] = float(fuzz.roughness);
			c.fuzzRoughness[1] = header.domain ? 1.0f : 0.0f;
			c.fuzzRoughness[2] = float(header.extensionKind);
			// A glint context from log-uniform densities (1e2 to 1e10 per UV area) and footprints (1e-6 to 1e-1 UV per pixel).
			GlintParameters glint;
			glint.density = float(std::pow(10.0, 2.0 + 8.0 * next()));
			glint.microRoughness = float(std::pow(10.0, -3.0 + 2.5 * next()));
			glint.filterWidth = float(0.5 + 2.0 * next());
			const double footprint = std::pow(10.0, -6.0 + 5.0 * next());
			const std::array<double, 2> uv = { float(4.0 * next()), float(-2.0 + 4.0 * next()) };
			const std::array<double, 2> dUVdx = { float(footprint * (next() - 0.5)), float(footprint * (next() - 0.5)) };
			const std::array<double, 2> dUVdy = { float(footprint * (next() - 0.5)), float(footprint * (next() - 0.5)) };
			c.glintParameters[0] = float(glint.density);
			c.glintParameters[1] = float(glint.microRoughness);
			c.glintParameters[2] = float(glint.filterWidth);
			c.glintParameters[3] = float(header.glint);
			c.glintUv[0] = float(uv[0]);
			c.glintUv[1] = float(uv[1]);
			c.glintUv[2] = float(dUVdx[0]);
			c.glintUv[3] = float(dUVdx[1]);
			c.glintDUVdy[0] = float(dUVdy[0]);
			c.glintDUVdy[1] = float(dUVdy[1]);
			cases.push_back(c);
			checks.push_back({ cover, header, fuzz, glint, uv, dUVdx, dUVdy });
		}
		const std::vector<uint8_t> bytes = RunOnGpu(CompileComputeShader(SLAB_STORAGE_TEST_SHADER, SLAB_GPU_TEST_INCLUDE_DIR), { Bytes(cases) },
			cases.size() * sizeof(StorageResult), static_cast<uint32_t>((cases.size() + 63) / 64));
		std::vector<StorageResult> results(cases.size());
		std::memcpy(results.data(), bytes.data(), bytes.size());

		size_t failures = 0;
		uint32_t worstUlps = 0;
		uint32_t worstFuzzSteps = 0;
		double worstGlintPosition = 0.0;
		double worstAngle = 0.0;
		for (size_t i = 0; i < cases.size(); ++i) {
			const StorageResult& r = results[i];
			const uint32_t expectedHeader = EncodeSlabHeader(checks[i].header);
			const std::array<uint16_t, 8> cpu = EncodeCover(checks[i].cover);
			uint32_t ulps = 0;
			for (size_t h = 0; h < 8; ++h) {
				const uint16_t gpu = static_cast<uint16_t>(r.halves[h / 2] >> (16 * (h % 2)));
				// Same-sign halves are ordered by magnitude bits; a sign mismatch only happens at +-0.
				const int a = (gpu & 0x8000) ? -int(gpu & 0x7fff) : int(gpu);
				const int b = (cpu[h] & 0x8000) ? -int(cpu[h] & 0x7fff) : int(cpu[h]);
				ulps = (std::max)(ulps, uint32_t(std::abs(a - b)));
			}
			worstUlps = (std::max)(worstUlps, ulps);
			const Vec3 n{ r.decodedNormal[0], r.decodedNormal[1], r.decodedNormal[2] };
			const double angle = std::acos(std::clamp(Dot(Normalize(n), checks[i].cover.baseNormal), -1.0, 1.0));
			worstAngle = (std::max)(worstAngle, angle);
			// The fuzz record's 10-bit fields: float32 and the GPU's round may land a half-step tie one way or the other.
			const std::array<uint32_t, 2> cpuFuzz = EncodeFuzz(checks[i].fuzz);
			uint32_t fuzzSteps = 0;
			for (int word = 0; word < 2; ++word) {
				for (int field = 0; field < 3; ++field) {
					const int a = int((r.fuzz[word] >> (10 * field)) & 1023u), b = int((cpuFuzz[word] >> (10 * field)) & 1023u);
					fuzzSteps = (std::max)(fuzzSteps, uint32_t(std::abs(a - b)));
				}
			}
			worstFuzzSteps = (std::max)(worstFuzzSteps, fuzzSteps);
			// The glint context (P5b.2), prepared in float on the GPU against double here. The position's float error grows
			// with its magnitude before wrapping (uv sqrt(density) / 2^level, up to 4e5 cells where the footprint is far below
			// a cell): allowed as 1e-6 relative of that magnitude plus two fraction steps. The level and the footprint's halves
			// must agree (one ULP for the truncating f32tof16), the blend and microroughness codes within one step, and the
			// GPU's decode must re-encode to the same bits.
			const GlintContext cpuGlint = PrepareGlintContext(checks[i].glint, checks[i].uv, checks[i].dUVdx, checks[i].dUVdy);
			const GlintContext gpuGlint = DecodeGlint({ r.glint[0], r.glint[1], r.glint[2], r.glint[3] });
			const double magnitude = std::abs(checks[i].uv[0]) * std::sqrt(checks[i].glint.density) / std::ldexp(1.0, int(cpuGlint.level))
				+ std::abs(checks[i].uv[1]) * std::sqrt(checks[i].glint.density) / std::ldexp(1.0, int(cpuGlint.level));
			double positionError = 0.0;
			for (int a = 0; a < 2; ++a) {
				const double x = double(cpuGlint.cell[a]) + cpuGlint.fraction[a], y = double(gpuGlint.cell[a]) + gpuGlint.fraction[a];
				positionError = (std::max)(positionError, std::abs(std::remainder(x - y, double(kGlintPeriodCells))));
			}
			const std::array<uint32_t, 4> cpuBits = EncodeGlint(cpuGlint);
			const auto halfSteps = [](uint32_t a, uint32_t b) {
				return uint32_t(std::abs(int(a & 0x7fffu) - int(b & 0x7fffu)));
			};
			const uint32_t glintHalfUlps = (std::max)({ halfSteps(r.glint[2], cpuBits[2]), halfSteps(r.glint[2] >> 16, cpuBits[2] >> 16),
				halfSteps(r.glint[3], cpuBits[3]) });
			const int blendSteps = std::abs(int((r.glint[3] >> 16) & 0xffu) - int((cpuBits[3] >> 16) & 0xffu));
			const int microSteps = std::abs(int(r.glint[3] >> 24) - int(cpuBits[3] >> 24));
			const bool glintRoundTrip = std::equal(std::begin(r.glint), std::end(r.glint), std::begin(r.glintRoundTrip));
			const bool glintOk = gpuGlint.level == cpuGlint.level && positionError <= 1.0e-6 * magnitude + 2.0 / 2048.0 && glintHalfUlps <= 1
				&& blendSteps <= 1 && microSteps <= 1 && glintRoundTrip;
			worstGlintPosition = (std::max)(worstGlintPosition, positionError / (1.0e-6 * magnitude + 2.0 / 2048.0));
			if (!glintOk && failures++ < 10) {
				std::printf("FAIL storage case %zu glint: level %u (cpu %u), position %.3g (bound %.3g), %u half ulps, blend %d, micro %d, round trip %d\n", i,
					gpuGlint.level, cpuGlint.level, positionError, 1.0e-6 * magnitude + 2.0 / 2048.0, glintHalfUlps, blendSteps, microSteps, int(glintRoundTrip));
			}
			if (r.header != expectedHeader || r.headerRoundTrip != 1 || ulps > 1 || angle > 2.5e-3 || fuzzSteps > 1) {
				if (failures++ < 10) {
					std::printf("FAIL storage case %zu: header %08x (cpu %08x, round trip %u), %u ulps, normal error %.3g rad\n", i, r.header,
						expectedHeader, r.headerRoundTrip, ulps, angle);
				}
			}
		}
		std::printf("%zu storage cases, worst half difference %u ulp, worst normal error %.3g rad, worst fuzz field difference %u step\n", cases.size(),
			worstUlps, worstAngle, worstFuzzSteps);
		std::printf("glint contexts: worst position error %.3g of its bound\n", worstGlintPosition);
		Require(failures == 0, std::to_string(failures) + " storage cases outside tolerance");
	}

	// Mirror SpanCase and SpanResult in tests/data/slab_binding_span_test.hlsl.
	struct SpanCase {
		uint32_t offset, roleMask, role, unused;
	};
	struct SpanResult {
		uint32_t found, index, descriptor, streamingID;
		uint32_t sampler, role, uvSet, channels;
	};

	// P3.3: slabBindingSpan.hlsli finds a role's entry where MaterialBindingSpans.h places it. Spans of up to 30 entries (all
	// six OpenPBR roles and 24 program roles) packed into one table; every role 0-31 of every span is looked up, bound or not.
	void RunBindingSpanTest() {
		using namespace ::org::materials;
		uint32_t state = 4242u;
		auto next = [&]() { state = state * 1664525u + 1013904223u; return state >> 8; };
		std::vector<MaterialBindingSpanEntry> table(1); // row 0 reserved
		struct Placed { uint32_t offset; MaterialBindingSpan span; };
		std::vector<Placed> spans;
		for (uint32_t m = 0; m < 512; ++m) {
			// The first spans are the extremes: empty, role 0 only, role 31 only, every role.
			uint32_t mask = m == 0 ? 0u : m == 1 ? 1u : m == 2 ? 0x80000000u : m == 3 ? 0xFFFFFF3Fu : (next() & 0x3Fu) | ((next() << 8u) & 0xFFFFFF00u);
			std::vector<MaterialBindingSpanEntry> entries;
			for (uint32_t role = 0; role < kMaterialBindingRoleCount; ++role) {
				if (!((mask >> role) & 1u)) continue;
				const uint32_t channels[4] = { next() & 3u, next() & 3u, next() & 3u, next() & 3u };
				entries.push_back({ next(), next() & 0xFFFu, next() % 3u == 0u ? 0u : next(),
					PackMaterialBindingRole(role, next() & 7u, PackMaterialBindingChannels(channels)) });
			}
			std::reverse(entries.begin(), entries.end());
			auto span = BuildMaterialBindingSpan(std::move(entries));
			const uint32_t offset = static_cast<uint32_t>(table.size());
			table.insert(table.end(), span.entries.begin(), span.entries.end());
			spans.push_back({ offset, std::move(span) });
		}
		std::vector<SpanCase> cases;
		for (const auto& placed : spans)
			for (uint32_t role = 0; role < kMaterialBindingRoleCount; ++role) cases.push_back({ placed.offset, placed.span.roleMask, role, 0u });
		const std::vector<uint8_t> bytes = RunOnGpu(CompileComputeShader(SLAB_BINDING_SPAN_TEST_SHADER, SLAB_GPU_TEST_INCLUDE_DIR),
			{ Bytes(cases), Bytes(table) }, cases.size() * sizeof(SpanResult), static_cast<uint32_t>((cases.size() + 63) / 64));
		std::vector<SpanResult> results(cases.size());
		std::memcpy(results.data(), bytes.data(), bytes.size());
		size_t failures = 0;
		for (size_t i = 0; i < cases.size(); ++i) {
			const SpanCase& c = cases[i];
			const SpanResult& r = results[i];
			const bool found = MaterialBindingSpanHasRole(c.roleMask, c.role);
			const uint32_t index = MaterialBindingSpanIndex(c.roleMask, c.role);
			bool ok = r.found == (found ? 1u : 0u) && r.index == index;
			if (ok && found) {
				const MaterialBindingSpanEntry& e = table[c.offset + index];
				uint32_t channels = 0;
				for (uint32_t k = 0; k < 4; ++k) channels |= MaterialBindingEntryChannel(e, k) << (8u * k);
				ok = MaterialBindingEntryRole(e) == c.role && r.descriptor == e.descriptorIndex && r.streamingID == e.streamingTextureID &&
					r.sampler == e.samplerIndex && r.role == c.role && r.uvSet == MaterialBindingEntryUvSet(e) && r.channels == channels;
			}
			if (!ok && failures++ < 10) {
				std::printf("FAIL span case %zu: mask %08x role %u: gpu found %u index %u role %u, cpu found %d index %u\n", i, c.roleMask, c.role,
					r.found, r.index, r.role, found ? 1 : 0, index);
			}
		}
		std::printf("%zu binding span lookups over %zu table rows\n", cases.size(), table.size());
		Require(failures == 0, std::to_string(failures) + " binding span lookups differ from the CPU");
	}

} // namespace

int main() {
	try {
		// The storage check runs on its own WARP device alongside the BSDF grid.
		std::future<void> storage = std::async(std::launch::async, RunStorageTest);
		std::future<void> spans = std::async(std::launch::async, RunBindingSpanTest);
		std::vector<SlabGpuCase> cases;
		std::vector<Expected> expected;
		BuildCases(cases, expected);
		const std::vector<uint8_t> bytes = RunOnGpu(CompileComputeShader(SLAB_GPU_TEST_SHADER, SLAB_GPU_TEST_INCLUDE_DIR), { Bytes(cases) },
			cases.size() * sizeof(float) * 4, static_cast<uint32_t>((cases.size() + 63) / 64));
		std::vector<float> values(cases.size() * 4);
		std::memcpy(values.data(), bytes.data(), bytes.size());

		// float32 against f64 on the same terms: relative to the case's largest channel, plus an absolute floor for the
		// near-zero values a black diffuse or a grazing pair gives. Hand-set; the measured maximum is printed.
		constexpr double kRelative = 2.0e-4;
		constexpr double kAbsolute = 1.0e-6;
		double worst = 0.0;
		size_t worstIndex = 0;
		size_t failures = 0;
		for (size_t i = 0; i < cases.size(); ++i) {
			const Vec3 r = expected[i].value;
			const double gpu[3] = { values[i * 4 + 0], values[i * 4 + 1], values[i * 4 + 2] };
			const double ref[3] = { r.x, r.y, r.z };
			const double scale = (std::max)({ std::abs(r.x), std::abs(r.y), std::abs(r.z) });
			for (int c = 0; c < 3; ++c) {
				const double error = std::abs(gpu[c] - ref[c]);
				const double relative = error / (std::max)(scale, 1.0e-30);
				if (error > kRelative * scale + kAbsolute || !std::isfinite(gpu[c])) {
					if (failures++ < 10) {
						std::printf("FAIL %s ch%d: gpu %.9g ref %.9g\n", expected[i].label.c_str(), c, gpu[c], ref[c]);
					}
				}
				if (scale > 1.0e-3 && relative > worst) {
					worst = relative;
					worstIndex = i;
				}
			}
		}
		std::printf("%zu cases, worst relative error %.3g (%s)\n", cases.size(), worst, expected[worstIndex].label.c_str());
		Require(failures == 0, std::to_string(failures) + " channels outside tolerance");
		storage.get();
		spans.get();
		std::puts("SlabGpuTests passed");
		return 0;
	}
	catch (const std::exception& e) {
		std::fprintf(stderr, "SlabGpuTests failed: %s\n", e.what());
		return 1;
	}
}
