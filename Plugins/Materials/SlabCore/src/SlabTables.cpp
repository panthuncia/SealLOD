#include "SlabCore/SlabTables.h"

#include <algorithm>
#include <execution>
#include <iterator>
#include <numeric>
#include <stdexcept>

#include "SlabKindMath.h"

namespace slab {

	namespace {
		double TableMu(const SlabTables& t, uint32_t m) { return (std::max)(double(m) / double(t.muCount - 1), 1.0e-4); }

		// slabTables.hlsli SlabTableCell: the cell and fraction of x in [lo, hi] on an n-node axis.
		void Cell(double x, double lo, double hi, uint32_t n, uint32_t& i0, double& t) {
			const double u = std::clamp((x - lo) / (hi - lo), 0.0, 1.0) * double(n - 1u);
			i0 = (std::min)(uint32_t(u), n - 2u);
			t = u - double(i0);
		}

		double ClampRoughness(const SlabTables& t, double r) { return std::clamp(r, t.minRoughness, 1.0); }

		// OpenPBR's sheen LTC table: 32 x 32 (aInv, bInv, R), mu across, fuzz roughness down.
		struct FuzzEntry {
			float aInv, bInv, reflectance;
			constexpr FuzzEntry(double a, double b, double r) : aInv(float(a)), bInv(float(b)), reflectance(float(r)) {}
		};
#define vec3 FuzzEntry
		constexpr FuzzEntry kFuzzLtcData[] = {
#include "impl/data/openpbr_ltc_data.h" // openpbr-bsdf (SLABCORE_OPENPBR_BSDF_DIR)
		};
#undef vec3
		constexpr uint32_t kFuzzLtcSize = 32;
		static_assert(std::size(kFuzzLtcData) == kFuzzLtcSize * kFuzzLtcSize);

		// Bilinear over the fuzz table's [roughness][mu] axes, channel c.
		double FuzzBilinear(const std::vector<std::array<float, 4>>& table, uint32_t roughnessCount, uint32_t muCount, double roughness, double mu, int c) {
			uint32_t r0, m0;
			double tr, tm;
			Cell(roughness, 0.0, 1.0, roughnessCount, r0, tr);
			Cell(mu, 0.0, 1.0, muCount, m0, tm);
			const size_t base = size_t(r0) * muCount + m0;
			const double lo = table[base][c] + (table[base + 1][c] - table[base][c]) * tm;
			const double hi = table[base + muCount][c] + (table[base + muCount + 1][c] - table[base + muCount][c]) * tm;
			return lo + (hi - lo) * tr;
		}
	}

