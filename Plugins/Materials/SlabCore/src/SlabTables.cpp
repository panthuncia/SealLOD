#include "SlabCore/SlabTables.h"

#include <algorithm>
#include <execution>
#include <iterator>
#include <numeric>
#include <stdexcept>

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
		std::vector<std::array<float, 4>> table(size_t(roughnessCount) * muCount);
		for (size_t i = 0; i < table.size(); ++i) {
			const FuzzEntry& e = kFuzzLtcData[i];
			table[i] = { e.aInv, e.bInv, std::clamp(e.reflectance, 0.0f, 1.0f), 0.0f };
		}
		// 2 int R(mu) mu dmu along each row, R as the lookup interpolates it.
		constexpr uint32_t kSteps = 4096;
		for (uint32_t r = 0; r < roughnessCount; ++r) {
			const double roughness = double(r) / double(roughnessCount - 1);
			double sum = 0.0;
			for (uint32_t i = 0; i < kSteps; ++i) {
				const double mu = (double(i) + 0.5) / double(kSteps);
				sum += FuzzBilinear(table, roughnessCount, muCount, roughness, mu, 2) * mu;
			}
			const float average = float(2.0 * sum / double(kSteps));
			for (uint32_t m = 0; m < muCount; ++m) table[size_t(r) * muCount + m][3] = average;
		}
		return table;
	}

	FuzzLtc LookupFuzz(const SlabTables& t, double roughness, double mu) {
		FuzzLtc ltc;
		ltc.aInv = FuzzBilinear(t.fuzz, t.fuzzRoughnessCount, t.fuzzMuCount, roughness, mu, 0);
		ltc.bInv = FuzzBilinear(t.fuzz, t.fuzzRoughnessCount, t.fuzzMuCount, roughness, mu, 1);
		ltc.reflectance = FuzzBilinear(t.fuzz, t.fuzzRoughnessCount, t.fuzzMuCount, roughness, mu, 2);
		return ltc;
	}

	double LookupFuzzAverage(const SlabTables& t, double roughness) {
		return FuzzBilinear(t.fuzz, t.fuzzRoughnessCount, t.fuzzMuCount, roughness, 0.0, 3);
	}

	SlabTables BuildSlabTables(uint32_t grid, uint32_t momentSteps) {
		SlabTables t;
		t.ggx.resize(size_t(t.roughnessCount) * t.muCount);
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
			}
			double moments[4] = {};
			for (uint32_t i = 0; i < momentSteps; ++i) {
				const double mu = (double(i) + 0.5) / double(momentSteps);
				const GgxAlbedoTerms terms = GgxDirectionalAlbedoTermsDirect(alpha, mu, grid);
				const double ess = (std::max)(terms.Ess(), 1.0e-12);
				const double k = (1.0 - ess) / ess;
				moments[0] += terms.a * mu;
				moments[1] += terms.b * mu;
				moments[2] += terms.a * k * mu;
				moments[3] += terms.b * k * mu;
			}
			const double scale = 2.0 / double(momentSteps);
			t.average[r] = { float(moments[0] * scale), float(moments[1] * scale), float(moments[2] * scale), float(moments[3] * scale) };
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

	Vec3 LookupSpecularAverage(const SlabTables& t, Vec3 f0, Vec3 f90, double roughness) {
		uint32_t r0;
		double tr;
		Cell(ClampRoughness(t, roughness), t.minRoughness, 1.0, t.roughnessCount, r0, tr);
		double m[4];
		for (int c = 0; c < 4; ++c) m[c] = t.average[r0][c] + (t.average[r0 + 1][c] - t.average[r0][c]) * tr;
		return f0 * m[0] + f90 * m[1] + f0 * f0 * m[2] + f0 * f90 * m[3];
	}

} // namespace slab
