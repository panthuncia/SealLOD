// The thin scattering medium's offline side (SlabThinMedium.h; Materials_Overhaul_Plan.md §11.7 OP10.5):
//   walk orders     the walk's unscattered and single-scattered energy against their closed forms (4 standard deviations)
//   H-function      a thick slab's reflectance against the semi-infinite medium's, 1 - H(mu_i) sqrt(1 - a) (Chandrasekhar's
//                   H-function for isotropic scattering, solved here by iteration): the multiple scattering
//   reciprocity     the table's f(mu_i, mu_o) = f(mu_o, mu_i), f = R / (2 pi mu_o)
//   Kubelka-Munk    the low tier against the walk under diffuse light (its error is recorded, bounded loosely)
//   table           interpolation off the grid against direct walks; its size and the cost of a lookup against the closed form
//   baked           the renderer's table (D139; rewritten under SLAB_WRITE_THIN_MEDIUM_TABLE=1): its BRDF block reciprocal bit
//                   for bit, its directional and hemispherical blocks the integrals of the block above off the grid, energy at
//                   every node, and its directional albedos against fresh walks
#include "SlabCore/SlabThinMedium.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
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

	// D139: the renderer's table. The bake (SLAB_WRITE_THIN_MEDIUM_TABLE=1) builds kThinMediumBakePaths walks a node and writes
	// the BRDF block's half bits; the checks read the baked table through the lookups the kind uses.
	void TestBaked() {
		if (const char* write = std::getenv("SLAB_WRITE_THIN_MEDIUM_TABLE"); write && std::string(write) == "1") {
			const auto start = std::chrono::steady_clock::now();
			const ThinMediumTable t = ThinMediumTable::Build(kThinMediumNodes, kThinMediumNodes, kThinMediumNodes, kThinMediumBakePaths, kThinMediumBakeSeed);
			const std::vector<uint16_t> bits = ThinMediumBakeBits(t);
			FILE* out = std::fopen(SLAB_THIN_MEDIUM_BAKED_PATH, "wb");
			Require(out != nullptr, "cannot write " SLAB_THIN_MEDIUM_BAKED_PATH);
			std::fprintf(out, "// Generated by SlabCore/tests/SlabThinMediumTests.cpp (SLAB_WRITE_THIN_MEDIUM_TABLE=1) from slab::ThinMediumTable::Build(16, 16, "
							  "16, %llu, %llu): do not edit.\n", (unsigned long long)kThinMediumBakePaths, (unsigned long long)kThinMediumBakeSeed);
			std::fprintf(out, "// The BRDF block (SlabThinMedium.h): (S_R, S_T) half-float bits per [albedo][thickness][mu_i][mu_o], symmetrised.\n");
			std::fprintf(out, "static const uint16_t kSlabThinMediumBaked[] = {\n");
			for (size_t i = 0; i < bits.size(); ++i) {
				std::fprintf(out, "0x%04x,", unsigned(bits[i]));
				if ((i + 1) % 32 == 0) std::fprintf(out, "\n");
			}
			std::fprintf(out, "};\n");
			std::fclose(out);
			std::printf("baked: wrote %s in %.1f s; rebuild and rerun\n", SLAB_THIN_MEDIUM_BAKED_PATH,
				std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
			return;
		}
		const std::vector<uint16_t>& bits = BakedThinMediumBits();
		Require(bits.size() == kThinMediumBrdfPairs * 2, "baked: no table (run SlabThinMediumTests with SLAB_WRITE_THIN_MEDIUM_TABLE=1)");
		constexpr uint32_t n = kThinMediumNodes;
		const auto brdf = [&](uint32_t a, uint32_t t, uint32_t i, uint32_t o, int c) { return bits[2 * (((size_t(a) * n + t) * n + i) * n + o) + c]; };
		for (uint32_t a = 0; a < n; ++a)
			for (uint32_t t = 0; t < n; ++t)
				for (uint32_t i = 0; i < n; ++i)
					for (uint32_t o = 0; o < n; ++o)
						Require(brdf(a, t, i, o, 0) == brdf(a, t, o, i, 0) && brdf(a, t, i, o, 1) == brdf(a, t, o, i, 1), "baked: the BRDF block is not symmetric");

		// Off the grid: the directional block against the BRDF lookup integrated over mu_o, the hemispherical against the directional
		// integrated over mu (midpoints, fine), and the unscattered beam's 2 E_3(tau) in T_hem.
		const ThinMediumTable axes{ n, n, n };
		double directional = 0.0, hemispherical = 0.0;
		for (double a : { 0.13, 0.62, 0.91, 0.995 })
			for (double tau : { 0.07, 0.9, 3.3, 20.0 }) {
				double rh = 0.0, th = 0.0;
				const int m = 2000;
				for (int k = 0; k < m; ++k) {
					const double mu = (k + 0.5) / m;
					const ThinMediumPair d = ThinMediumDirectional(a, tau, mu);
					rh += 2.0 * mu * d.r / m;
					th += 2.0 * mu * (d.t + std::exp(-tau / mu)) / m;
				}
				const ThinMediumPair h = ThinMediumHemispherical(a, tau);
				hemispherical = (std::max)({ hemispherical, std::abs(h.r - rh), std::abs(h.t - th) });
				for (double mu : { 0.02, 0.37, 0.81 }) {
					double r = 0.0, tr = 0.0;
					for (int k = 0; k < m; ++k) {
						const double mo = (k + 0.5) / m;
						const ThinMediumPair b = ThinMediumBrdf(a, tau, mu, mo);
						r += b.r * mo / m;
						tr += b.t * mo / m;
					}
					const ThinMediumPair d = ThinMediumDirectional(a, tau, mu);
					directional = (std::max)({ directional, std::abs(d.r - r), std::abs(d.t - tr) });
				}
			}
		std::printf("baked: directional block against the integrated BRDF %.2g, hemispherical against the integrated directional %.2g\n", directional,
			hemispherical);
		// The hemispherical block's unscattered term is exact at thickness nodes only (2 E_3 is not linear in the axis): the bound
		// is that interpolation's, not the integrals'.
		Require(directional < 2.0e-4, "baked: the directional block is not the BRDF's integral");
		Require(hemispherical < 5.0e-3, "baked: the hemispherical block is not the directional's integral");

		// Energy: R_dir + T_dir + e^{-tau / mu} at every node, at most 1 within the walk's noise.
		double excess = 0.0;
		for (uint32_t a = 0; a < n; ++a)
			for (uint32_t t = 0; t < n; ++t)
				for (uint32_t i = 0; i < n; ++i) {
					const double tau = axes.TauAt(t), mu = axes.CosineAt(i);
					const ThinMediumPair d = ThinMediumDirectional(axes.AlbedoAt(a), tau, mu);
					excess = (std::max)(excess, d.r + d.t + std::exp(-tau / mu) - 1.0);
				}
		std::printf("baked: energy R + T + unscattered at most 1 + %.4f over the nodes\n", excess);
		Require(excess < 0.02, "baked: a node reflects and transmits more than arrives");

		// Against fresh walks at nodes (seeds apart from the bake's): R_dir and T_dir within 0.02 (the bins' clamped ends and the
		// symmetrisation are the table's; the walk's noise is below 0.002).
		double walk = 0.0;
		for (uint32_t a : { 3u, 9u, 15u })
			for (uint32_t t : { 2u, 7u, 13u })
				for (uint32_t i : { 2u, 8u, 14u }) {
					const ThinMediumWalkResult w = ThinMediumWalk(axes.AlbedoAt(a), axes.TauAt(t), 0.0, axes.CosineAt(i), 100000, n, 1000 + a * 256 + t * 16 + i);
					double wt = 0.0;
					for (double v : w.transmitted) wt += v;
					const ThinMediumPair d = ThinMediumDirectional(axes.AlbedoAt(a), axes.TauAt(t), axes.CosineAt(i));
					walk = (std::max)({ walk, std::abs(d.r - w.Reflectance()), std::abs(d.t - wt) });
				}
		std::printf("baked: directional albedos against fresh walks, worst %.4f\n", walk);
		Require(walk < 0.02, "baked: the table departs from the walk");
	}

} // namespace

int main() {
	struct Test { const char* name; void (*fn)(); };
	const Test tests[] = { { "WalkOrders", TestWalkOrders }, { "HFunction", TestHFunction }, { "Table", TestTable }, { "Baked", TestBaked } };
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