	std::vector<std::array<float, 4>> BuildFuzzTable(uint32_t roughnessCount, uint32_t muCount) {
		if (roughnessCount != kFuzzLtcSize || muCount != kFuzzLtcSize) throw std::invalid_argument("the fuzz table is OpenPBR's 32 x 32");
		const size_t entries = size_t(roughnessCount) * muCount;
		std::vector<std::array<float, 4>> table(entries + roughnessCount);
		for (size_t i = 0; i < entries; ++i) {
			const FuzzEntry& e = kFuzzLtcData[i];
			table[i] = { e.aInv, e.bInv, std::clamp(e.reflectance, 0.0f, 1.0f), 0.0f };
		}
		// A = (R + X) / 2 per entry. X(mu_v) = (1 / mu_v) int R(mu_l) D_l(v) mu_l dl, D_l the LTC density of the lobe for view l
		// (in l's azimuth frame), R and the LTC as the lookup interpolates them: midpoint in mu_l, over phi in [0, pi] (the
		// integrand is even in phi). Measured against 512 x 512: within 1e-3 but at fuzz roughness 0.1 and mu 0 (0.015 on X,
		// where A is 0.85); X's cosine-weighted average equals R's within 1e-5. mu = 0 is taken at 1e-3.
		constexpr uint32_t kMuSteps = 64, kPhiSteps = 32;
		std::vector<uint32_t> rows(roughnessCount);
		std::iota(rows.begin(), rows.end(), 0u);
		std::for_each(std::execution::par, rows.begin(), rows.end(), [&](uint32_t r) {
			const double roughness = double(r) / double(roughnessCount - 1);
			std::array<std::array<double, 4>, kMuSteps> lobes{}; // (aInv, bInv, R, mu_l) at each mu_l node
			for (uint32_t i = 0; i < kMuSteps; ++i) {
				const double mu = (double(i) + 0.5) / double(kMuSteps);
				lobes[i] = { FuzzBilinear(table, roughnessCount, muCount, roughness, mu, 0), FuzzBilinear(table, roughnessCount, muCount, roughness, mu, 1),
					FuzzBilinear(table, roughnessCount, muCount, roughness, mu, 2), mu };
			}
			for (uint32_t m = 0; m < muCount; ++m) {
				const double muV = (std::max)(double(m) / double(muCount - 1), 1.0e-3);
				const double sinV = std::sqrt((std::max)(1.0 - muV * muV, 0.0));
				double sum = 0.0;
				for (const std::array<double, 4>& lobe : lobes) {
					const double aInv = lobe[0], bInv = lobe[1];
					if (aInv <= 1.0e-4) continue; // no lobe (kFuzzMinAInv)
					double density = 0.0;
					for (uint32_t j = 0; j < kPhiSteps; ++j) {
						const double phi = (double(j) + 0.5) / double(kPhiSteps) * kPi;
						// v in l's view-aligned frame; SlabKinds.cpp FuzzLtcDensity.
						const double x = sinV * std::cos(phi), y = sinV * std::sin(phi), z = muV;
						const double ox = aInv * x + bInv * z, oy = aInv * y, oz = z;
						const double len = std::sqrt(ox * ox + oy * oy + oz * oz);
						if (len > 0.0) density += (std::max)(oz / len, 0.0) * kInvPi * aInv * aInv / (std::max)(len * len * len, 1.0e-6);
					}
					sum += lobe[2] * density * lobe[3];
				}
				const double x = sum * (1.0 / kMuSteps) * (2.0 * kPi / kPhiSteps) / muV;
				const size_t i = size_t(r) * muCount + m;
				table[i][3] = float(std::clamp(0.5 * (double(table[i][2]) + x), 0.0, 1.0));
			}
		});
		// 2 int A(mu) mu dmu along each row, A as the lookup interpolates it, into the averages row.
		constexpr uint32_t kSteps = 4096;
		for (uint32_t r = 0; r < roughnessCount; ++r) {
			const double roughness = double(r) / double(roughnessCount - 1);
			double sum = 0.0;
			for (uint32_t i = 0; i < kSteps; ++i) {
				const double mu = (double(i) + 0.5) / double(kSteps);
				sum += FuzzBilinear(table, roughnessCount, muCount, roughness, mu, 3) * mu;
			}
			table[entries + r] = { float(2.0 * sum / double(kSteps)), 0.0f, 0.0f, 0.0f };
		}
		return table;
	}

	FuzzLtc LookupFuzz(const SlabTables& t, double roughness, double mu) {
		FuzzLtc ltc;
		ltc.aInv = FuzzBilinear(t.fuzz, t.fuzzRoughnessCount, t.fuzzMuCount, roughness, mu, 0);
		ltc.bInv = FuzzBilinear(t.fuzz, t.fuzzRoughnessCount, t.fuzzMuCount, roughness, mu, 1);
		ltc.reflectance = FuzzBilinear(t.fuzz, t.fuzzRoughnessCount, t.fuzzMuCount, roughness, mu, 2);
		ltc.albedo = FuzzBilinear(t.fuzz, t.fuzzRoughnessCount, t.fuzzMuCount, roughness, mu, 3);
		return ltc;
	}

	double LookupFuzzAverage(const SlabTables& t, double roughness) {
		uint32_t r0;
		double tr;
		Cell(roughness, 0.0, 1.0, t.fuzzRoughnessCount, r0, tr);
		const size_t row = size_t(t.fuzzRoughnessCount) * t.fuzzMuCount;
		return t.fuzz[row + r0][0] + (t.fuzz[row + r0 + 1][0] - t.fuzz[row + r0][0]) * tr;
	}

