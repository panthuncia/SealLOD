// Subsurface scattering's offline side (SlabSubsurface.h; Materials_Overhaul_Plan.md §11.7 OP10.6):
//   round trip      OpenPBR's albedo conversion against its exact forward, and against OpenPBR's six-digit printed constants
//   walk            the random walk's single scattering against its closed form, and the step cap's cut energy
//   albedo          A -> alpha -> the walk's diffuse reflectance against A: van de Hulst's and the similarity relation's errors
//   Burley          the walk's exit-radius CDF against Christensen and Burley's normalized diffusion (searchlight, judged; diffuse
//                   transmission shape, judged loosely), and r R(r) at a few radii
//   Kulla-Conty     their albedo inversion and extinction scale against OpenPBR's (recorded)
//   medium          SubsurfaceMediumFromOpenPbr's coefficients and the mean free path floor
#include "SlabCore/SlabSubsurface.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace slab;

namespace {

	constexpr double kPi = 3.14159265358979323846;
	constexpr uint64_t kSeed = 0x5b5u;
	const double kAlbedos[] = { 0.05, 0.2, 0.4, 0.6, 0.8, 0.9, 0.95 };
	// OP10.7's multiple-scattering profile fit (TestMultipleProfile). Measured 2026-12-19: share error 0.0015, CDF distance
	// 0.075 (A <= 0.9; the Burley form's own limit, the golden-section optimum is 0.042..0.076), 0.041 (A > 0.9).
	constexpr double kAllowMultipleShare = 0.005, kAllowMultipleCdf = 0.085, kAllowMultipleCdfHigh = 0.05;
	// Anisotropic (g 0.3, 0.6, 0.85), measured 2026-12-19: share 0.027, shape (against the optimum's s) 0.079.
	constexpr double kAllowMultipleShareAnisotropic = 0.035, kAllowMultipleShapeAnisotropic = 0.10;

	void Require(bool ok, const std::string& what) {
		if (!ok) throw std::runtime_error(what);
	}

	std::string Fmt(const char* f, double a, double b = 0.0, double c = 0.0, double d = 0.0) {
		char buf[256];
		std::snprintf(buf, sizeof(buf), f, a, b, c, d);
		return buf;
	}

	// OpenPBR's printed form (openpbr_volume_utils.h).
	double OpenPbrPrinted(double A, double g) {
		const double s = 4.09712 + 4.20863 * A - std::sqrt(9.59217 + 41.6808 * A + 17.7126 * A * A);
		return std::clamp((1.0 - s * s) / (1.0 - g * s * s), 0.0, 1.0);
	}

	void TestRoundTrip() {
		const double gs[] = { -0.5, 0.0, 0.5, 0.8 };
		double worst = 0.0, worstPrinted = 0.0;
		for (double g : gs) {
			double worstG = 0.0;
			for (int k = 1; k <= 99; ++k) {
				const double A = k / 100.0, alpha = SubsurfaceSingleScatteringAlbedo(A, g);
				const double back = SubsurfaceMultipleScatteringAlbedo(alpha, g);
				worstG = (std::max)(worstG, std::abs(back - A));
				worstPrinted = (std::max)(worstPrinted, std::abs(alpha - OpenPbrPrinted(A, g)));
				Require(alpha >= 0.0 && alpha <= 1.0, Fmt("alpha(%g, %g) = %g out of [0, 1]", A, g, alpha));
			}
			std::printf("round trip g %+.1f: max |forward(inverse(A)) - A| = %.3g over A 0.01..0.99\n", g, worstG);
			worst = (std::max)(worst, worstG);
		}
		std::printf("round trip: against OpenPBR's printed constants, max |alpha - alpha_printed| = %.3g\n", worstPrinted);
		Require(worst < 1.0e-9, Fmt("round trip error %.3g", worst));
		// Six printed digits: differences of the order of 1e-6 (larger near A = 1, where 1 - s^2 is flat in s).
		Require(worstPrinted < 1.0e-4, Fmt("printed constants differ by %.3g", worstPrinted));
		// The clamps: A = 0 is A = 1e-3, A = 1 is alpha = 1.
		Require(SubsurfaceSingleScatteringAlbedo(0.0, 0.0) == SubsurfaceSingleScatteringAlbedo(kSubsurfaceMinAlbedo, 0.0), "A floor");
		Require(SubsurfaceSingleScatteringAlbedo(1.0, 0.5) == 1.0, "A = 1");
	}

