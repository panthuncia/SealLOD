// The thin scattering medium's offline side (SlabThinMedium.h; Materials_Overhaul_Plan.md §11.7 OP10.5):
//   walk orders     the walk's unscattered and single-scattered energy against their closed forms (4 standard deviations)
//   H-function      a thick slab's reflectance against the semi-infinite medium's, 1 - H(mu_i) sqrt(1 - a) (Chandrasekhar's
//                   H-function for isotropic scattering, solved here by iteration): the multiple scattering
//   reciprocity     the table's f(mu_i, mu_o) = f(mu_o, mu_i), f = R / (2 pi mu_o)
//   Kubelka-Munk    the low tier against the walk under diffuse light (its error is recorded, bounded loosely)
//   table           interpolation off the grid against direct walks; its size and the cost of a lookup against the closed form
#include "SlabCore/SlabThinMedium.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace slab;

namespace {

	void Require(bool ok, const std::string& what) {
		if (!ok) throw std::runtime_error(what);
	}

	// Chandrasekhar's H-function for isotropic scattering of albedo a: H(mu) = 1 / (1 - (a/2) mu int_0^1 H(m) / (mu + m) dm),
	// iterated to convergence on a midpoint grid.
	struct HFunction {
		std::vector<double> mu, h;
		double a = 0.0;
		explicit HFunction(double albedo, int n = 400) : a(albedo) {
			mu.resize(n);
			h.assign(n, 1.0);
			for (int k = 0; k < n; ++k) mu[k] = (k + 0.5) / n;
			for (int it = 0; it < 500; ++it) {
				double change = 0.0;
				std::vector<double> next(n);
				for (int k = 0; k < n; ++k) {
					double s = 0.0;
					for (int j = 0; j < n; ++j) s += h[j] / (mu[k] + mu[j]);
					next[k] = 1.0 / (1.0 - 0.5 * a * mu[k] * s / n);
					change = (std::max)(change, std::abs(next[k] - h[k]));
				}
				h = next;
				if (change < 1.0e-12) break;
			}
		}
		double At(double m) const {
			double s = 0.0;
			for (size_t j = 0; j < mu.size(); ++j) s += h[j] / (m + mu[j]);
			// The defining relation evaluated at m, from the converged grid (exact on the grid, smooth between).
			return 1.0 / (1.0 - 0.5 * a * m * s / double(mu.size()));
		}
	};

	double Sigma(double p, uint64_t n) { return std::sqrt((std::max)(p * (1.0 - p), 1.0e-12) / double(n)); }

	void TestWalkOrders() {
		const uint64_t n = 2000000;
		double worst = 0.0;
		struct Case { double a, tau, mu; };
		for (const Case c : { Case{ 0.8, 0.5, 0.7 }, Case{ 0.5, 2.0, 0.3 }, Case{ 0.95, 0.1, 1.0 }, Case{ 0.99, 1.0, 0.15 } }) {
			const ThinMediumWalkResult w = ThinMediumWalk(c.a, c.tau, 0.0, c.mu, n, 32, 7);
			const double t0 = std::exp(-c.tau / c.mu), r1 = ThinMediumSingleReflected(c.a, c.tau, c.mu), t1 = ThinMediumSingleTransmitted(c.a, c.tau, c.mu);
			const double e0 = std::abs(w.unscattered - t0) / Sigma(t0, n), e1 = std::abs(w.singleReflected - r1) / Sigma(r1, n),
						 e2 = std::abs(w.singleTransmitted - t1) / Sigma(t1, n);
			worst = (std::max)({ worst, e0, e1, e2 });
			Require(std::abs(w.Reflectance() + w.Transmittance() + w.absorbed - 1.0) < 1.0e-9, "walk: energy is not conserved");
			std::printf("  a %.2f tau %.2f mu %.2f: unscattered %.5f (closed %.5f), single R %.5f (%.5f), single T %.5f (%.5f)\n", c.a, c.tau, c.mu,
				w.unscattered, t0, w.singleReflected, r1, w.singleTransmitted, t1);
		}
		std::printf("walk orders: worst %.2f standard deviations from the closed forms\n", worst);
		Require(worst < 4.0, "walk: an order departs from its closed form");
	}

	void TestHFunction() {
		const uint64_t n = 400000;
		double worst = 0.0;
		for (double a : { 0.5, 0.9, 0.99 }) {
			const HFunction h(a);
			for (double mu : { 0.25, 0.6, 1.0 }) {
				const double exact = 1.0 - h.At(mu) * std::sqrt(1.0 - a);
				const ThinMediumWalkResult w = ThinMediumWalk(a, 1.0e3, 0.0, mu, n, 8, 11);
				const double e = std::abs(w.Reflectance() - exact) / (Sigma(exact, n) + 2.0e-4);
				worst = (std::max)(worst, e);
				std::printf("  semi-infinite a %.2f mu %.2f: walk R %.5f, 1 - H sqrt(1 - a) %.5f\n", a, mu, w.Reflectance(), exact);
			}
		}
		std::printf("H-function: worst %.2f (standard deviations plus 2e-4)\n", worst);
		Require(worst < 4.0, "walk: a thick slab's reflectance departs from the semi-infinite medium's");
	}

