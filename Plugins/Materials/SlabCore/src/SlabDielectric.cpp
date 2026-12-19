#include "SlabCore/SlabDielectric.h"

#include "SlabCore/ParallelFor.h"
#include "SlabCore/SlabReference.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace slab {

	namespace {
#include "SlabDielectricTablesBaked.inc"

		// The refraction of v (above, unit) through the microfacet normal h (v.h > 0) for eta = n_t / n_i; false under total
		// internal reflection.
		bool Refract(Vec3 v, Vec3 h, double eta, Vec3& l) {
			const double c = Dot(v, h);
			const double k = 1.0 - (1.0 - c * c) / (eta * eta);
			if (k <= 0.0) return false;
			l = h * (c / eta - std::sqrt(k)) - v * (1.0 / eta);
			l = Normalize(l);
			return true;
		}

		// The generalised half vector of a refraction (Walter 2007 eq. 16), facing +z.
		Vec3 TransmissionHalfVector(Vec3 l, Vec3 v, double eta) {
			Vec3 h = Normalize(v + l * eta);
			if (h.z < 0.0) h = -h;
			return h;
		}
	} // namespace

	double DielectricFresnel(double cosI, double eta) {
		cosI = std::clamp(cosI, 0.0, 1.0);
		const double sin2T = (1.0 - cosI * cosI) / (eta * eta);
		if (sin2T >= 1.0) return 1.0;
		const double cosT = std::sqrt(1.0 - sin2T);
		const double rs = (cosI - eta * cosT) / (cosI + eta * cosT);
		const double rp = (eta * cosI - cosT) / (eta * cosI + cosT);
		return 0.5 * (rs * rs + rp * rp);
	}

	double DielectricIorFromF0(double f0) {
		const double s = std::sqrt(std::clamp(f0, 0.0, 0.999));
		return std::clamp((1.0 + s) / (1.0 - s), 1.0, kDielectricIorMax);
	}

	double DispersionIor(double ior, double dispersion, double wavelengthNm) {
		if (dispersion <= 0.0 || wavelengthNm <= 0.0) return ior;
		constexpr double kF = 486.13, kC = 656.27, kD = 587.56;
		const double abbe = 20.0 / dispersion;
		const double b = (ior - 1.0) / (abbe * (1.0 / (kF * kF) - 1.0 / (kC * kC)));
		const double a = ior - b / (kD * kD);
		return a + b / (wavelengthNm * wavelengthNm);
	}

	DielectricResponse EvaluateDielectric(double alpha, double eta, Vec3 l, Vec3 v) {
		DielectricResponse out;
		if (v.z <= 0.0 || l.z == 0.0) return out;
		if (l.z > 0.0) {
			const Vec3 h = Normalize(l + v);
			const double f = DielectricFresnel(Dot(v, h), eta);
			out.reflection = f * GgxD(alpha, h.z) * SmithG2HeightCorrelated(alpha, l.z, v.z) / (4.0 * l.z * v.z);
			return out;
		}
		if (eta == 1.0) return out; // index-matched: a delta, no rough lobe
		const Vec3 h = TransmissionHalfVector(l, v, eta);
		const double vh = Dot(v, h);
		const double lh = Dot(l, h);
		if (vh <= 0.0 || lh >= 0.0) return out; // the half vector must see v from above and l from below
		const double denom = vh + eta * lh;
		if (denom * denom <= 1e-300) return out;
		const double f = DielectricFresnel(vh, eta);
		out.transmission = (1.0 - f) * GgxD(alpha, h.z) * SmithG2HeightCorrelated(alpha, -l.z, v.z) * vh * (-lh) * eta * eta /
			(v.z * (-l.z) * denom * denom);
		return out;
	}

	bool SampleDielectricTransmission(double alpha, double eta, Vec3 v, double u0, double u1, Vec3& l) {
		const Vec3 h = SampleGgxVisibleNormal(v, alpha, u0, u1);
		if (!Refract(v, h, eta, l)) return false;
		return l.z < 0.0;
	}

	double DielectricTransmissionPdf(double alpha, double eta, Vec3 l, Vec3 v) {
		if (v.z <= 0.0 || l.z >= 0.0 || eta == 1.0) return 0.0;
		const Vec3 h = TransmissionHalfVector(l, v, eta);
		const double vh = Dot(v, h);
		const double lh = Dot(l, h);
		if (vh <= 0.0 || lh >= 0.0) return 0.0;
		const double denom = vh + eta * lh;
		// D_v(h) = G1(v) max(0, v.h) D(h) / v.z
		const double dv = SmithG1(alpha, v.z) * vh * GgxD(alpha, h.z) / v.z;
		return dv * eta * eta * (-lh) / (denom * denom);
	}

	DielectricAlbedo DielectricAlbedoDirect(double alpha, double eta, double mu, uint32_t grid) {
		const Vec3 v = DirectionFromCosine((std::max)(mu, 1e-4));
		const double g1v = SmithG1(alpha, v.z);
		double r = 0.0, t = 0.0;
		for (uint32_t j = 0; j < grid; ++j) {
			for (uint32_t i = 0; i < grid; ++i) {
				// The rim warp of GgxDirectionalAlbedoTermsDirect: the energy of a smooth lobe sits near the disk's edge.
				const double s = (double(i) + 0.5) / double(grid);
				const double rim = 1.0 - s;
				const double u0 = 1.0 - rim * rim * rim * rim;
				const double jacobian = 4.0 * rim * rim * rim;
				const double u1 = (double(j) + 0.5) / double(grid);
				const Vec3 h = SampleGgxVisibleNormal(v, alpha, u0, u1);
				const double vh = Dot(v, h);
				const double f = DielectricFresnel(vh, eta);
				// Visible-normal sampling: f |cos| / pdf = F G2 / G1(v) for either lobe (the Jacobians cancel).
				const Vec3 lr = h * (2.0 * vh) - v;
				if (lr.z > 0.0) r += f * SmithG2HeightCorrelated(alpha, lr.z, v.z) / g1v * jacobian;
				Vec3 lt;
				if (f < 1.0 && eta != 1.0 && Refract(v, h, eta, lt) && lt.z < 0.0) {
					t += (1.0 - f) * SmithG2HeightCorrelated(alpha, -lt.z, v.z) / g1v * jacobian;
				}
			}
		}
		const double n = double(grid) * double(grid);
		return { r / n, t / n };
	}

	DielectricTables BuildDielectricTables(uint32_t grid) {
		DielectricTables t;
		const size_t count = size_t(t.iorCount) * t.roughnessCount * t.muCount;
		t.entering.resize(count);
		t.leaving.resize(count);
		ParallelFor(count, [&](size_t job) {
			const uint32_t m = uint32_t(job % t.muCount);
			const uint32_t r = uint32_t((job / t.muCount) % t.roughnessCount);
			const uint32_t k = uint32_t(job / (size_t(t.muCount) * t.roughnessCount));
			const double ior = 1.0 + (kDielectricIorMax - 1.0) * double(k) / double(t.iorCount - 1);
			const double rough = kMinPerceptualRoughness + (1.0 - kMinPerceptualRoughness) * double(r) / double(t.roughnessCount - 1);
			const double mu = kDielectricMuMin + (1.0 - kDielectricMuMin) * double(m) / double(t.muCount - 1);
			const double alpha = PerceptualRoughnessToAlpha(rough);
			const DielectricAlbedo in = DielectricAlbedoDirect(alpha, ior, mu, grid);
			const DielectricAlbedo out = DielectricAlbedoDirect(alpha, 1.0 / ior, mu, grid);
			t.entering[job] = { float(in.reflection), float(in.transmission) };
			t.leaving[job] = { float(out.reflection), float(out.transmission) };
		});
		return t;
	}

	const DielectricTables& BakedDielectricTables() {
		static const DielectricTables tables = [] {
			DielectricTables t;
			if (t.iorCount != SLAB_DIELECTRIC_BAKED_IOR || t.roughnessCount != SLAB_DIELECTRIC_BAKED_ROUGHNESS ||
				t.muCount != SLAB_DIELECTRIC_BAKED_MU) {
				throw std::logic_error("SlabDielectricTablesBaked.inc does not match DielectricTables' axes: rerun SlabDielectricTests with "
									   "SLAB_WRITE_DIELECTRIC_TABLES=1");
			}
			const size_t count = size_t(t.iorCount) * t.roughnessCount * t.muCount;
			t.entering.resize(count);
			t.leaving.resize(count);
			for (size_t i = 0; i < count; ++i) {
				t.entering[i] = { kSlabDielectricBaked[4 * i + 0], kSlabDielectricBaked[4 * i + 1] };
				t.leaving[i] = { kSlabDielectricBaked[4 * i + 2], kSlabDielectricBaked[4 * i + 3] };
			}
			return t;
		}();
		return tables;
	}

	DielectricAlbedo LookupDielectric(const DielectricTables& tables, double roughness, double eta, double mu) {
		const bool entering = eta >= 1.0;
		const double ior = entering ? eta : 1.0 / eta;
		const auto& table = entering ? tables.entering : tables.leaving;
		auto axis = [](double x, double lo, double hi, uint32_t n, uint32_t& i0, double& w) {
			const double p = std::clamp((x - lo) / (hi - lo), 0.0, 1.0) * double(n - 1);
			i0 = (std::min)(uint32_t(p), n - 2);
			w = p - double(i0);
		};
		uint32_t ki, ri, mi;
		double kw, rw, mw;
		axis(ior, 1.0, kDielectricIorMax, tables.iorCount, ki, kw);
		axis(roughness, kMinPerceptualRoughness, 1.0, tables.roughnessCount, ri, rw);
		axis(mu, kDielectricMuMin, 1.0, tables.muCount, mi, mw);
		DielectricAlbedo out;
		for (uint32_t c = 0; c < 8; ++c) {
			const uint32_t dk = c & 1, dr = (c >> 1) & 1, dm = (c >> 2) & 1;
			const double w = (dk ? kw : 1.0 - kw) * (dr ? rw : 1.0 - rw) * (dm ? mw : 1.0 - mw);
			const auto& e = table[tables.Index(ki + dk, ri + dr, mi + dm)];
			out.reflection += w * e[0];
			out.transmission += w * e[1];
		}
		return out;
	}

	std::vector<std::array<float, 2>> DielectricTableTexels(const DielectricTables& tables) {
		std::vector<std::array<float, 2>> out(tables.entering);
		out.insert(out.end(), tables.leaving.begin(), tables.leaving.end());
		return out;
	}

} // namespace slab