	// Single scattering in closed form, isotropic phase, semi-infinite: from mu_i, (alpha/2) int_0^1 mu / (mu_i + mu) dmu.
	double SingleClosedForm(double alpha, bool diffuse) {
		constexpr int n = 2000;
		if (!diffuse) return 0.5 * alpha * (1.0 - std::log(2.0));
		double sum = 0.0; // cosine-weighted over mu_i: 2 mu_i
		for (int i = 0; i < n; ++i)
			for (int j = 0; j < n; ++j) {
				const double mi = (i + 0.5) / n, m = (j + 0.5) / n;
				sum += 2.0 * mi * m / (mi + m);
			}
		return 0.5 * alpha * sum / (double(n) * n);
	}

	void TestWalk() {
		const uint64_t n = 1u << 20;
		for (int diffuse = 0; diffuse < 2; ++diffuse) {
			const double alpha = 0.7;
			const SubsurfaceWalkResult w = SubsurfaceSemiInfiniteWalk(alpha, 0.0, diffuse ? SubsurfaceIncidence::Diffuse : SubsurfaceIncidence::Normal, n,
				64, 16.0, kSeed + diffuse);
			const double expect = SingleClosedForm(alpha, diffuse != 0);
			const double p = expect / alpha, sigma = alpha * std::sqrt(p * (1.0 - p) / double(n)); // single exits weigh alpha
			std::printf("walk %s alpha %.2f: single %.5f vs closed form %.5f (%.1f sigma), total %.5f +- %.5f, cut %.3g (%llu paths)\n",
				diffuse ? "diffuse" : "normal ", alpha, w.singleScattering, expect, (w.singleScattering - expect) / sigma, w.reflectance, w.standardError,
				w.cut, (unsigned long long)w.cutPaths);
			Require(std::abs(w.singleScattering - expect) < 5.0 * sigma, Fmt("single scattering %.5f vs %.5f", w.singleScattering, expect));
		}
	}

	// A -> alpha -> walk (diffuse light) against A.
	void TestAlbedo() {
		// Measured (2^20 paths per case, standard error <= 3.5e-4, deterministic seeds; 2026-12-18):
		//   g 0:   max |R - A| = 0.0018 (A 0.2, +0.9%; A 0.05 +0.0011, +2.2%; within 4e-4 from A 0.6 up): van de Hulst's formula
		//          itself, well outside the noise (A 0.2 is 7 standard errors).
		//   g 0.5: max |R - A| = 0.0006 (A 0.05, -1.2%), the rest within 2 standard errors: the similarity relation costs nothing
		//          visible at this g.
		//   g 0.8: max |R - A| = 0.0013 (A 0.05, -2.7%; A 0.2 -0.4%), recorded; judged by a sanity bound only.
		// The allowances sit a little above those (absolute reflectance).
		constexpr double kAllowIsotropic = 0.0025, kAllowAnisotropic = 0.0012, kSanity08 = 0.005;
		const uint64_t n = 1u << 20;
		const double gs[] = { 0.0, 0.5, 0.8 };
		for (double g : gs) {
			double worst = 0.0, worstSe = 0.0, worstCut = 0.0;
			for (double A : kAlbedos) {
				const double alpha = SubsurfaceSingleScatteringAlbedo(A, g);
				const SubsurfaceWalkResult w = SubsurfaceSemiInfiniteWalk(alpha, g, SubsurfaceIncidence::Diffuse, n, 1, 1.0e9, kSeed + uint64_t(A * 1000) + uint64_t(g * 10));
				std::printf("albedo g %.1f A %.2f: alpha %.6f, walk R %.5f +- %.5f, R - A %+.5f (%.1f%%), single %.5f, cut %.2g\n", g, A, alpha, w.reflectance,
					w.standardError, w.reflectance - A, 100.0 * (w.reflectance - A) / A, w.singleScattering, w.cut);
				worst = (std::max)(worst, std::abs(w.reflectance - A));
				worstSe = (std::max)(worstSe, w.standardError);
				worstCut = (std::max)(worstCut, w.cut);
			}
			std::printf("albedo g %.1f: max |R - A| %.5f, max standard error %.5f, max cut %.2g\n", g, worst, worstSe, worstCut);
			Require(worstCut < 1.0e-6, Fmt("step cap cut %.3g", worstCut));
			const double allow = g == 0.0 ? kAllowIsotropic : g == 0.5 ? kAllowAnisotropic : kSanity08;
			Require(worst < allow, Fmt("g %.1f: |R - A| %.5f over %.5f", g, worst, allow));
		}
	}

