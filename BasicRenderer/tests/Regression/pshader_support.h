#pragma once

// Shared by the pshader_* tests (review 2026-12-26, round 4): production HLSL functions behind a wrapper kernel, run once over many
// cases on WARP (SlabGpuHarness.h) and compared with CPU references in double.
//
// A program takes a group name, then an optional seed and an optional count multiplier. Exit codes: 0 pass, 1 bug, 2 broken control or
// setup.

#include "SlabGpuHarness.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace pshader {

	inline constexpr double kPi = 3.14159265358979323846;

	// pshader_case.hlsli.
	struct Case {
		uint32_t op[4]{};
		float a[4]{};
		float b[4]{};
		float c[4]{};
		float d[4]{};
	};
	static_assert(sizeof(Case) == 80);

	struct Result {
		uint32_t bits[8]{};

		float F(int i) const { return std::bit_cast<float>(bits[i]); }
		uint32_t U(int i) const { return bits[i]; }
	};
	static_assert(sizeof(Result) == 32);

	struct V3 {
		double x = 0.0, y = 0.0, z = 0.0;
	};
	inline V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
	inline V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
	inline V3 operator*(V3 a, double s) { return { a.x * s, a.y * s, a.z * s }; }
	inline double Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
	inline V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
	inline double Length(V3 a) { return std::sqrt(Dot(a, a)); }
	inline V3 Normalize(V3 a) { return a * (1.0 / Length(a)); }
	inline V3 Vec(const Result& r, int first = 0) { return { r.F(first), r.F(first + 1), r.F(first + 2) }; }

	// A frame about n, by projection (not the construction the shaders use).
	inline void Frame(V3 n, V3& t, V3& b) {
		const V3 helper = std::abs(n.x) < 0.6 ? V3{ 1, 0, 0 } : V3{ 0, 1, 0 };
		t = Normalize(helper - n * Dot(helper, n));
		b = Cross(n, t);
	}

	inline void Set(float (&to)[4], V3 v, double w = 0.0) {
		to[0] = float(v.x);
		to[1] = float(v.y);
		to[2] = float(v.z);
		to[3] = float(w);
	}
	inline void Set(float (&to)[4], double x, double y = 0.0, double z = 0.0, double w = 0.0) { Set(to, V3{ x, y, z }, w); }

	class Rng {
	public:
		explicit Rng(uint64_t seed) : m_state(seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {}

		uint32_t Next() { // splitmix64, high half
			m_state += 0x9E3779B97F4A7C15ull;
			uint64_t z = m_state;
			z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
			z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
			return uint32_t((z ^ (z >> 31)) >> 32);
		}
		// [0, 1) in steps of 2^-24, what the shaders' generators return.
		float Unit() { return float(Next() >> 8) * (1.0f / 16777216.0f); }
		double Range(double lo, double hi) { return lo + (hi - lo) * Unit(); }
		// Log-uniform.
		double Log(double lo, double hi) { return lo * std::pow(hi / lo, double(Unit())); }
		uint32_t Below(uint32_t n) { return Next() % n; }
		V3 Direction() {
			const double z = Range(-1.0, 1.0), phi = Range(0.0, 2.0 * kPi), s = std::sqrt(std::max(0.0, 1.0 - z * z));
			return { s * std::cos(phi), s * std::sin(phi), z };
		}

	private:
		uint64_t m_state;
	};

	class Report {
	public:
		uint64_t seed = 1;
		uint32_t scale = 1;

		// The harness or the property's own easy case does not hold: nothing after it means anything.
		void Control(bool ok, const char* format, ...) {
			if (ok) {
				return;
			}
			va_list args;
			va_start(args, format);
			std::printf("CONTROL broken: ");
			std::vprintf(format, args);
			std::printf("\n");
			va_end(args);
			throw ControlBroken{};
		}
		void ControlOk() {
			std::printf("CONTROL ok\n");
			std::fflush(stdout);
		}
		// One failure of a property; the first ten of each are printed.
		void Bug(const char* property, const char* format, ...) {
			const int count = ++m_failures[property];
			if (count > 10) {
				return;
			}
			va_list args;
			va_start(args, format);
			std::printf("BUG %s (seed %llu): ", property, static_cast<unsigned long long>(seed));
			std::vprintf(format, args);
			std::printf("\n");
			va_end(args);
		}
		bool Finite(const char* property, const Result& r, int count, size_t index) {
			for (int i = 0; i < count; ++i) {
				if (!std::isfinite(r.F(i))) {
					Bug(property, "expected finite values, got %g in component %d of case %zu", r.F(i), i, index);
					return false;
				}
			}
			return true;
		}
		int Exit() const {
			for (const auto& [property, count] : m_failures) {
				std::printf("%s: %d failures\n", property.c_str(), count);
			}
			return m_failures.empty() ? 0 : 1;
		}

		struct ControlBroken {};

	private:
		std::map<std::string, int> m_failures;
	};

	struct Kernel {
		std::vector<uint8_t> dxil;

		Kernel(const wchar_t* path, const std::vector<std::wstring>& defines = {}) {
			const std::vector<std::wstring> includes = { PSHADER_TEST_DIR, PSHADER_DATA_DIR, PSHADER_BR_SHADERS_DIR, GPU_TEST_INCLUDE_DIR,
				MODULE_ABI_INCLUDE_DIR, HAIR_INCLUDE_DIR };
			dxil = slab_gpu_test::CompileComputeShader(path, includes, defines, nullptr, L"cs_6_6");
		}

		// extra: the root SRVs after t0.
		std::vector<Result> Run(const std::vector<Case>& cases, const std::vector<std::vector<uint8_t>>& extra = {}) const {
			std::vector<Result> all;
			all.reserve(cases.size());
			constexpr size_t kBatch = 1u << 18;
			for (size_t first = 0; first < cases.size(); first += kBatch) {
				const size_t count = std::min(kBatch, cases.size() - first);
				std::vector<std::vector<uint8_t>> inputs = { slab_gpu_test::Bytes(
					std::vector<Case>(cases.begin() + ptrdiff_t(first), cases.begin() + ptrdiff_t(first + count))) };
				inputs.insert(inputs.end(), extra.begin(), extra.end());
				const std::vector<uint8_t> bytes =
					slab_gpu_test::RunOnGpu(dxil, inputs, count * sizeof(Result), uint32_t((count + 63) / 64));
				slab_gpu_test::Require(bytes.size() >= count * sizeof(Result), "the output is whole");
				const size_t at = all.size();
				all.resize(at + count);
				std::memcpy(all.data() + at, bytes.data(), count * sizeof(Result));
			}
			return all;
		}

		// Op 0 returns its arguments.
		void Echo(Report& report, const std::vector<std::vector<uint8_t>>& extra = {}) const {
			std::vector<Case> cases(100);
			for (size_t i = 0; i < cases.size(); ++i) {
				Set(cases[i].a, double(i), 0.5, -3.0, 1e30);
				Set(cases[i].b, double(i), 1.0, 2.0, 3.0);
				Set(cases[i].c, 1.0, 1.0, 1.0, 1.0);
			}
			const std::vector<Result> results = Run(cases, extra);
			for (size_t i = 0; i < cases.size(); ++i) {
				report.Control(results[i].F(0) == float(i) && results[i].F(3) == 1e30f && results[i].F(4) == float(i + 1) && results[i].F(7) == 4.0f,
					"the kernel echoes case %zu", i);
			}
		}
	};

	// Counts against expected counts. Under the null hypothesis the statistic has mean k - 1 and variance 2 (k - 1); seven deviations are
	// far past any seed. Bins expecting fewer than 8 are pooled.
	inline bool ChiSquareOk(const std::vector<double>& counts, const std::vector<double>& expected, double& statistic, double& limit) {
		statistic = 0.0;
		double poolCount = 0.0, poolExpected = 0.0;
		int bins = 0;
		for (size_t i = 0; i < counts.size(); ++i) {
			if (expected[i] < 8.0) {
				poolCount += counts[i];
				poolExpected += expected[i];
				continue;
			}
			statistic += (counts[i] - expected[i]) * (counts[i] - expected[i]) / expected[i];
			++bins;
		}
		if (poolExpected >= 8.0) {
			statistic += (poolCount - poolExpected) * (poolCount - poolExpected) / poolExpected;
			++bins;
		} else if (poolCount > poolExpected + 10.0 * std::sqrt(poolExpected + 1.0)) {
			statistic = 1e30;
		}
		const double k = std::max(bins - 1, 1);
		limit = k + 7.0 * std::sqrt(2.0 * k) + 10.0;
		return statistic <= limit;
	}
	inline bool UniformOk(const std::vector<double>& counts, double& statistic, double& limit) {
		double total = 0.0;
		for (double c : counts) {
			total += c;
		}
		return ChiSquareOk(counts, std::vector<double>(counts.size(), total / double(counts.size())), statistic, limit);
	}

	// A bin of x in [0, 1].
	inline size_t Bin(double x, size_t bins) { return size_t(std::clamp(x * double(bins), 0.0, double(bins) - 1.0)); }
	// phi / 2 pi in [0, 1).
	inline double Turn(double y, double x) {
		const double t = std::atan2(y, x) / (2.0 * kPi);
		return t < 0.0 ? t + 1.0 : t;
	}

	using Groups = std::map<std::string, std::function<void(Report&)>>;

	inline int Main(int argc, char** argv, const Groups& groups) {
		const auto group = argc > 1 ? groups.find(argv[1]) : groups.end();
		if (group == groups.end()) {
			std::printf("usage: <group> [seed] [scale]; groups:");
			for (const auto& [name, body] : groups) {
				std::printf(" %s", name.c_str());
			}
			std::printf("\n");
			return 2;
		}
		Report report;
		if (argc > 2) {
			report.seed = std::strtoull(argv[2], nullptr, 10);
		}
		if (argc > 3) {
			report.scale = std::clamp(uint32_t(std::strtoul(argv[3], nullptr, 10)), 1u, 64u);
		}
		try {
			group->second(report);
			return report.Exit();
		} catch (const Report::ControlBroken&) {
			return 2;
		} catch (const std::exception& error) {
			std::printf("setup failed: %.2000s\n", error.what());
			return 2;
		}
	}

} // namespace pshader