	SlabTables BuildSlabTables(uint32_t grid, uint32_t momentSteps) {
		SlabTables t;
		t.ggx.resize(size_t(t.roughnessCount) * t.muCount);
		t.ggxF82.resize(t.ggx.size());
		t.average.resize(t.roughnessCount);
		t.fon.resize(size_t(t.sigmaCount) * t.muCount);
		t.fuzz = BuildFuzzTable(t.fuzzRoughnessCount, t.fuzzMuCount);
		std::vector<uint32_t> rows(t.roughnessCount + t.sigmaCount);
		std::iota(rows.begin(), rows.end(), 0u);
		std::for_each(std::execution::par, rows.begin(), rows.end(), [&](uint32_t row) {
			if (row >= t.roughnessCount) {
				const uint32_t s = row - t.roughnessCount;
				const double sigma = double(s) / double(t.sigmaCount - 1);
				for (uint32_t m = 0; m < t.muCount; ++m) {
					t.fon[size_t(s) * t.muCount + m] = float(FonDirectionalAlbedoDirect(sigma, TableMu(t, m), grid));
				}
				return;
			}
			const uint32_t r = row;
			const double roughness = t.minRoughness + (1.0 - t.minRoughness) * double(r) / double(t.roughnessCount - 1);
			const double alpha = roughness * roughness;
			for (uint32_t m = 0; m < t.muCount; ++m) {
				const GgxAlbedoTerms terms = GgxDirectionalAlbedoTermsDirect(alpha, TableMu(t, m), grid);
				t.ggx[size_t(r) * t.muCount + m] = { float(terms.a), float(terms.b) };
				t.ggxF82[size_t(r) * t.muCount + m] = float(terms.c);
			}
			double moments[2] = {};
			for (uint32_t i = 0; i < momentSteps; ++i) {
				const double mu = (double(i) + 0.5) / double(momentSteps);
				const GgxAlbedoTerms terms = GgxDirectionalAlbedoTermsDirect(alpha, mu, grid);
				moments[0] += terms.a * mu;
				moments[1] += terms.b * mu;
			}
			const double scale = 2.0 / double(momentSteps);
			t.average[r] = { float(moments[0] * scale), float(moments[1] * scale) };
		});
		return t;
	}

	GgxAlbedoTerms LookupGgx(const SlabTables& t, double roughness, double mu) {
		uint32_t r0, m0;
		double tr, tm;
		Cell(ClampRoughness(t, roughness), t.minRoughness, 1.0, t.roughnessCount, r0, tr);
		Cell(mu, 0.0, 1.0, t.muCount, m0, tm);
		const size_t base = size_t(r0) * t.muCount + m0;
		GgxAlbedoTerms result;
		for (int c = 0; c < 2; ++c) {
			const double v00 = t.ggx[base][c], v01 = t.ggx[base + 1][c];
			const double v10 = t.ggx[base + t.muCount][c], v11 = t.ggx[base + t.muCount + 1][c];
			const double v = (v00 + (v01 - v00) * tm) + ((v10 + (v11 - v10) * tm) - (v00 + (v01 - v00) * tm)) * tr;
			(c == 0 ? result.a : result.b) = v;
		}
		if (!t.ggxF82.empty()) {
			const double v00 = t.ggxF82[base], v01 = t.ggxF82[base + 1];
			const double v10 = t.ggxF82[base + t.muCount], v11 = t.ggxF82[base + t.muCount + 1];
			result.c = (v00 + (v01 - v00) * tm) + ((v10 + (v11 - v10) * tm) - (v00 + (v01 - v00) * tm)) * tr;
		}
		return result;
	}

	double LookupFon(const SlabTables& t, double sigma, double mu) {
		uint32_t s0, m0;
		double ts, tm;
		Cell(sigma, 0.0, 1.0, t.sigmaCount, s0, ts);
		Cell(mu, 0.0, 1.0, t.muCount, m0, tm);
		const size_t base = size_t(s0) * t.muCount + m0;
		const double lo = t.fon[base] + (t.fon[base + 1] - t.fon[base]) * tm;
		const double hi = t.fon[base + t.muCount] + (t.fon[base + t.muCount + 1] - t.fon[base + t.muCount]) * tm;
		return lo + (hi - lo) * ts;
	}

	GgxAlbedoTerms LookupGgxAverage(const SlabTables& t, double roughness) {
		uint32_t r0;
		double tr;
		Cell(ClampRoughness(t, roughness), t.minRoughness, 1.0, t.roughnessCount, r0, tr);
		GgxAlbedoTerms m;
		m.a = t.average[r0][0] + (t.average[r0 + 1][0] - t.average[r0][0]) * tr;
		m.b = t.average[r0][1] + (t.average[r0 + 1][1] - t.average[r0][1]) * tr;
		return m;
	}

	Vec3 LookupSpecularAverage(const SlabTables& t, Vec3 f0, Vec3 f90, double roughness) {
		return detail::SpecularAverage(f0, f90, LookupGgxAverage(t, roughness));
	}

} // namespace slab