	// The walk's normalized exit-radius CDF against Burley's at the bin edges: the largest difference, and where (in mfp).
	double CdfDistance(const SubsurfaceWalkResult& w, double d, double& at) {
		double cum = 0.0, worst = 0.0;
		for (uint32_t k = 0; k < w.radiusBins; ++k) {
			cum += w.radial[k];
			const double edge = (k + 1) * w.maxRadius / w.radiusBins, diff = std::abs(cum / w.reflectance - BurleyRadialCdf(edge, d));
			if (diff > worst) {
				worst = diff;
				at = edge;
			}
		}
		return worst;
	}

	void PrintProfile(const SubsurfaceWalkResult& w, double d) {
		const double radii[] = { 0.1, 0.5, 1.0, 2.0, 4.0, 8.0 };
		const double width = w.maxRadius / w.radiusBins;
		std::printf("    r R(r) walk/Burley:");
		for (double r : radii) {
			const uint32_t k = (std::min)(uint32_t(r / width), w.radiusBins - 1);
			const double r0 = k * width, r1 = r0 + width, rc = 0.5 * (r0 + r1);
			const double walk = w.radial[k] / (kPi * (r1 * r1 - r0 * r0));
			std::printf(" r %.1f: %.4f/%.4f", rc, rc * walk, rc * BurleyProfile(rc, w.reflectance, d));
		}
		std::printf("\n");
	}

