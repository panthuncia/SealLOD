// SlabGlintTests (docs/material/Slab_Implementation_Plan.md P5b.2): the glint distribution variant (SlabGlint.h).
//   - DiskMap: T maps GGX's projected NDF onto the uniform unit disk (|q|^2 is the sampler's xi exactly, |dT/d omega| =
//     pi D cos by finite differences) and inverts.
//   - NeighbourhoodMatchesBruteForce: at one level, the 2 x 2 x 2 x 2 neighbourhood equals the sum over every candidate when
//     the facets are narrower than an angular cell; with broad facets its compensation matches the omitted candidates'
//     mean, and its erf rectangle is the quadrature of the square outside the box (the disk's within 1e-3).
//   - DenseLimit: the mean of S over the surface is 1 (mean D_glint / D_GGX), across levels, blends, roughnesses and
//     microroughnesses.
//   - Storage: the deferred record round-trips within its quantization.
//   - Sampling: a glinted surface sampled by the smooth lobe's sampler estimates the quadrature of its Evaluate, and the
//     variant leaves Pdf and DirectionalAlbedo the smooth lobe's.
// Tests run concurrently.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <future>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabCore/SlabGlint.h"
#include "SlabCore/SlabSurface.h"

using namespace slab;

namespace {

	void Require(bool condition, const std::string& message) {
		if (!condition) throw std::runtime_error(message);
	}

	double GgxD(double alpha, Vec3 h) {
		if (h.z <= 0.0) return 0.0;
		const double a2 = alpha * alpha;
		const double d = h.x * h.x + h.y * h.y + h.z * h.z * a2;
		return a2 / (kPi * d * d);
	}

	// A context at a chosen level and blend with an isotropic footprint (l0-cells), at a random position.
	GlintContext Context(std::mt19937_64& rng, uint32_t level, double blend, double sigma, double microRoughness) {
		std::uniform_real_distribution<double> u(0.0, 1.0);
		GlintContext c;
		c.level = level;
		c.blend = blend;
		c.sigma = { sigma * sigma, 0.0, sigma * sigma };
		c.microRoughness = microRoughness;
		c.cell = { uint32_t(u(rng) * kGlintPeriodCells) % kGlintPeriodCells, uint32_t(u(rng) * kGlintPeriodCells) % kGlintPeriodCells };
		c.fraction = { u(rng), u(rng) };
		return c;
	}

	Vec3 HalfVectorAt(double radius, double angle, double alpha) {
		return GlintFromDisk({ radius * std::cos(angle), radius * std::sin(angle) }, alpha);
	}

	void TestDiskMap() {
		std::mt19937_64 rng(11);
		std::uniform_real_distribution<double> u(0.0, 1.0);
		for (double alpha : { 0.02, 0.1, 0.4, 1.0 }) {
			for (int i = 0; i < 2000; ++i) {
				const double xi = u(rng), phi = 2.0 * kPi * u(rng);
				// GGX projected-NDF sampling: tan^2 theta = alpha^2 xi / (1 - xi).
				const double tan2 = alpha * alpha * xi / (std::max)(1.0 - xi, 1.0e-12);
				const double cosT = 1.0 / std::sqrt(1.0 + tan2), sinT = std::sqrt((std::max)(0.0, 1.0 - cosT * cosT));
				const Vec3 h{ sinT * std::cos(phi), sinT * std::sin(phi), cosT };
				const auto q = GlintToDisk(h, alpha);
				Require(std::abs(q[0] * q[0] + q[1] * q[1] - xi) < 1.0e-9, std::format("|q|^2 {} != xi {} (alpha {})", q[0] * q[0] + q[1] * q[1], xi, alpha));
				if (xi > 1.0e-6) {
					const double dphi = std::remainder(std::atan2(q[1], q[0]) - phi, 2.0 * kPi);
					Require(std::abs(dphi) < 1.0e-9, "T keeps the azimuth");
				}
				const Vec3 back = GlintFromDisk(q, alpha);
				Require(Length(back - h) < 1.0e-9, "T^-1 T = 1");
			}
			// |dT / d omega_h| = pi D(h) cos(theta_h), by the area of a small cap's image.
			for (double radius : { 0.0, 0.3, 0.6, 0.9 }) {
				const Vec3 h = HalfVectorAt(radius, 0.7, alpha);
				const Vec3 t1 = Normalize(Cross(std::abs(h.z) < 0.9 ? Vec3{ 0, 0, 1 } : Vec3{ 1, 0, 0 }, h));
				const Vec3 t2 = Cross(h, t1);
				const double e = 1.0e-5;
				const auto q0 = GlintToDisk(h, alpha);
				const auto qa = GlintToDisk(Normalize(h + t1 * e), alpha);
				const auto qb = GlintToDisk(Normalize(h + t2 * e), alpha);
				const double area = std::abs((qa[0] - q0[0]) * (qb[1] - q0[1]) - (qa[1] - q0[1]) * (qb[0] - q0[0])) / (e * e);
				const double expected = kPi * GgxD(alpha, h) * h.z;
				Require(std::abs(area / expected - 1.0) < 1.0e-3, std::format("Jacobian {} vs pi D cos {} (alpha {}, |q| {})", area, expected, alpha, radius));
			}
		}
	}

