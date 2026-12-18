// The thin scattering medium's tiers (SlabThinMedium.h): Kubelka-Munk, the slab random walk, and the 4D table built from it.
#include "SlabCore/SlabThinMedium.h"

#include "SlabCore/ParallelFor.h"

#include <algorithm>
#include <cmath>

namespace slab {

	namespace {

		constexpr double kPi = 3.14159265358979323846;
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

} // namespace slab