	void TestBurley() {
		// Christensen and Burley present the fit as approximate; the allowances are measured (2^20 paths per case, CDF noise
		// about 1e-3; bins 1/16 mfp over [0, 32]; 2026-12-18), maximum CDF distance and the radius (mfp) where it peaks:
		//   searchlight  A 0.2: 0.021 at r 0.75   A 0.5: 0.011 at 0.25   A 0.8: 0.028 at 3.7   A 0.95: 0.093 at 6.4
		//   diffuse      A 0.2: 0.011 at 0.44     A 0.5: 0.019 at 2.6    A 0.8: 0.011 at 8.6   A 0.95: 0.079 at 6.1
		// Up to A 0.8 the fit is within 3%. At A 0.95 the medium's diffusion tail (decay length 1 / sqrt(3 (1 - alpha)), about 26
		// mfp) carries 1.5% of the energy beyond 32 mfp where Burley's two exponentials (d about 1.07) carry 3e-5: the fit is
		// too short-ranged there, and its allowance is set apart. The diffuse-transmission shape is judged loosely.
		constexpr double kAllowSearchlight = 0.035, kAllowSearchlightHighAlbedo = 0.10, kAllowDiffuse = 0.10;
		const uint64_t n = 1u << 20;
		const double As[] = { 0.2, 0.5, 0.8, 0.95 };
		double worstSl = 0.0, worstDf = 0.0;
		for (double A : As) {
			const double alpha = SubsurfaceSingleScatteringAlbedo(A, 0.0);
			double atSl = 0.0, atDf = 0.0;
			const SubsurfaceWalkResult sl = SubsurfaceSemiInfiniteWalk(alpha, 0.0, SubsurfaceIncidence::Normal, n, 512, 32.0, kSeed + 7 + uint64_t(A * 100));
			const double dSl = 1.0 / BurleyShapeSearchlight(sl.reflectance), distSl = CdfDistance(sl, dSl, atSl);
			std::printf("Burley searchlight A %.2f: alpha %.5f, walk R %.5f (beyond r 32: %.2g), d %.4f mfp, max CDF distance %.4f at r %.2f\n", A, alpha,
				sl.reflectance, sl.beyond, dSl, distSl, atSl);
			PrintProfile(sl, dSl);
			const SubsurfaceWalkResult df = SubsurfaceSemiInfiniteWalk(alpha, 0.0, SubsurfaceIncidence::Diffuse, n, 512, 32.0, kSeed + 11 + uint64_t(A * 100));
			const double dDf = 1.0 / BurleyShapeDiffuse(df.reflectance), distDf = CdfDistance(df, dDf, atDf);
			std::printf("Burley diffuse     A %.2f: walk R %.5f, d %.4f mfp, max CDF distance %.4f at r %.2f (beyond r 32: %.2g)\n", A, df.reflectance, dDf,
				distDf, atDf, df.beyond);
			PrintProfile(df, dDf);
			Require(distSl < (A <= 0.8 ? kAllowSearchlight : kAllowSearchlightHighAlbedo), Fmt("searchlight A %.2f: CDF distance %.4f", A, distSl));
			worstSl = (std::max)(worstSl, distSl);
			worstDf = (std::max)(worstDf, distDf);
		}
		std::printf("Burley: max CDF distance searchlight %.4f, diffuse %.4f\n", worstSl, worstDf);
		Require(worstDf < kAllowDiffuse, Fmt("diffuse CDF distance %.4f", worstDf));
	}

	// The multiple-scattering CDF distance of the walk's order >= 2 exits against normalized diffusion of length d.
	double MultipleCdfDistance(const SubsurfaceWalkResult& w, double d, double& at) {
		const double total = w.multipleScattering;
		double cum = 0.0, worst = 0.0;
		for (uint32_t k = 0; k < w.radiusBins; ++k) {
			cum += w.radialMultiple[k];
			const double edge = (k + 1) * w.maxRadius / w.radiusBins, diff = std::abs(cum / total - BurleyRadialCdf(edge, d));
			if (diff > worst) {
				worst = diff;
				at = edge;
			}
		}
		return worst;
	}