	void TestNeighbourhoodMatchesBruteForce() {
		std::mt19937_64 rng(23);
		std::uniform_real_distribution<double> u(0.0, 1.0);
		const double alpha = 0.3;
		// Narrow facets: everything within reach of the query lies in the explicit neighbourhood, so it is the whole sum.
		{
			double worst = 0.0;
			for (int i = 0; i < 400; ++i) {
				const uint32_t level = 1u + uint32_t(i % 3);
				const GlintContext c = Context(rng, level, 0.0, 0.12, 0.004);
				const auto q = GlintToDisk(HalfVectorAt(0.9 * std::sqrt(u(rng)), 2.0 * kPi * u(rng), alpha), alpha);
				const double sigmaA = GlintAngularSigma(1.0 - (q[0] * q[0] + q[1] * q[1]), alpha, c.microRoughness);
				const GlintLevelTerms n = GlintLevel(c, level, 1.0, q, sigmaA);
				const double brute = GlintLevelBruteForce(c, level, q, sigmaA, 3);
				const double scale = (std::max)(brute, 1.0e-3);
				worst = (std::max)(worst, std::abs(n.explicitSum + n.compensation - brute) / scale);
			}
			Require(worst < 1.0e-6, std::format("narrow facets: neighbourhood vs every candidate {:.3g}", worst));
			std::printf("  narrow facets: neighbourhood + C vs brute force, worst %.3g\n", worst);
		}
		// Broad facets (an angular cell is two to four sigma): the compensation stands for the omitted candidates' mean. Paired
		// per query, so the spread is the omitted candidates' alone.
		{
			double diff = 0.0, diff2 = 0.0, compensation = 0.0;
			const int n = 20000;
			for (int i = 0; i < n; ++i) {
				const uint32_t level = 2u + uint32_t(i % 2);
				const GlintContext c = Context(rng, level, 0.0, 0.12, 0.04);
				const auto q = GlintToDisk(HalfVectorAt(0.6 * std::sqrt(u(rng)), 2.0 * kPi * u(rng), alpha), alpha);
				const double sigmaA = GlintAngularSigma(1.0 - (q[0] * q[0] + q[1] * q[1]), alpha, c.microRoughness);
				const GlintLevelTerms t = GlintLevel(c, level, 1.0, q, sigmaA);
				const double omitted = GlintLevelBruteForce(c, level, q, sigmaA, 3) - t.explicitSum;
				diff += omitted - t.compensation;
				diff2 += (omitted - t.compensation) * (omitted - t.compensation);
				compensation += t.compensation;
			}
			const double mean = diff / n, err = std::sqrt((std::max)(diff2 / n - mean * mean, 0.0) / n);
			std::printf("  broad facets: omitted - compensation %.5f +- %.5f (compensation %.5f)\n", mean, err, compensation / n);
			Require(std::abs(mean) < 4.0 * err + 1.0e-4 && err < 0.1 * compensation / n,
				std::format("compensation vs omitted candidates: {:.5f} +- {:.5f}", mean, err));
		}
	}

