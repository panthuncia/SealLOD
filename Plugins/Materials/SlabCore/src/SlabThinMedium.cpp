// The thin scattering medium's tiers (SlabThinMedium.h): Kubelka-Munk, the slab random walk, and the 4D table built from it.
#include "SlabCore/SlabThinMedium.h"

#include "SlabCore/ParallelFor.h"
#include "SlabCore/SlabCompose.h"
#include "SlabCore/SlabKindIds.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabTables.h"
#include "SlabKindMath.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace slab {

	namespace {

		// The table's last thickness sample: thick enough to stand for a semi-infinite medium at the albedos the table holds (a
		// conservative slab's diffusion makes longer walks unbounded in length).
		constexpr double kTableTauMax = 64.0;

		// splitmix64: a reproducible stream per (seed, path block).
		struct Rng {
			uint64_t state;
			double Next() {
				uint64_t z = (state += 0x9e3779b97f4a7c15ull);
				z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
				z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
				z ^= z >> 31;
				return (double(z >> 11) + 0.5) * (1.0 / 9007199254740992.0); // (0, 1)
			}
		};

		// The cosine of the scattering angle under Henyey-Greenstein g (isotropic at g = 0).
		double SampleHgCosine(double g, double u) {
			if (std::abs(g) < 1.0e-4) return 1.0 - 2.0 * u;
			const double s = (1.0 - g * g) / (1.0 - g + 2.0 * g * u);
			return std::clamp((1.0 + g * g - s * s) / (2.0 * g), -1.0, 1.0);
		}

		uint32_t Bin(double mu, uint32_t bins) { return (std::min)(uint32_t(mu * bins), bins - 1u); }

		// Gauss-Legendre on (0, 1): enough for the single-scattering integrands, which are smooth but for the e^{-tau/mu} corner.
		template <class F> double Integrate01(F f) {
			constexpr int n = 4096;
			double sum = 0.0;
			for (int k = 0; k < n; ++k) sum += f((k + 0.5) / n);
			return sum / n;
		}
	}

	ThinMediumFlux ThinMediumKubelkaMunk(double albedo, double tau) {
		const double a = std::clamp(albedo, 0.0, 1.0);
		tau = (std::max)(tau, 0.0);
		const double s = a * tau, k = 2.0 * (1.0 - a) * tau;
		if (s <= 1.0e-12) return { 0.0, std::exp(-k) };
		if (k <= 1.0e-12) return { s / (1.0 + s), 1.0 / (1.0 + s) };
		const double alpha = 1.0 + k / s, beta = std::sqrt(alpha * alpha - 1.0);
		const double x = beta * s;
		if (x > 300.0) return { 1.0 / (alpha + beta), 0.0 };
		const double sh = std::sinh(x), ch = std::cosh(x), d = alpha * sh + beta * ch;
		return { sh / d, beta / d };
	}

	double ThinMediumWalkResult::Reflectance() const {
		double r = 0.0;
		for (double v : reflected) r += v;
		return r;
	}

	double ThinMediumWalkResult::Transmittance() const {
		double t = unscattered;
		for (double v : transmitted) t += v;
		return t;
	}

	ThinMediumWalkResult ThinMediumWalk(double albedo, double tau, double g, double muI, uint64_t paths, uint32_t bins, uint64_t seed) {
		ThinMediumWalkResult r;
		r.bins = (std::max)(bins, 1u);
		r.reflected.assign(r.bins, 0.0);
		r.transmitted.assign(r.bins, 0.0);
		r.paths = paths;
		const double a = std::clamp(albedo, 0.0, 1.0);
		Rng rng{ seed * 0x632be59bd9b4e019ull + 1u };
		const double inv = 1.0 / double((std::max<uint64_t>)(paths, 1));
		for (uint64_t p = 0; p < paths; ++p) {
			double z = 0.0, mu = std::clamp(muI, 1.0e-6, 1.0), w = inv;
			uint32_t order = 0;
			for (;;) {
				z += -std::log(rng.Next()) * mu;
				if (z >= tau) {
					if (order == 0) r.unscattered += w;
					else {
						r.transmitted[Bin(mu, r.bins)] += w;
						if (order == 1) r.singleTransmitted += w;
					}
					break;
				}
				if (z <= 0.0) {
					r.reflected[Bin(-mu, r.bins)] += w;
					if (order == 1) r.singleReflected += w;
					break;
				}
				r.absorbed += w * (1.0 - a);
				w *= a;
				++order;
				if (w < inv * 1.0e-9) {
					r.absorbed += w;
					break;
				}
				const double c = SampleHgCosine(g, rng.Next()), phi = 2.0 * kPi * rng.Next();
				const double s = std::sqrt((std::max)(0.0, 1.0 - c * c)), m = std::sqrt((std::max)(0.0, 1.0 - mu * mu));
				mu = std::clamp(mu * c + m * s * std::cos(phi), -1.0, 1.0);
				if (std::abs(mu) < 1.0e-9) mu = mu < 0.0 ? -1.0e-9 : 1.0e-9;
			}
		}
		return r;
	}

	double ThinMediumSingleReflected(double albedo, double tau, double muI) {
		// a/2 int_0^1 mu / (mu_i + mu) (1 - e^{-tau (1/mu_i + 1/mu)}) dmu: a first scattering at depth z (density e^{-z/mu_i}/mu_i),
		// half of the isotropic directions upward (uniform in mu), escaping with e^{-z/mu}.
		return 0.5 * albedo * Integrate01([&](double mu) { return mu / (muI + mu) * (1.0 - std::exp(-tau * (1.0 / muI + 1.0 / mu))); });
	}

	double ThinMediumSingleTransmitted(double albedo, double tau, double muI) {
		// a/2 int_0^1 int_0^tau e^{-z/mu_i}/mu_i e^{-(tau - z)/mu} dz dmu.
		return 0.5 * albedo * Integrate01([&](double mu) {
			if (std::abs(mu - muI) < 1.0e-9) return tau / muI * std::exp(-tau / muI);
			return mu / (mu - muI) * (std::exp(-tau / mu) - std::exp(-tau / muI));
		});
	}

	double ThinMediumTable::TauAt(uint32_t k) const {
		if (thicknesses <= 1) return 0.0;
		// tau / (1 + tau) uniform over [0, 64 / 65].
		const double x = double(k) / double(thicknesses - 1) * (kTableTauMax / (1.0 + kTableTauMax));
		return x / (1.0 - x);
	}

	ThinMediumTable ThinMediumTable::Build(uint32_t albedos, uint32_t thicknesses, uint32_t cosines, uint64_t pathsPerEntry, uint64_t seed) {
		ThinMediumTable t;
		t.albedos = albedos;
		t.thicknesses = thicknesses;
		t.cosines = cosines;
		t.reflected.assign(size_t(albedos) * thicknesses * cosines * cosines, 0.0f);
		t.transmitted.assign(t.reflected.size(), 0.0f);
		ParallelFor(size_t(albedos) * thicknesses * cosines, [&](size_t job) {
			const uint32_t i = uint32_t(job % cosines), k = uint32_t((job / cosines) % thicknesses), a = uint32_t(job / (size_t(cosines) * thicknesses));
			const ThinMediumWalkResult w = ThinMediumWalk(t.AlbedoAt(a), t.TauAt(k), 0.0, t.CosineAt(i), pathsPerEntry, cosines, seed + job);
			for (uint32_t o = 0; o < cosines; ++o) {
				// Energy per unit mu_o: the bin's energy over its width.
				t.reflected[t.Index(a, k, i, o)] = float(w.reflected[o] * cosines);
				t.transmitted[t.Index(a, k, i, o)] = float(w.transmitted[o] * cosines);
			}
		});
		return t;
	}

	ThinMediumFlux ThinMediumTable::Lookup(double albedo, double tau, double muI, double muO) const {
		const auto axis = [](double x, uint32_t n, uint32_t& k0, double& f) {
			x = std::clamp(x, 0.0, double(n - 1));
			k0 = (std::min)(uint32_t(x), n > 1 ? n - 2 : 0u);
			f = n > 1 ? x - k0 : 0.0;
		};
		uint32_t a0, t0, i0, o0;
		double fa, ft, fi, fo;
		axis((1.0 - std::sqrt(1.0 - std::clamp(albedo, 0.0, 1.0))) / (1.0 - std::sqrt(1.0 - kMaxAlbedo)) * (albedos - 1), albedos, a0, fa);
		const double x = (std::max)(tau, 0.0) / (1.0 + (std::max)(tau, 0.0));
		axis(x / (kTableTauMax / (1.0 + kTableTauMax)) * (thicknesses - 1), thicknesses, t0, ft);
		axis(muI * cosines - 0.5, cosines, i0, fi);
		axis(muO * cosines - 0.5, cosines, o0, fo);
		ThinMediumFlux r;
		for (uint32_t c = 0; c < 16; ++c) {
			const uint32_t da = c & 1u, dt = (c >> 1) & 1u, di = (c >> 2) & 1u, dO = (c >> 3) & 1u;
			const double wgt = (da ? fa : 1.0 - fa) * (dt ? ft : 1.0 - ft) * (di ? fi : 1.0 - fi) * (dO ? fo : 1.0 - fo);
			if (wgt == 0.0) continue;
			const size_t idx = Index((std::min)(a0 + da, albedos - 1), (std::min)(t0 + dt, thicknesses - 1), (std::min)(i0 + di, cosines - 1),
				(std::min)(o0 + dO, cosines - 1));
			r.reflectance += wgt * reflected[idx];
			r.transmittance += wgt * transmitted[idx];
		}
		return r;
	}

	// ---- The renderer's table and the THIN_MEDIUM kind (D139) ----

	namespace {

#include "SlabThinMediumTableBaked.inc"

		uint16_t FloatToHalf(float value) {
			const uint32_t f = std::bit_cast<uint32_t>(value);
			const uint32_t sign = (f >> 16) & 0x8000u;
			int32_t exponent = int32_t((f >> 23) & 0xffu) - 127 + 15;
			uint32_t mantissa = f & 0x7fffffu;
			if (exponent >= 31) return uint16_t(sign | 0x7c00u);
			if (exponent <= 0) {
				if (exponent < -10) return uint16_t(sign);
				mantissa |= 0x800000u;
				const uint32_t shift = uint32_t(14 - exponent);
				uint32_t h = mantissa >> shift;
				const uint32_t rest = mantissa & ((1u << shift) - 1u), half = 1u << (shift - 1u);
				if (rest > half || (rest == half && (h & 1u))) ++h;
				return uint16_t(sign | h);
			}
			uint32_t h = (uint32_t(exponent) << 10) | (mantissa >> 13);
			const uint32_t rest = mantissa & 0x1fffu;
			if (rest > 0x1000u || (rest == 0x1000u && (h & 1u))) ++h; // a carry into the exponent is the correct rounding
			return uint16_t(sign | h);
		}

		float HalfToFloat(uint16_t h) {
			const uint32_t sign = uint32_t(h & 0x8000u) << 16;
			const uint32_t exponent = (h >> 10) & 0x1fu, mantissa = h & 0x3ffu;
			if (exponent == 0) return std::bit_cast<float>(sign) + (sign ? -1.0f : 1.0f) * float(mantissa) * 0x1p-24f;
			if (exponent == 31) return std::bit_cast<float>(sign | 0x7f800000u | (mantissa << 13));
			return std::bit_cast<float>(sign | ((exponent + 112u) << 23) | (mantissa << 13));
		}

		constexpr uint32_t kN = kThinMediumNodes;
		constexpr double kAlbedoAxis = 0.96837722339831620; // 1 - sqrt(1 - ThinMediumTable::kMaxAlbedo)
		constexpr double kTauAxis = kTableTauMax / (1.0 + kTableTauMax);

		// x on a kN-node axis, clamped to its ends: the lower node and the fraction (slabClosureThinMedium.hlsli
		// SlabThinMediumCell).
		void Cell(double x, uint32_t& k0, double& f) {
			x = std::clamp(x, 0.0, double(kN - 1));
			k0 = (std::min)(uint32_t(x), kN - 2);
			f = x - double(k0);
		}
		double AlbedoCoordinate(double a) { return (1.0 - std::sqrt(1.0 - std::clamp(a, 0.0, 1.0))) / kAlbedoAxis * double(kN - 1); }
		double TauCoordinate(double tau) {
			tau = (std::max)(tau, 0.0);
			return tau / (1.0 + tau) / kTauAxis * double(kN - 1);
		}
		double CosineCoordinate(double mu) { return mu * double(kN) - 0.5; }
		double CosineAt(uint32_t k) { return (double(k) + 0.5) / double(kN); }

		// int_0^1 g(mu) mu dmu (weight 1) or 2 int_0^1 g(mu) mu dmu (weight 2) of g, linear between the cosine nodes and constant
		// outside them, from its node values: exact (Simpson on each piece, whose integrand is quadratic).
		double IntegrateCosineNodes(const double* g, double weight) {
			const double c0 = CosineAt(0), c1 = CosineAt(kN - 1);
			double sum = g[0] * c0 * c0 * 0.5 + g[kN - 1] * (1.0 - c1 * c1) * 0.5;
			for (uint32_t k = 0; k + 1 < kN; ++k) {
				const double a = CosineAt(k), b = CosineAt(k + 1), m = 0.5 * (a + b);
				sum += (b - a) / 6.0 * (g[k] * a + 4.0 * 0.5 * (g[k] + g[k + 1]) * m + g[k + 1] * b);
			}
			return weight * sum;
		}

		double TauAtNode(uint32_t k) {
			const double x = double(k) / double(kN - 1) * kTauAxis;
			return x / (1.0 - x);
		}

		// 2 int_0^1 mu e^{-tau / mu} dmu (2 E_3(tau)), by midpoints.
		double UnscatteredHemispherical(double tau) {
			if (tau <= 0.0) return 1.0;
			constexpr int n = 20000;
			double sum = 0.0;
			for (int k = 0; k < n; ++k) {
				const double mu = (k + 0.5) / n;
				sum += mu * std::exp(-tau / mu);
			}
			return 2.0 * sum / n;
		}

		size_t BrdfIndex(uint32_t a, uint32_t t, uint32_t i, uint32_t o) { return ((size_t(a) * kN + t) * kN + i) * kN + o; }
		size_t DirectionalIndex(uint32_t a, uint32_t t, uint32_t i) { return kThinMediumBrdfPairs + (size_t(a) * kN + t) * kN + i; }
		size_t HemisphericalIndex(uint32_t a, uint32_t t) { return kThinMediumBrdfPairs + kThinMediumDirectionalPairs + size_t(a) * kN + t; }
		constexpr uint32_t kR = kThinMediumRoughnessNodes;
		size_t FresnelIndex(uint32_t a, uint32_t t, uint32_t i, uint32_t r) {
			return kThinMediumBrdfPairs + kThinMediumDirectionalPairs + kThinMediumHemisphericalPairs + ((size_t(a) * kN + t) * kN + i) * kR + r;
		}
		size_t HemisphericalFresnelIndex(uint32_t a, uint32_t t, uint32_t r) {
			return kThinMediumBrdfPairs + kThinMediumDirectionalPairs + kThinMediumHemisphericalPairs + kThinMediumFresnelPairs + (size_t(a) * kN + t) * kR + r;
		}
		double RoughnessAtNode(uint32_t k) { return kMinPerceptualRoughness + (1.0 - kMinPerceptualRoughness) * double(k) / double(kR - 1); }

		// g(mu), linear between the cosine nodes and constant outside them (IntegrateCosineNodes' g), at mu.
		double CosineInterpolant(const double* g, double mu) {
			uint32_t k0;
			double f;
			Cell(CosineCoordinate(mu), k0, f);
			return g[k0] + (g[k0 + 1] - g[k0]) * f;
		}

		// int_0^1 s(mu) x(mu) mu dmu for s on the cosine nodes and x the GGX table's split at a roughness: exact, both are linear
		// between their nodes (the union of the two node sets; Simpson on each piece, whose integrand is cubic).
		void IntegrateFresnel(const double* s, const SlabTables& tables, double roughness, double& ma, double& mb) {
			std::vector<double> knots;
			knots.reserve(kN + tables.muCount + 2);
			knots.push_back(0.0);
			knots.push_back(1.0);
			for (uint32_t k = 0; k < kN; ++k) knots.push_back(CosineAt(k));
			for (uint32_t j = 0; j < tables.muCount; ++j) knots.push_back(double(j) / double(tables.muCount - 1));
			std::sort(knots.begin(), knots.end());
			ma = mb = 0.0;
			for (size_t k = 0; k + 1 < knots.size(); ++k) {
				const double lo = knots[k], hi = knots[k + 1];
				if (hi - lo <= 1.0e-15) continue;
				const double at[3] = { lo, 0.5 * (lo + hi), hi };
				double fa[3], fb[3];
				for (int q = 0; q < 3; ++q) {
					const GgxAlbedoTerms x = LookupGgx(tables, roughness, at[q]);
					const double sv = CosineInterpolant(s, at[q]) * at[q];
					fa[q] = sv * x.a;
					fb[q] = sv * x.b;
				}
				ma += (hi - lo) / 6.0 * (fa[0] + 4.0 * fa[1] + fa[2]);
				mb += (hi - lo) / 6.0 * (fb[0] + 4.0 * fb[1] + fb[2]);
			}
		}

	} // namespace

	std::vector<uint16_t> ThinMediumBakeBits(const ThinMediumTable& table) {
		std::vector<uint16_t> bits(kThinMediumBrdfPairs * 2, 0);
		if (table.albedos != kN || table.thicknesses != kN || table.cosines != kN) return {};
		for (uint32_t a = 0; a < kN; ++a) {
			for (uint32_t t = 0; t < kN; ++t) {
				for (uint32_t i = 0; i < kN; ++i) {
					for (uint32_t o = 0; o < kN; ++o) {
						// S = R / mu_o; the pair (i, o), (o, i) averaged: S(i, o) = S(o, i) is the walk's reciprocity.
						const double r = 0.5 * (table.reflected[table.Index(a, t, i, o)] / CosineAt(o) + table.reflected[table.Index(a, t, o, i)] / CosineAt(i));
						const double tr = 0.5 * (table.transmitted[table.Index(a, t, i, o)] / CosineAt(o) + table.transmitted[table.Index(a, t, o, i)] / CosineAt(i));
						bits[2 * BrdfIndex(a, t, i, o) + 0] = FloatToHalf(float(r));
						bits[2 * BrdfIndex(a, t, i, o) + 1] = FloatToHalf(float(tr));
					}
				}
			}
		}
		return bits;
	}

	const std::vector<uint16_t>& BakedThinMediumBits() {
		static const std::vector<uint16_t> bits(std::begin(kSlabThinMediumBaked), std::end(kSlabThinMediumBaked));
		return bits;
	}

	std::vector<std::array<float, 2>> ThinMediumTexelsFrom(const std::vector<uint16_t>& brdfBits) {
		std::vector<std::array<float, 2>> texels(kThinMediumPairs, std::array<float, 2>{ 0.0f, 0.0f });
		if (brdfBits.size() != kThinMediumBrdfPairs * 2) return texels; // no bake yet: a zero table (the medium reflects nothing)
		for (size_t k = 0; k < kThinMediumBrdfPairs; ++k) texels[k] = { HalfToFloat(brdfBits[2 * k]), HalfToFloat(brdfBits[2 * k + 1]) };
		const SlabTables& tables = BakedSlabTables();
		ParallelFor(size_t(kN) * kN * kN, [&](size_t job) {
			const uint32_t i = uint32_t(job % kN), t = uint32_t((job / kN) % kN), a = uint32_t(job / (size_t(kN) * kN));
			double sr[kN];
			for (uint32_t o = 0; o < kN; ++o) sr[o] = texels[BrdfIndex(a, t, i, o)][0];
			for (uint32_t r = 0; r < kR; ++r) {
				double ma, mb;
				IntegrateFresnel(sr, tables, RoughnessAtNode(r), ma, mb);
				texels[FresnelIndex(a, t, i, r)] = { float(ma), float(mb) };
			}
		});
		for (uint32_t a = 0; a < kN; ++a) {
			for (uint32_t t = 0; t < kN; ++t) {
				double rDir[kN], tDir[kN];
				for (uint32_t i = 0; i < kN; ++i) {
					double sr[kN], st[kN];
					for (uint32_t o = 0; o < kN; ++o) {
						sr[o] = texels[BrdfIndex(a, t, i, o)][0];
						st[o] = texels[BrdfIndex(a, t, i, o)][1];
					}
					texels[DirectionalIndex(a, t, i)] = { float(IntegrateCosineNodes(sr, 1.0)), float(IntegrateCosineNodes(st, 1.0)) };
					// The hemispherical block integrates the directional block's stored (float) values.
					rDir[i] = texels[DirectionalIndex(a, t, i)][0];
					tDir[i] = texels[DirectionalIndex(a, t, i)][1];
				}
				texels[HemisphericalIndex(a, t)] = { float(IntegrateCosineNodes(rDir, 2.0)),
					float(IntegrateCosineNodes(tDir, 2.0) + UnscatteredHemispherical(TauAtNode(t))) };
				// The hemispherical Fresnel moments integrate the Fresnel block's stored values over mu_i.
				for (uint32_t r = 0; r < kR; ++r) {
					double ma[kN], mb[kN];
					for (uint32_t i = 0; i < kN; ++i) {
						ma[i] = texels[FresnelIndex(a, t, i, r)][0];
						mb[i] = texels[FresnelIndex(a, t, i, r)][1];
					}
					texels[HemisphericalFresnelIndex(a, t, r)] = { float(IntegrateCosineNodes(ma, 2.0)), float(IntegrateCosineNodes(mb, 2.0)) };
				}
			}
		}
		return texels;
	}

	const std::vector<std::array<float, 2>>& ThinMediumTexels() {
		static const std::vector<std::array<float, 2>> texels = ThinMediumTexelsFrom(BakedThinMediumBits());
		return texels;
	}

	std::vector<std::array<float, 2>> ThinMediumGpuTexelsFrom(const std::vector<std::array<float, 2>>& texels) {
		std::vector<std::array<float, 2>> gpu(kThinMediumGpuPairs, std::array<float, 2>{ 0.0f, 0.0f });
		if (texels.size() != kThinMediumPairs) return gpu;
		const auto next = [](uint32_t k) { return (std::min)(k + 1u, kN - 1u); };
		size_t at = 0;
		for (uint32_t a = 0; a < kN; ++a)
			for (uint32_t t = 0; t < kN; ++t)
				for (uint32_t i = 0; i < kN; ++i)
					for (uint32_t o = 0; o < kN; ++o) gpu[at++] = { texels[BrdfIndex(a, t, i, o)][0], texels[BrdfIndex(a, t, i, next(o))][0] };
		for (int channel = 0; channel < 2; ++channel) {
			for (uint32_t a = 0; a < kN; ++a)
				for (uint32_t t = 0; t < kN; ++t)
					for (uint32_t i = 0; i < kN; ++i) gpu[at++] = { texels[DirectionalIndex(a, t, i)][channel], texels[DirectionalIndex(a, t, next(i))][channel] };
		}
		const size_t rest = kThinMediumBrdfPairs + kThinMediumDirectionalPairs; // hemispherical onwards, unchanged
		std::copy(texels.begin() + rest, texels.end(), gpu.begin() + at);
		return gpu;
	}

	const std::vector<std::array<float, 2>>& ThinMediumGpuTexels() {
		static const std::vector<std::array<float, 2>> gpu = ThinMediumGpuTexelsFrom(ThinMediumTexels());
		return gpu;
	}

	ThinMediumPair ThinMediumBrdf(double albedo, double tau, double muI, double muO) {
		const std::vector<std::array<float, 2>>& texels = ThinMediumTexels();
		uint32_t a0, t0, i0, o0;
		double fa, ft, fi, fo;
		Cell(AlbedoCoordinate(albedo), a0, fa);
		Cell(TauCoordinate(tau), t0, ft);
		Cell(CosineCoordinate(muI), i0, fi);
		Cell(CosineCoordinate(muO), o0, fo);
		ThinMediumPair r;
		for (uint32_t c = 0; c < 16; ++c) {
			const uint32_t da = c & 1u, dt = (c >> 1) & 1u, di = (c >> 2) & 1u, dO = (c >> 3) & 1u;
			const double w = (da ? fa : 1.0 - fa) * (dt ? ft : 1.0 - ft) * (di ? fi : 1.0 - fi) * (dO ? fo : 1.0 - fo);
			const std::array<float, 2>& v = texels[BrdfIndex(a0 + da, t0 + dt, i0 + di, o0 + dO)];
			r.r += w * v[0];
			r.t += w * v[1];
		}
		return r;
	}

	ThinMediumPair ThinMediumDirectional(double albedo, double tau, double mu) {
		const std::vector<std::array<float, 2>>& texels = ThinMediumTexels();
		uint32_t a0, t0, i0;
		double fa, ft, fi;
		Cell(AlbedoCoordinate(albedo), a0, fa);
		Cell(TauCoordinate(tau), t0, ft);
		Cell(CosineCoordinate(mu), i0, fi);
		ThinMediumPair r;
		for (uint32_t c = 0; c < 8; ++c) {
			const uint32_t da = c & 1u, dt = (c >> 1) & 1u, di = (c >> 2) & 1u;
			const double w = (da ? fa : 1.0 - fa) * (dt ? ft : 1.0 - ft) * (di ? fi : 1.0 - fi);
			const std::array<float, 2>& v = texels[DirectionalIndex(a0 + da, t0 + dt, i0 + di)];
			r.r += w * v[0];
			r.t += w * v[1];
		}
		return r;
	}

	ThinMediumPair ThinMediumHemispherical(double albedo, double tau) {
		const std::vector<std::array<float, 2>>& texels = ThinMediumTexels();
		uint32_t a0, t0;
		double fa, ft;
		Cell(AlbedoCoordinate(albedo), a0, fa);
		Cell(TauCoordinate(tau), t0, ft);
		ThinMediumPair r;
		for (uint32_t c = 0; c < 4; ++c) {
			const uint32_t da = c & 1u, dt = (c >> 1) & 1u;
			const double w = (da ? fa : 1.0 - fa) * (dt ? ft : 1.0 - ft);
			const std::array<float, 2>& v = texels[HemisphericalIndex(a0 + da, t0 + dt)];
			r.r += w * v[0];
			r.t += w * v[1];
		}
		return r;
	}

	ThinMediumPair ThinMediumFresnelMoments(double albedo, double tau, double mu, double roughness) {
		const std::vector<std::array<float, 2>>& texels = ThinMediumTexels();
		uint32_t a0, t0, i0;
		double fa, ft, fi;
		Cell(AlbedoCoordinate(albedo), a0, fa);
		Cell(TauCoordinate(tau), t0, ft);
		Cell(CosineCoordinate(mu), i0, fi);
		const double x = (std::clamp(roughness, kMinPerceptualRoughness, 1.0) - kMinPerceptualRoughness) / (1.0 - kMinPerceptualRoughness) * double(kR - 1);
		const uint32_t r0 = (std::min)(uint32_t(x), kR - 2);
		const double fr = x - double(r0);
		ThinMediumPair r;
		for (uint32_t c = 0; c < 16; ++c) {
			const uint32_t da = c & 1u, dt = (c >> 1) & 1u, di = (c >> 2) & 1u, dr = (c >> 3) & 1u;
			const double w = (da ? fa : 1.0 - fa) * (dt ? ft : 1.0 - ft) * (di ? fi : 1.0 - fi) * (dr ? fr : 1.0 - fr);
			const std::array<float, 2>& v = texels[FresnelIndex(a0 + da, t0 + dt, i0 + di, r0 + dr)];
			r.r += w * v[0];
			r.t += w * v[1];
		}
		return r;
	}

	ThinMediumPair ThinMediumHemisphericalFresnelMoments(double albedo, double tau, double roughness) {
		const std::vector<std::array<float, 2>>& texels = ThinMediumTexels();
		uint32_t a0, t0;
		double fa, ft;
		Cell(AlbedoCoordinate(albedo), a0, fa);
		Cell(TauCoordinate(tau), t0, ft);
		const double x = (std::clamp(roughness, kMinPerceptualRoughness, 1.0) - kMinPerceptualRoughness) / (1.0 - kMinPerceptualRoughness) * double(kR - 1);
		const uint32_t r0 = (std::min)(uint32_t(x), kR - 2);
		const double fr = x - double(r0);
		ThinMediumPair r;
		for (uint32_t c = 0; c < 8; ++c) {
			const uint32_t da = c & 1u, dt = (c >> 1) & 1u, dr = (c >> 2) & 1u;
			const double w = (da ? fa : 1.0 - fa) * (dt ? ft : 1.0 - ft) * (dr ? fr : 1.0 - fr);
			const std::array<float, 2>& v = texels[HemisphericalFresnelIndex(a0 + da, t0 + dt, r0 + dr)];
			r.r += w * v[0];
			r.t += w * v[1];
		}
		return r;
	}

	namespace {

		using detail::MultipleScatteringFresnel;
		using detail::SpecularAlbedo;

		double Component(Vec3 v, int c) { return c == 0 ? v.x : (c == 1 ? v.y : v.z); }
		Vec3 FromComponents(double x, double y, double z) { return { x, y, z }; }

		// The payload (slabClosureThinMedium.hlsli): p0 = (albedo, roughness), p1 = (F0, mean F90), p2 = (tau, 0).
		Vec3 Albedo3(const KindPayload& p) { return { p[0], p[1], p[2] }; }
		double PayloadRoughness(const KindPayload& p) { return p[3]; }
		Vec3 F0(const KindPayload& p) { return Clamp01({ p[4], p[5], p[6] }); }
		Vec3 F90(const KindPayload& p) { return Splat(std::clamp(p[7], 0.0, 1.0)); }
		Vec3 Tau3(const KindPayload& p) { return { p[8], p[9], p[10] }; }
		constexpr double kMaxTau = 1.0e4;

		// The interface alone: a Slab closure with no diffuse (its specular is the film's).
		SurfaceClosure Interface(const SurfaceClosure& c) {
			SurfaceClosure s;
			s.kind = ClosureKind::Slab;
			s.payload = {};
			s.payload[3] = PayloadRoughness(c.payload);
			for (int k = 0; k < 3; ++k) {
				s.payload[4 + k] = c.payload[4 + k];
				s.payload[8 + k] = std::clamp(c.payload[7], 0.0, 1.0);
			}
			s.normal = c.normal;
			s.weight = c.weight;
			s.cover = c.cover;
			return s;
		}

		Vec3 SpecularAt(const SlabTables& t, const KindPayload& p, double mu) {
			return SpecularAlbedo(F0(p), F90(p), LookupGgx(t, PayloadRoughness(p), mu), LookupGgxAverage(t, PayloadRoughness(p)));
		}

		const ClosureKindModel& SlabModel() { return KindOf(ClosureKind::Slab); }

		// The body's albedo without the view's complement: int S_R(v, o) (1 - E_spec(o)) mu_o dmu_o / (1 - E_avg), with
		// 1 - E_spec = (1 - F_ms) - (F0 - F_ms) a - (F90 - F_ms) b (the Fresnel moments block).
		Vec3 BodyAlbedo(const SlabTables& t, const KindPayload& p, double muV) {
			const GgxAlbedoTerms average = LookupGgxAverage(t, PayloadRoughness(p));
			const Vec3 f0 = F0(p), f90 = F90(p);
			const Vec3 fms = MultipleScatteringFresnel(f0, f90, average);
			const Vec3 complement = LookupSpecularAverage(t, f0, f90, PayloadRoughness(p));
			const Vec3 albedo = Albedo3(p), tau = Tau3(p);
			double d[3];
			for (int k = 0; k < 3; ++k) {
				const double a = Component(albedo, k), tk = Component(tau, k), m = Component(fms, k);
				const ThinMediumPair moments = ThinMediumFresnelMoments(a, tk, muV, PayloadRoughness(p));
				const double body = (1.0 - m) * ThinMediumDirectional(a, tk, muV).r - (Component(f0, k) - m) * moments.r - (Component(f90, k) - m) * moments.t;
				d[k] = (std::max)(body, 0.0) / (std::max)(1.0 - Component(complement, k), 1.0e-6);
			}
			return FromComponents(d[0], d[1], d[2]);
		}

		class ThinMediumCoverModel final : public CoverKindModel {
		public:
			CoverKind Id() const override { return static_cast<CoverKind>(kThinMediumClosureKindId); }
			std::string_view Name() const override { return "THIN_MEDIUM"; }
			std::string_view HlslType() const override { return "SlabCoverThinMedium"; }
			std::string_view HlslInclude() const override { return "MaterialsShaders/include/slabClosureThinMedium.hlsli"; }

			// tau(mu) = (1 - E_spec(mu)) (e^{-tau / mu} + T_dir(mu)): through the interface, then the medium, unscattered or
			// scattered (its direction kept, as every cover's).
			Vec3 Transmission(const SlabTables& t, const SurfaceCover& c, double mu) const override {
				const double m = std::clamp(mu, 1.0e-6, 1.0);
				const Vec3 spec = SpecularAt(t, c.payload, m);
				const Vec3 albedo = Albedo3(c.payload), tau = Tau3(c.payload);
				double out[3];
				for (int k = 0; k < 3; ++k) {
					const double tk = Component(tau, k);
					out[k] = std::clamp((1.0 - Component(spec, k)) * (std::exp(-tk / m) + ThinMediumDirectional(Component(albedo, k), tk, m).t), 0.0, 1.0);
				}
				return FromComponents(out[0], out[1], out[2]);
			}

			// What the base returns meets the film from below: R_hem goes back down, and of what crosses (T_hem) the interface
			// reflects E_avg down again through the film (T_hem E_avg T_hem); T_hem (1 - E_avg) escapes. The later passes are
			// routed to the lobes as the Fuzz cover routes them; emission from below gains 1 / (1 - R).
			CoverScale Interreflection(const SlabTables& t, const SurfaceCover& c, Vec3 belowDiffuse, Vec3 belowSpecular) const override {
				const Vec3 average = Clamp01(LookupSpecularAverage(t, F0(c.payload), F90(c.payload), PayloadRoughness(c.payload)));
				const Vec3 albedo = Albedo3(c.payload), tau = Tau3(c.payload);
				const Vec3 ad = Clamp01(belowDiffuse), as = Clamp01(belowSpecular);
				double gd[3], gs[3], ge[3];
				for (int k = 0; k < 3; ++k) {
					const ThinMediumPair h = ThinMediumHemispherical(Component(albedo, k), Component(tau, k));
					const double e = Component(average, k);
					const double down = h.r + h.t * h.t * e, escape = h.t * (1.0 - e);
					const double below = Component(ad, k) + Component(as, k);
					const double r = (std::min)(below * down, kCoverMaxReturn);
					const double later = r * below * escape / (1.0 - r);
					const double toDiffuse = Component(ad, k) / (Component(ad, k) + kCoverDiffuseRoute);
					gd[k] = 1.0 + toDiffuse * later / (std::max)(Component(ad, k) * escape, 1.0e-12);
					gs[k] = 1.0 + (1.0 - toDiffuse) * later / (std::max)(Component(as, k) * escape, 1.0e-12);
					ge[k] = 1.0 / (1.0 - r);
				}
				CoverScale g;
				g.diffuse = FromComponents(gd[0], gd[1], gd[2]);
				g.specular = FromComponents(gs[0], gs[1], gs[2]);
				g.emission = FromComponents(ge[0], ge[1], ge[2]);
				return g;
			}

			double Roughness(const SlabTables&, const SurfaceCover& c) const override { return PayloadRoughness(c.payload); }

			// One crossing each way: ((1 - E_avg) T_hem)^2, the product of the two factors' cosine-weighted means. Both rise
			// with mu, so by Chebyshev's integral inequality it is at most the exact (2 int tau(mu) mu dmu)^2 (W259: one lookup
			// per channel where quadrature took eight Transmission calls).
			Vec3 MeanRoundTrip(const SlabTables& t, const SurfaceCover& c) const override {
				const Vec3 average = Clamp01(LookupSpecularAverage(t, F0(c.payload), F90(c.payload), PayloadRoughness(c.payload)));
				const Vec3 albedo = Albedo3(c.payload), tau = Tau3(c.payload);
				double out[3];
				for (int k = 0; k < 3; ++k) {
					const double crossing = std::clamp((1.0 - Component(average, k)) * ThinMediumHemispherical(Component(albedo, k), Component(tau, k)).t, 0.0, 1.0);
					out[k] = crossing * crossing;
				}
				return FromComponents(out[0], out[1], out[2]);
			}

			// One crossing: (1 - E_avg) T_hem, the product of the two factors' cosine-weighted means, as MeanRoundTrip's factor
			// (D176: one lookup per channel where the default's quadrature took four Transmission calls, 96 table loads). Both rise
			// with mu, so by Chebyshev's integral inequality it is at most the exact 2 int tau(mu) mu dmu.
			Vec3 MeanTransmission(const SlabTables& t, const SurfaceCover& c) const override {
				const Vec3 average = Clamp01(LookupSpecularAverage(t, F0(c.payload), F90(c.payload), PayloadRoughness(c.payload)));
				const Vec3 albedo = Albedo3(c.payload), tau = Tau3(c.payload);
				double out[3];
				for (int k = 0; k < 3; ++k) {
					out[k] = std::clamp((1.0 - Component(average, k)) * ThinMediumHemispherical(Component(albedo, k), Component(tau, k)).t, 0.0, 1.0);
				}
				return FromComponents(out[0], out[1], out[2]);
			}
			bool OwnMeanTransmission() const override { return true; }

			std::vector<SurfaceCover> ExampleCovers() const override;
		};
		const ThinMediumCoverModel kThinMediumCover;

		class ThinMediumClosureModel final : public ClosureKindModel {
		public:
			ClosureKind Id() const override { return static_cast<ClosureKind>(kThinMediumClosureKindId); }
			std::string_view Name() const override { return "THIN_MEDIUM"; }
			std::string_view HlslType() const override { return "SlabClosureThinMedium"; }
			std::string_view HlslInclude() const override { return "MaterialsShaders/include/slabClosureThinMedium.hlsli"; }

			// The interface's GGX (the Slab kind's specular) and the medium's BRDF S_R / (2 pi) scaled by the interface's energy
			// complement at both directions over its average's, as the Slab kind scales its diffuse.
			SurfaceResponse EvaluateLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v) const override {
				SurfaceResponse r;
				if (l.z <= 0.0 || v.z <= 0.0) return r;
				r.specular = SlabModel().EvaluateLocal(t, Interface(c), l, v).specular;
				const Vec3 sl = SpecularAt(t, c.payload, l.z), sv = SpecularAt(t, c.payload, v.z);
				const Vec3 average = LookupSpecularAverage(t, F0(c.payload), F90(c.payload), PayloadRoughness(c.payload));
				const Vec3 albedo = Albedo3(c.payload), tau = Tau3(c.payload);
				double d[3];
				for (int k = 0; k < 3; ++k) {
					const double s = ThinMediumBrdf(Component(albedo, k), Component(tau, k), v.z, l.z).r;
					d[k] = s / (2.0 * kPi) * (1.0 - Component(sl, k)) * (1.0 - Component(sv, k)) / (std::max)(1.0 - Component(average, k), 1.0e-6);
				}
				r.diffuse = FromComponents(d[0], d[1], d[2]);
				return r;
			}

			// The specular from the table; the body R_dir(mu_v) (1 - E_spec(mu_v)), the complement at L replaced by its average
			// (exact for a Lambertian body, as the Slab kind's albedo).
			SurfaceResponse Albedo(const SlabTables& t, const SurfaceClosure& c, double muV) const override {
				SurfaceResponse r;
				if (muV <= 0.0) return r;
				const Vec3 spec = SpecularAt(t, c.payload, muV);
				r.specular = spec;
				r.diffuse = BodyAlbedo(t, c.payload, muV) * (Splat(1.0) - spec);
				return r;
			}

			// The specular's table average; the body's 2 int (1 - E_spec(mu)) BodyAlbedo(mu) mu dmu as (1 - E_avg) times the
			// body's cosine-weighted mean, which the hemispherical blocks give in one lookup per channel (W259):
			// (1 - F_ms) R_hem - (F0 - F_ms) M_a,hem - (F90 - F_ms) M_b,hem, over (1 - E_avg) and times it.
			SurfaceResponse AverageAlbedo(const SlabTables& t, const SurfaceClosure& c) const override {
				SurfaceResponse a;
				const double roughness = PayloadRoughness(c.payload);
				a.specular = Clamp01(LookupSpecularAverage(t, F0(c.payload), F90(c.payload), roughness));
				const Vec3 f0 = F0(c.payload), f90 = F90(c.payload);
				const Vec3 fms = MultipleScatteringFresnel(f0, f90, LookupGgxAverage(t, roughness));
				const Vec3 albedo = Albedo3(c.payload), tau = Tau3(c.payload);
				double d[3];
				for (int k = 0; k < 3; ++k) {
					const double al = Component(albedo, k), tk = Component(tau, k), m = Component(fms, k);
					const ThinMediumPair moments = ThinMediumHemisphericalFresnelMoments(al, tk, roughness);
					const double body = (1.0 - m) * ThinMediumHemispherical(al, tk).r - (Component(f0, k) - m) * moments.r - (Component(f90, k) - m) * moments.t;
					const double complement = 1.0 - Component(a.specular, k);
					d[k] = (std::max)(body, 0.0) / (std::max)(complement, 1.0e-6) * complement;
				}
				a.diffuse = FromComponents(d[0], d[1], d[2]);
				return a;
			}

			bool LobeEligible(const SurfaceClosure& c, uint32_t lobe) const override {
				if (lobe == kSpecularLobe) return true;
				return lobe == kDiffuseLobe && MaxComponent(Albedo3(c.payload)) > 0.0 && MaxComponent(Tau3(c.payload)) > 0.0;
			}

			Vec3 SampleLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 v, double u0, double u1, uint32_t lobe) const override {
				if (lobe == kSpecularLobe) return SlabModel().SampleLocal(t, Interface(c), v, u0, u1, kSpecularLobe);
				return SampleCosine(u0, u1);
			}

			double PdfLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v, uint32_t lobe) const override {
				if (lobe == kSpecularLobe) return SlabModel().PdfLocal(t, Interface(c), l, v, kSpecularLobe);
				if (lobe == kDiffuseLobe) return (std::max)(l.z, 0.0) * kInvPi;
				return 0.0;
			}

			// The payload's p0 and p1 are where the Slab kind keeps its diffuse colour (here the medium's albedo), roughness and F0.
			ClosureShape Shape(const SlabTables& t, const SurfaceClosure& c) const override { return SlabModel().Shape(t, c); }
			double GuideInverseEss(const SlabTables& t, const SurfaceClosure& c, double muV) const override { return SlabModel().GuideInverseEss(t, c, muV); }

			uint32_t RecordWords() const override { return 8; }
			std::vector<KindRecordInput> RecordInputs() const override {
				return { { "albedo", 3, true, { 0.8, 0.8, 0.8, 0.0 } }, { "thickness", 1, false, { 1.0, 0.0, 0.0, 0.0 } },
					{ "mean_free_path", 3, false, { 1.0, 1.0, 1.0, 0.0 } } };
			}
			// Words 0-2 the albedo in [0, 1], 3 the thickness (>= 0), 4-6 the mean free path (>= 1e-6), floats; 7 zero. In float,
			// as the GPU encodes it (EncodeRecord's contract).
			KindWords EncodeRecord(std::span<const double> p) const override {
				const auto at = [&](size_t i, float fallback) { return i < p.size() ? float(p[i]) : fallback; };
				KindWords w{};
				for (size_t k = 0; k < 3; ++k) w[k] = std::bit_cast<uint32_t>(std::clamp(at(k, 0.8f), 0.0f, 1.0f));
				w[3] = std::bit_cast<uint32_t>((std::max)(at(3, 1.0f), 0.0f));
				for (size_t k = 0; k < 3; ++k) w[4 + k] = std::bit_cast<uint32_t>((std::max)(at(4 + k, 1.0f), 1.0e-6f));
				return w;
			}
			SurfaceClosure FromBase(const SurfaceClosure& base, const KindWords& record) const override {
				SurfaceClosure c = base;
				c.kind = Id();
				const double thickness = double(std::bit_cast<float>(record[3]));
				for (int k = 0; k < 3; ++k) {
					c.payload[k] = double(std::bit_cast<float>(record[k]));
					c.payload[8 + k] = std::clamp(thickness / (std::max)(double(std::bit_cast<float>(record[4 + k])), 1.0e-6), 0.0, kMaxTau);
				}
				c.payload[3] = base.payload[3];
				for (int k = 0; k < 3; ++k) c.payload[4 + k] = base.payload[4 + k];
				c.payload[7] = (base.payload[8] + base.payload[9] + base.payload[10]) / 3.0;
				c.payload[11] = 0.0;
				return c;
			}
			SurfaceCover MakeCover(const SurfaceClosure& closure, double coverage, double weight, int parent) const override {
				SurfaceCover c;
				c.kind = kThinMediumCover.Id();
				c.payload = closure.payload;
				c.normal = closure.normal;
				c.coverage = coverage;
				c.weight = weight;
				c.parent = parent;
				return c;
			}
			const CoverKindModel* CoverModel() const override { return &kThinMediumCover; }

			std::vector<SurfaceClosure> ExampleClosures() const override {
				struct Film {
					Vec3 albedo;
					double thickness;
					Vec3 meanFreePath;
					double roughness;
				};
				// A tinted thin film, a milky thick one, a nearly clear one.
				const Film films[] = { { { 0.9, 0.6, 0.3 }, 1.0, { 2.0, 1.0, 0.5 }, 0.3 }, { Splat(0.95), 8.0, Splat(1.0), 0.6 },
					{ Splat(0.5), 0.1, Splat(1.0), 0.25 } };
				std::vector<SurfaceClosure> out;
				for (const Film& f : films) {
					SlabParameters p;
					p.diffuseAlbedo = Splat(0.0);
					p.f0 = Splat(0.04);
					p.roughness = f.roughness;
					const std::vector<double> parameters = { f.albedo.x, f.albedo.y, f.albedo.z, f.thickness, f.meanFreePath.x, f.meanFreePath.y, f.meanFreePath.z };
					out.push_back(FromBase(MakeSlabClosure(p), EncodeRecord(parameters)));
				}
				return out;
			}
		};
		const ThinMediumClosureModel kThinMediumClosure;

		std::vector<SurfaceCover> ThinMediumCoverModel::ExampleCovers() const {
			std::vector<SurfaceCover> out;
			for (const SurfaceClosure& c : kThinMediumClosure.ExampleClosures()) out.push_back(kThinMediumClosure.MakeCover(c, 1.0, 1.0, kSurfaceNoCover));
			return out;
		}

	} // namespace

	const ClosureKindModel& ThinMediumKind() { return kThinMediumClosure; }
	const CoverKindModel& ThinMediumCover() { return kThinMediumCover; }

} // namespace slab