	void TestMultipleProfile() {
		// OP10.7: the multiple-scattering-only profile (Zhang and d'Eon 2025, slides 71-77) against the walk's order >= 2 exits
		// under diffuse incidence. The fitted shape (BurleyShapeMultiple) and share (SubsurfaceMultipleScatteringShare) are the
		// hybrid estimator's; the test prints the optimum d per albedo for refitting.
		const uint64_t n = 1u << 20;
		const double As[] = { 0.05, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.85, 0.9, 0.95, 0.98 };
		double worstShare = 0.0, worstCdf = 0.0, worstCdfHigh = 0.0;
		for (double A : As) {
			const double alpha = SubsurfaceSingleScatteringAlbedo(A, 0.0);
			const SubsurfaceWalkResult w = SubsurfaceSemiInfiniteWalk(alpha, 0.0, SubsurfaceIncidence::Diffuse, n, 1024, 64.0, kSeed + 301 + uint64_t(A * 1000));
			// The optimum: golden section on log d.
			double lo = std::log(0.02), hi = std::log(40.0), at = 0.0;
			for (int it = 0; it < 80; ++it) {
				const double m1 = lo + (hi - lo) * 0.381966, m2 = lo + (hi - lo) * 0.618034;
				if (MultipleCdfDistance(w, std::exp(m1), at) < MultipleCdfDistance(w, std::exp(m2), at)) hi = m2;
				else lo = m1;
			}
			const double dBest = std::exp(0.5 * (lo + hi)), best = MultipleCdfDistance(w, dBest, at);
			const double dFit = 1.0 / BurleyShapeMultiple(A);
			double atFit = 0.0;
			const double fit = MultipleCdfDistance(w, dFit, atFit);
			const double share = w.multipleScattering / w.reflectance, shareFit = SubsurfaceMultipleScatteringShare(A);
			std::printf("MS profile A %.2f: walk R %.5f (single %.5f, multiple %.5f, share %.4f, fit %.4f); best d %.5f mfp (s %.5f, CDF %.4f), fit d %.5f (CDF %.4f "
						"at r %.2f); beyond r 64: %.2g\n",
				A, w.reflectance, w.singleScattering, w.multipleScattering, share, shareFit, dBest, 1.0 / dBest, best, dFit, fit, atFit, w.beyondMultiple);
			worstShare = (std::max)(worstShare, std::abs(share - shareFit));
			if (A <= 0.9) worstCdf = (std::max)(worstCdf, fit);
			else worstCdfHigh = (std::max)(worstCdfHigh, fit);
		}
		// Anisotropic media (g 0.3, 0.6, 0.85): the share and the optimum d in reduced mean free paths (1 / (sigma_t - g sigma_s)),
		// against the fits' anisotropy terms.
		double worstShareG = 0.0, worstShapeG = 0.0;
		for (double g : { 0.3, 0.6, 0.85 }) {
			for (double A : { 0.1, 0.3, 0.5, 0.7, 0.9, 0.98 }) {
				const double alpha = SubsurfaceSingleScatteringAlbedo(A, g);
				const SubsurfaceWalkResult w = SubsurfaceSemiInfiniteWalk(alpha, g, SubsurfaceIncidence::Diffuse, n, 1024, 64.0, kSeed + 401 + uint64_t(A * 1000) + uint64_t(g * 100));
				const double reduced = 1.0 - g * alpha;
				double lo = std::log(0.02), hi = std::log(40.0), at = 0.0;
				for (int it = 0; it < 80; ++it) {
					const double m1 = lo + (hi - lo) * 0.381966, m2 = lo + (hi - lo) * 0.618034;
					if (MultipleCdfDistance(w, std::exp(m1), at) < MultipleCdfDistance(w, std::exp(m2), at)) hi = m2;
					else lo = m1;
				}
				const double dBest = std::exp(0.5 * (lo + hi)), best = MultipleCdfDistance(w, dBest, at);
				const double share = w.multipleScattering / w.reflectance, sBest = 1.0 / (dBest * reduced);
				std::printf("MS profile g %.2f A %.2f: walk R %.5f, share %.4f (fit %.4f); best d %.5f reduced mfp (s %.5f, fit %.5f, CDF %.4f)\n", g, A,
					w.reflectance, share, SubsurfaceMultipleScatteringShare(A, g), dBest * reduced, sBest, BurleyShapeMultiple(A, g), best);
				worstShareG = (std::max)(worstShareG, std::abs(share - SubsurfaceMultipleScatteringShare(A, g)));
				worstShapeG = (std::max)(worstShapeG, std::abs(BurleyShapeMultiple(A, g) / sBest - 1.0));
			}
		}
		std::printf("MS profile anisotropic: max share error %.4f, max shape error %.4f\n", worstShareG, worstShapeG);
		Require(worstShareG < kAllowMultipleShareAnisotropic, Fmt("anisotropic multiple-scattering share error %.4f", worstShareG));
		Require(worstShapeG < kAllowMultipleShapeAnisotropic, Fmt("anisotropic multiple-scattering shape error %.4f", worstShapeG));
		std::printf("MS profile: max share error %.4f, max CDF distance %.4f (A <= 0.9), %.4f (A > 0.9)\n", worstShare, worstCdf, worstCdfHigh);
		Require(worstShare < kAllowMultipleShare, Fmt("multiple-scattering share error %.4f", worstShare));
		Require(worstCdf < kAllowMultipleCdf, Fmt("multiple-scattering CDF distance %.4f", worstCdf));
		Require(worstCdfHigh < kAllowMultipleCdfHigh, Fmt("multiple-scattering CDF distance at high albedo %.4f", worstCdfHigh));
	}