	// The compensation's erf rectangle is the Gaussian's mass over the square outside the explicit box (quadrature), and the
	// square stands in for the disk: within 1e-3 of the disk's mass for queries at most 0.6 from the centre.
	void TestCompensationQuadrature() {
		std::mt19937_64 rng(29);
		std::uniform_real_distribution<double> u(0.0, 1.0);
		const int grid = 1600;
		const double step = 2.0 / grid;
		double worstSquare = 0.0, worstDisk = 0.0;
		for (int i = 0; i < 24; ++i) {
			const double alpha = 0.2 + 0.3 * u(rng);
			const uint32_t level = 1u + uint32_t(i % 4);
			const GlintContext c = Context(rng, level, 0.0, 0.12, 0.01 + 0.05 * u(rng));
			const auto q = GlintToDisk(HalfVectorAt(0.6 * std::sqrt(u(rng)), 2.0 * kPi * u(rng), alpha), alpha);
			const double sigmaA = GlintAngularSigma(1.0 - (q[0] * q[0] + q[1] * q[1]), alpha, c.microRoughness);
			const GlintLevelTerms t = GlintLevel(c, level, 1.0, q, sigmaA);
			const double cells = double(1u << level), width = 2.0 / cells;
			const double bx = std::floor((q[0] + 1.0) * 0.5 * cells - 0.5) * width - 1.0, by = std::floor((q[1] + 1.0) * 0.5 * cells - 0.5) * width - 1.0;
			double square = 0.0, disk = 0.0;
			for (int y = 0; y < grid; ++y) {
				for (int x = 0; x < grid; ++x) {
					const double mx = -1.0 + (x + 0.5) * step, my = -1.0 + (y + 0.5) * step;
					if (mx >= bx && mx < bx + 2.0 * width && my >= by && my < by + 2.0 * width) continue;
					const double dx = q[0] - mx, dy = q[1] - my;
					const double g = std::exp(-0.5 * (dx * dx + dy * dy) / (sigmaA * sigmaA)) / (2.0 * kPi * sigmaA * sigmaA) * step * step;
					square += g;
					if (mx * mx + my * my <= 1.0) disk += g;
				}
			}
			worstSquare = (std::max)(worstSquare, std::abs(square - t.compensation));
			worstDisk = (std::max)(worstDisk, std::abs(disk - t.compensation));
		}
		std::printf("  compensation vs quadrature: square %.2g, disk %.2g\n", worstSquare, worstDisk);
		Require(worstSquare < 2.0e-4, std::format("compensation vs the square's quadrature {:.3g}", worstSquare));
		Require(worstDisk < 1.0e-3, std::format("compensation vs the disk's quadrature {:.3g}", worstDisk));
	}

	void TestDenseLimit() {
		struct Case {
			double alpha, microRoughness, radius, sigma, blend;
			uint32_t level;
		};
		// Dense: the footprint covers enough candidates that the mean converges (levels 4 and up; a sparser footprint's mean is
		// the same formula, NeighbourhoodMatchesBruteForce covers it, but its spread needs billions of samples).
		std::vector<Case> cases;
		for (double alpha : { 0.1, 0.5 }) {
			for (double micro : { 0.01, 0.06 }) {
				for (double radius : { 0.0, 0.5, 0.75 }) {
					cases.push_back({ alpha, micro, radius, 0.2, 0.3, 4 });
					cases.push_back({ alpha, micro, radius, 0.15, 0.85, 6 });
					cases.push_back({ alpha, micro, radius, 0.2, 0.5, 9 });
					cases.push_back({ alpha, micro, radius, 0.2, 0.0, 14 });
				}
			}
		}
		std::vector<std::future<std::string>> results;
		for (size_t k = 0; k < cases.size(); ++k) {
			results.push_back(std::async(std::launch::async, [k, c = cases[k]] {
				std::mt19937_64 rng(1000 + k);
				std::uniform_real_distribution<double> u(0.0, 1.0);
				const int n = c.level <= 4 ? 1000000 : 200000; // level 4 is the sparsest: its spread needs more
				double sum = 0.0, sum2 = 0.0;
				for (int i = 0; i < n; ++i) {
					const GlintContext ctx = Context(rng, c.level, c.blend, c.sigma, c.microRoughness);
					// Around the radius (within 0.1 in the disk), so the mean also runs over the facets' angular jitter.
					const double jr = 0.1 * std::sqrt(u(rng)), ja = 2.0 * kPi * u(rng);
					const double angle = 2.0 * kPi * u(rng);
					const std::array<double, 2> q = { c.radius * std::cos(angle) + jr * std::cos(ja), c.radius * std::sin(angle) + jr * std::sin(ja) };
					const Vec3 h = GlintFromDisk(q, c.alpha);
					const double s = GlintModulation(ctx, c.alpha, h);
					sum += s;
					sum2 += s * s;
				}
				const double mean = sum / n;
				const double err = std::sqrt((std::max)(sum2 / n - mean * mean, 0.0) / n);
				const bool ok = std::abs(mean - 1.0) < 0.01 + 4.0 * err && err < 0.01;
				return std::format("{} alpha {} micro {} |q| {} level {}+{}: mean S {:.4f} +- {:.4f}", ok ? "ok  " : "FAIL", c.alpha, c.microRoughness,
					c.radius, c.level, c.blend, mean, err);
			}));
		}
		int failures = 0;
		for (auto& r : results) {
			const std::string line = r.get();
			std::printf("  %s\n", line.c_str());
			failures += line.rfind("FAIL", 0) == 0;
		}
		Require(failures == 0, std::format("{} dense-limit cases off", failures));
	}