	void TestTable() {
		// The production size the cost step reports: 16 albedos x 16 thicknesses x 16 x 16 cosines.
		const auto start = std::chrono::steady_clock::now();
		const ThinMediumTable t = ThinMediumTable::Build(16, 16, 16, 40000, 3);
		const double buildSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

		// Reciprocity: R[i][o] / mu_o = R[o][i] / mu_i, on a small table of many paths per entry (the production table's 40000 leave
		// a bin a few hundred paths: its noise, not its reciprocity, would be measured). Not the grazing bin: it holds a bin average of
		// a steep f mu_o, not f at its centre.
		double asymmetry = 0.0;
		{
			const ThinMediumTable r = ThinMediumTable::Build(3, 5, 8, 400000, 9);
			for (uint32_t a = 1; a < r.albedos; ++a)
				for (uint32_t k = 1; k + 1 < r.thicknesses; ++k)
					for (uint32_t i = 1; i < r.cosines; ++i)
						for (uint32_t o = i + 1; o < r.cosines; ++o) {
							const double x = r.reflected[r.Index(a, k, i, o)] / r.CosineAt(o), y = r.reflected[r.Index(a, k, o, i)] / r.CosineAt(i);
							if (x + y < 0.1) continue; // little energy: noise dominates
							asymmetry = (std::max)(asymmetry, std::abs(x - y) / (0.5 * (x + y)));
						}
		}
		std::printf("table reciprocity: worst relative asymmetry %.3f (3x5x8x8, 400000 paths per entry, mu above 0.125)\n", asymmetry);
		Require(asymmetry < 0.05, "table: f(mu_i, mu_o) is not reciprocal");

		// Interpolation: off-grid points against walks there, on the hemispherical reflectance and transmittance (integrated over
		// mu_o by the table's bins).
		double interpolation = 0.0;
		for (double a : { 0.37, 0.83, 0.97 })
			for (double tau : { 0.3, 1.7, 6.0 })
				for (double mu : { 0.21, 0.66 }) {
					const ThinMediumWalkResult w = ThinMediumWalk(a, tau, 0.0, mu, 200000, 16, 5);
					double r = 0.0, tr = 0.0;
					for (uint32_t o = 0; o < t.cosines; ++o) {
						const ThinMediumFlux f = t.Lookup(a, tau, mu, t.CosineAt(o));
						r += f.reflectance / t.cosines;
						tr += f.transmittance / t.cosines;
					}
					double wt = 0.0;
					for (double v : w.transmitted) wt += v;
					interpolation = (std::max)({ interpolation, std::abs(r - w.Reflectance()), std::abs(tr - wt) });
				}
		std::printf("table interpolation: worst absolute error %.4f in R or T (off-grid albedo, thickness and mu_i)\n", interpolation);
		Require(interpolation < 0.03, "table: interpolation error");

		// Kubelka-Munk under diffuse light (the walk's mu_i cosine-weighted) against the table's.
		double km = 0.0, kmAt[2] = {};
		for (uint32_t a = 0; a < t.albedos; ++a)
			for (uint32_t k = 0; k + 1 < t.thicknesses; ++k) {
				double r = 0.0, tr = 0.0;
				for (uint32_t i = 0; i < t.cosines; ++i)
					for (uint32_t o = 0; o < t.cosines; ++o) {
						const double wgt = 2.0 * t.CosineAt(i) / (double(t.cosines) * t.cosines);
						r += wgt * t.reflected[t.Index(a, k, i, o)];
						tr += wgt * t.transmitted[t.Index(a, k, i, o)];
					}
				for (uint32_t i = 0; i < t.cosines; ++i) tr += 2.0 * t.CosineAt(i) * std::exp(-t.TauAt(k) / t.CosineAt(i)) / t.cosines;
				const ThinMediumFlux f = ThinMediumKubelkaMunk(t.AlbedoAt(a), t.TauAt(k));
				const double e = (std::max)(std::abs(f.reflectance - r), std::abs(f.transmittance - tr));
				if (e > km) { km = e; kmAt[0] = t.AlbedoAt(a); kmAt[1] = t.TauAt(k); }
			}
		std::printf("Kubelka-Munk (low tier) against the walk, diffuse light: worst absolute error %.4f in R or T (albedo %.2f, tau %.2f)\n", km,
			kmAt[0], kmAt[1]);
		Require(km < 0.15, "Kubelka-Munk departs from the walk past its recorded bound");

		// Cost, on this CPU (the GPU's is the cost step's): a lookup (16 taps) against the closed form.
		const int lookups = 2000000;
		double sink = 0.0;
		auto t0 = std::chrono::steady_clock::now();
		for (int k = 0; k < lookups; ++k) sink += t.Lookup((k % 97) / 96.0, (k % 31) * 0.3, 0.05 + (k % 19) / 20.0, 0.05 + (k % 23) / 24.0).reflectance;
		const double lookupNs = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / lookups;
		t0 = std::chrono::steady_clock::now();
		for (int k = 0; k < lookups; ++k) sink += ThinMediumKubelkaMunk((k % 97) / 96.0, (k % 31) * 0.3).reflectance;
		const double kmNs = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / lookups;
		std::printf("table: %ux%ux%ux%u, %zu bytes as half floats (R and T), built in %.1f s (%llu paths per entry); CPU lookup %.1f ns "
					"(16 taps), Kubelka-Munk %.1f ns (checksum %.3g)\n",
			t.albedos, t.thicknesses, t.cosines, t.cosines, t.Bytes(), buildSeconds, 40000ull, lookupNs, kmNs, sink);
	}

} // namespace

int main() {
	struct Test { const char* name; void (*fn)(); };
	const Test tests[] = { { "WalkOrders", TestWalkOrders }, { "HFunction", TestHFunction }, { "Table", TestTable } };
	int failures = 0;
	for (const Test& t : tests) {
		try {
			t.fn();
			std::printf("[pass] %s\n", t.name);
		} catch (const std::exception& e) {
			std::printf("[FAIL] %s: %s\n", t.name, e.what());
			++failures;
		}
	}
	return failures == 0 ? 0 : 1;
}