	void TestKullaConty() {
		const uint64_t n = 1u << 20;
		for (double A : kAlbedos) {
			const double aO = SubsurfaceSingleScatteringAlbedo(A, 0.0), aK = SubsurfaceKullaContyAlbedo(A);
			const SubsurfaceWalkResult wO = SubsurfaceSemiInfiniteWalk(aO, 0.0, SubsurfaceIncidence::Diffuse, n, 1, 1.0e9, kSeed + 101 + uint64_t(A * 100));
			const SubsurfaceWalkResult wK = SubsurfaceSemiInfiniteWalk(aK, 0.0, SubsurfaceIncidence::Diffuse, n, 1, 1.0e9, kSeed + 201 + uint64_t(A * 100));
			const double scale = SubsurfaceKullaContyExtinctionScale(A);
			std::printf("Kulla-Conty A %.2f: alpha OpenPBR %.5f KC %.5f; walk R OpenPBR %.5f KC %.5f (+- %.5f); KC sigma_t scale 1/%.4f = %.4f x OpenPBR's\n", A, aO,
				aK, wO.reflectance, wK.reflectance, wK.standardError, scale, 1.0 / scale);
			Require(aK > 0.0 && aK <= 1.0 && wK.reflectance > 0.0 && wK.reflectance < 1.0, "Kulla-Conty sanity");
		}
	}

	void TestMedium() {
		struct Case { double A, mfp, g; };
		const Case cases[] = { { 0.8, 0.002, 0.0 }, { 0.5, 0.01, 0.6 }, { 0.9, 0.0, -0.3 }, { 0.3, 1.0e-7, 2.0 } };
		for (const Case& c : cases) {
			const SubsurfaceMedium m = SubsurfaceMediumFromOpenPbr(c.A, c.mfp, c.g);
			std::printf("medium A %.2f mfp %.3g g %+.1f: sigma_t %.6g sigma_s %.6g sigma_a %.6g g %.3f\n", c.A, c.mfp, c.g, m.sigmaT, m.sigmaS, m.sigmaA, m.g);
			const double mfp = (std::max)(c.mfp, kSubsurfaceMinMeanFreePath);
			Require(std::abs(m.sigmaT - 1.0 / mfp) <= 1.0e-12 * m.sigmaT, "sigma_t = 1 / max(mfp, floor)");
			Require(std::abs(m.sigmaS + m.sigmaA - m.sigmaT) <= 1.0e-12 * m.sigmaT, "sigma_s + sigma_a = sigma_t");
			Require(std::abs(m.sigmaS / m.sigmaT - SubsurfaceSingleScatteringAlbedo(c.A, m.g)) < 1.0e-12, "sigma_s = alpha sigma_t");
			Require(m.sigmaA >= 0.0 && std::abs(m.g) <= kSubsurfaceMaxAnisotropy, "medium ranges");
		}
	}

} // namespace

int main() {
	struct Test { const char* name; void (*fn)(); };
	const Test tests[] = { { "RoundTrip", TestRoundTrip }, { "Walk", TestWalk }, { "Albedo", TestAlbedo }, { "Burley", TestBurley }, { "MultipleProfile", TestMultipleProfile },
		{ "KullaConty", TestKullaConty }, { "Medium", TestMedium } };
	int failures = 0;
	for (const Test& t : tests) {
		const auto t0 = std::chrono::steady_clock::now();
		try {
			t.fn();
			std::printf("[pass] %s (%.2f s)\n", t.name, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
		} catch (const std::exception& e) {
			std::printf("[FAIL] %s: %s\n", t.name, e.what());
			++failures;
		}
	}
	return failures == 0 ? 0 : 1;
}