	void TestStorage() {
		std::mt19937_64 rng(5);
		std::uniform_real_distribution<double> u(0.0, 1.0);
		for (int i = 0; i < 5000; ++i) {
			GlintContext c = Context(rng, uint32_t(u(rng) * 40.0), u(rng), 0.02 + 0.3 * u(rng), std::exp(std::log(1.0e-3) * u(rng)));
			c.sigma[1] = (u(rng) - 0.5) * c.sigma[0];
			const GlintContext d = DecodeGlint(EncodeGlint(c));
			Require(d.level == c.level, "level");
			const double step = 1.0 / double(1u << kGlintFractionBits);
			for (int a = 0; a < 2; ++a) {
				const double x = double(c.cell[a]) + c.fraction[a], y = double(d.cell[a]) + d.fraction[a];
				const double diff = std::abs(std::remainder(x - y, double(kGlintPeriodCells)));
				Require(diff <= 0.5 * step + 1.0e-12, std::format("position off by {}", diff));
			}
			for (int k = 0; k < 3; ++k) Require(std::abs(d.sigma[k] - c.sigma[k]) <= 1.0e-3 * c.sigma[0], "footprint");
			Require(std::abs(d.blend - c.blend) <= 0.5 / 255.0 + 1.0e-12, "blend");
			Require(std::abs(std::log(d.microRoughness / c.microRoughness)) <= 0.5 * std::log(1000.0) / 255.0 + 1.0e-9, "microroughness");
		}
	}

	void TestPrepare() {
		// The level puts the footprint's major standard deviation at 1 / kGlintLevelScale to 2 / kGlintLevelScale of a cell
		// of the lower level, and the position is uv sqrt(density) / 2^level.
		GlintParameters p;
		p.density = 1.0e8;
		p.filterWidth = 1.0;
		for (double footprint : { 1.0e-6, 1.0e-4, 3.0e-3, 0.05 }) {
			const GlintContext c = PrepareGlintContext(p, { 0.3712, 7.25 }, { footprint, 0.0 }, { 0.0, 0.25 * footprint });
			const double sigmaMajor = footprint * 1.0e4 / std::ldexp(1.0, int(c.level));
			if (c.level > 0 || c.blend > 0.0) {
				Require(sigmaMajor * kGlintLevelScale >= 1.0 - 1.0e-9 && sigmaMajor * kGlintLevelScale < 2.0 + 1.0e-9,
					std::format("footprint {}: sigma {} l0-cells at level {}", footprint, sigmaMajor, c.level));
			}
			Require(std::abs(c.sigma[0] - (sigmaMajor * sigmaMajor + kGlintMinFootprintSigma * kGlintMinFootprintSigma)) < 1.0e-9, "footprint covariance");
			const double x = 0.3712 * 1.0e4 / std::ldexp(1.0, int(c.level));
			const double stored = double(c.cell[0]) + c.fraction[0];
			Require(std::abs(std::remainder(stored - x, double(kGlintPeriodCells))) < 1.0e-6, "position");
		}
	}

	// A glinted metal sampled by the smooth lobe's sampler: the estimate of the hemispherical integral of Evaluate matches its
	// quadrature (the sampler covers the glints' support, value = f / pdf), and Pdf and DirectionalAlbedo are the smooth
	// surface's.
	void TestSampling() {
		static const SlabTables tables = BuildSlabTables();
		SlabParameters p;
		p.diffuseAlbedo = Splat(0.0);
		p.f0 = Vec3{ 0.95, 0.8, 0.5 };
		p.f90 = Splat(1.0);
		p.roughness = 0.5;
		EvaluatedSurface smooth;
		smooth.closures.push_back(MakeSlabClosure(p));
		std::mt19937_64 rng(41);
		EvaluatedSurface glinted = smooth;
		glinted.extensions.push_back(MakeGlintExtension(Context(rng, 3, 0.4, 0.15, 0.05), 0));
		const SlabSurfaceModel a(tables, smooth), b(tables, glinted);
		const Vec3 v = Normalize(Vec3{ std::sin(0.7), 0.0, std::cos(0.7) });
		std::uniform_real_distribution<double> u(0.0, 1.0);
		for (int i = 0; i < 2000; ++i) {
			const double mu = u(rng), phi = 2.0 * kPi * u(rng), s = std::sqrt(1.0 - mu * mu);
			const Vec3 l{ s * std::cos(phi), s * std::sin(phi), mu };
			Require(a.Pdf(l, v) == b.Pdf(l, v), "the variant leaves Pdf the smooth lobe's");
		}
		const Vec3 da = a.DirectionalAlbedo(v).Total() - b.DirectionalAlbedo(v).Total();
		Require(da.x == 0.0 && da.y == 0.0 && da.z == 0.0, "the variant leaves the albedo the smooth lobe's");
		// Quadrature: dOmega = dmu dphi.
		const int nm = 768, np = 1536;
		Vec3 quadrature;
		for (int i = 0; i < nm; ++i) {
			const double mu = (i + 0.5) / nm, s = std::sqrt(1.0 - mu * mu);
			for (int j = 0; j < np; ++j) {
				const double phi = 2.0 * kPi * (j + 0.5) / np;
				quadrature += b.Evaluate({ s * std::cos(phi), s * std::sin(phi), mu }, v).Total() * (2.0 * kPi / (double(nm) * np));
			}
		}
		const int n = 2000000;
		Vec3 sum, sum2;
		for (int i = 0; i < n; ++i) {
			const SurfaceSample smp = b.Sample(v, { u(rng), u(rng), u(rng) });
			if (!smp.valid) continue;
			Require(std::abs(smp.pdf - b.Pdf(smp.l, v)) <= 1.0e-9 * (std::max)(smp.pdf, 1.0), "the sample's pdf is Pdf");
			sum += smp.value;
			sum2 += smp.value * smp.value;
		}
		const Vec3 mean = sum * (1.0 / n);
		const double err = std::sqrt((std::max)(sum2.y / n - mean.y * mean.y, 0.0) / n);
		std::printf("  glinted metal: sampled %.5f +- %.5f, quadrature %.5f (smooth albedo %.5f)\n", mean.y, err, quadrature.y, a.DirectionalAlbedo(v).Total().y);
		Require(std::abs(mean.y - quadrature.y) < 4.0 * err + 2.0e-3 * quadrature.y,
			std::format("sampled {:.5f} +- {:.5f} vs quadrature {:.5f}", mean.y, err, quadrature.y));
	}

} // namespace

int main() {
	struct Test { const char* name; void (*fn)(); };
	const Test tests[] = {
		{ "DiskMap", TestDiskMap },
		{ "NeighbourhoodMatchesBruteForce", TestNeighbourhoodMatchesBruteForce },
		{ "CompensationQuadrature", TestCompensationQuadrature },
		{ "DenseLimit", TestDenseLimit },
		{ "Storage", TestStorage },
		{ "Prepare", TestPrepare },
		{ "Sampling", TestSampling },
	};
	int failures = 0;
	for (const Test& test : tests) {
		try {
			test.fn();
			std::printf("[pass] %s\n", test.name);
		} catch (const std::exception& e) {
			std::printf("[FAIL] %s: %s\n", test.name, e.what());
			++failures;
		}
	}
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
