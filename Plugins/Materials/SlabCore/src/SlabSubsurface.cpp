// Subsurface scattering's per-channel math (SlabSubsurface.h): OpenPBR's albedo conversion and medium, Kulla-Conty's
// alternative, Burley's normalized diffusion, and the semi-infinite random walk that checks them.
#include "SlabCore/SlabSubsurface.h"

#include "SlabCore/ParallelFor.h"

#include <algorithm>
#include <cmath>

namespace slab {

	namespace {

		constexpr double kPi = 3.14159265358979323846;
		// Paths per independent block of the walk: the unit of parallelism and of the random streams, so results do not depend on
		// the thread count.
		constexpr uint64_t kWalkBlock = 1u << 15;
		// Russian roulette below this weight (a path starts at 1), surviving with probability 1/2 at twice the weight.
		constexpr double kRouletteWeight = 1.0e-2;
		// The step cap: at the albedos a colour reaches (A <= 0.99 gives 1 - alpha* >= 4e-5) absorption alone takes a walk this
		// long below e^-40 of its weight; the cut energy is counted so a test can see it is negligible.
		constexpr uint32_t kMaxScatterings = 1u << 20;

		// splitmix64, as SlabThinMedium.cpp: a reproducible stream per (seed, block).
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

		// Turns unit direction d by the angle of cosine c about azimuth phi.
		void Scatter(double& dx, double& dy, double& dz, double c, double phi) {
			const double s = std::sqrt((std::max)(0.0, 1.0 - c * c)), cp = std::cos(phi), sp = std::sin(phi);
			double nx, ny, nz;
			if (std::abs(dz) > 0.99999) {
				nx = s * cp;
				ny = s * sp;
				nz = dz > 0.0 ? c : -c;
			} else {
				const double t = std::sqrt(1.0 - dz * dz);
				nx = s * (dx * dz * cp - dy * sp) / t + dx * c;
				ny = s * (dy * dz * cp + dx * sp) / t + dy * c;
				nz = -s * cp * t + dz * c;
			}
			const double inv = 1.0 / std::sqrt(nx * nx + ny * ny + nz * nz);
			dx = nx * inv;
			dy = ny * inv;
			dz = nz * inv;
		}

		struct WalkBlock {
			std::vector<double> radial, radialMultiple;
			double reflectance = 0.0, reflectanceSq = 0.0, single = 0.0, multiple = 0.0, beyondMultiple = 0.0, beyond = 0.0, cut = 0.0;
			uint64_t cutPaths = 0;
		};
	}

	double SubsurfaceSingleScatteringAlbedo(double A, double g) {
		A = std::clamp(A, kSubsurfaceMinAlbedo, 1.0);
		g = std::clamp(g, -kSubsurfaceMaxAnisotropy, kSubsurfaceMaxAnisotropy);
		// 0.139 s^2 - b s + c = 0, the smaller root as 2c / (b + sqrt(b^2 - 4 0.139 c)): no cancellation as A -> 1 (c -> 0).
		const double b = 1.139 + 1.17 * A, c = 1.0 - A;
		const double s = 2.0 * c / (b + std::sqrt((std::max)(0.0, b * b - 4.0 * 0.139 * c)));
		const double s2 = s * s;
		return std::clamp((1.0 - s2) / (1.0 - g * s2), 0.0, 1.0);
	}

	double SubsurfaceMultipleScatteringAlbedo(double alpha, double g) {
		alpha = std::clamp(alpha, 0.0, 1.0);
		g = std::clamp(g, -kSubsurfaceMaxAnisotropy, kSubsurfaceMaxAnisotropy);
		const double reduced = alpha * (1.0 - g) / (1.0 - alpha * g);
		const double s = std::sqrt((std::max)(0.0, 1.0 - reduced));
		return (1.0 - s) * (1.0 - 0.139 * s) / (1.0 + 1.17 * s);
	}

	double SubsurfaceKullaContyAlbedo(double A) { return 1.0 - std::exp(-5.09406 * A + 2.61188 * A * A - 4.31805 * A * A * A); }

	double SubsurfaceKullaContyExtinctionScale(double A) { return 1.9 - A + 3.5 * (A - 0.8) * (A - 0.8); }

	SubsurfaceMedium SubsurfaceMediumFromOpenPbr(double A, double meanFreePath, double g) {
		SubsurfaceMedium m;
		m.g = std::clamp(g, -kSubsurfaceMaxAnisotropy, kSubsurfaceMaxAnisotropy);
		m.sigmaT = 1.0 / (std::max)(meanFreePath, kSubsurfaceMinMeanFreePath);
		m.sigmaS = SubsurfaceSingleScatteringAlbedo(A, m.g) * m.sigmaT;
		m.sigmaA = m.sigmaT - m.sigmaS;
		return m;
	}

	double BurleyProfile(double r, double A, double d) {
		r = (std::max)(r, 1.0e-12);
		return A * (std::exp(-r / d) + std::exp(-r / (3.0 * d))) / (8.0 * kPi * d * r);
	}

	// OP10.7's fits to the walk's order >= 2 exits under diffuse incidence (SlabSubsurfaceTests MultipleProfile, 2^20 paths per
	// albedo at 0.05..0.98). At g 0: the optimum Burley shape (within 0.8 % of the golden-section optimum) and the share of the
	// reflectance that scattered more than once (within 0.002, fitted in sqrt(A)). Anisotropy (g 0.3, 0.6, 0.85): the
	// single-scattering share falls as (1 - g)^k(A), k = 1.0762 - 0.8342 e^{-A / 0.1906} (share within 0.027), and the shape in
	// reduced mean free paths grows by 1 + 0.4 g A (within 8 %). Twins in slabSubsurfaceHybrid.hlsli.
	double BurleyShapeMultiple(double A, double g) {
		A = std::clamp(A, 0.0, 1.0);
		return (((-0.6168 * A + 1.4518) * A - 2.3512) * A + 2.0159) * (1.0 + 0.4 * std::clamp(g, -1.0, 1.0) * A);
	}

	double SubsurfaceMultipleScatteringShare(double A, double g) {
		A = std::clamp(A, 0.0, 1.0);
		const double x = std::sqrt(A);
		const double share0 = std::clamp((((1.1714 * x - 3.2239) * x + 2.5354) * x + 0.3622) * x - 0.0484, 0.0, 1.0);
		const double k = 1.0762 - 0.8342 * std::exp(-A / 0.1906);
		return std::clamp(1.0 - (1.0 - share0) * std::pow(1.0 - std::clamp(g, -0.999, 0.999), k), 0.0, 1.0);
	}

	double BurleyRadialCdf(double r, double d) { return 1.0 - 0.25 * std::exp(-r / d) - 0.75 * std::exp(-r / (3.0 * d)); }

	double SubsurfaceWalkResult::RadialCdf(uint32_t bin) const {
		if (reflectance <= 0.0) return 0.0;
		double sum = 0.0;
		for (uint32_t k = 0; k <= bin && k < radiusBins; ++k) sum += radial[k];
		return sum / reflectance;
	}

	SubsurfaceWalkResult SubsurfaceSemiInfiniteWalk(double alpha, double g, SubsurfaceIncidence incidence, uint64_t paths, uint32_t radiusBins,
		double maxRadius, uint64_t seed) {
		SubsurfaceWalkResult r;
		r.radiusBins = (std::max)(radiusBins, 1u);
		r.maxRadius = maxRadius > 0.0 ? maxRadius : 1.0;
		r.radial.assign(r.radiusBins, 0.0);
		r.radialMultiple.assign(r.radiusBins, 0.0);
		r.paths = paths;
		if (paths == 0) return r;
		alpha = std::clamp(alpha, 0.0, 1.0);
		g = std::clamp(g, -kSubsurfaceMaxAnisotropy, kSubsurfaceMaxAnisotropy);
		const double binScale = double(r.radiusBins) / r.maxRadius;

		const size_t blocks = size_t((paths + kWalkBlock - 1) / kWalkBlock);
		std::vector<WalkBlock> parts(blocks);
		ParallelFor(blocks, [&](size_t b) {
			WalkBlock& part = parts[b];
			part.radial.assign(r.radiusBins, 0.0);
			part.radialMultiple.assign(r.radiusBins, 0.0);
			Rng rng{ (seed * 0x632be59bd9b4e019ull + 1u) ^ (uint64_t(b) * 0xd1b54a32d192ed03ull) };
			const uint64_t first = uint64_t(b) * kWalkBlock, count = (std::min)(kWalkBlock, paths - first);
			for (uint64_t p = 0; p < count; ++p) {
				double x = 0.0, y = 0.0, z = 0.0, dx = 0.0, dy = 0.0, dz = 1.0;
				if (incidence == SubsurfaceIncidence::Diffuse) {
					// Cosine-distributed: mu = sqrt(u).
					const double u = rng.Next(), phi = 2.0 * kPi * rng.Next(), sinT = std::sqrt(1.0 - u);
					dz = std::sqrt(u);
					dx = sinT * std::cos(phi);
					dy = sinT * std::sin(phi);
				}
				double w = 1.0;
				uint32_t order = 0;
				for (;;) {
					const double t = -std::log(rng.Next());
					const double nz = z + dz * t;
					if (nz < 0.0) {
						// Out through the face: where the segment crosses z = 0.
						const double tt = z / -dz, ex = x + dx * tt, ey = y + dy * tt;
						const double radius = std::sqrt(ex * ex + ey * ey);
						part.reflectance += w;
						part.reflectanceSq += w * w;
						if (order == 1) part.single += w;
						if (order >= 2) part.multiple += w;
						const double bin = radius * binScale;
						if (bin < double(r.radiusBins)) {
							part.radial[uint32_t(bin)] += w;
							if (order >= 2) part.radialMultiple[uint32_t(bin)] += w;
						} else {
							part.beyond += w;
							if (order >= 2) part.beyondMultiple += w;
						}
						break;
					}
					x += dx * t;
					y += dy * t;
					z = nz;
					w *= alpha;
					if (++order > kMaxScatterings) {
						part.cut += w;
						++part.cutPaths;
						break;
					}
					if (w < kRouletteWeight) {
						if (w <= 0.0 || rng.Next() < 0.5) break;
						w *= 2.0;
					}
					Scatter(dx, dy, dz, SampleHgCosine(g, rng.Next()), 2.0 * kPi * rng.Next());
				}
			}
		});

		double sum = 0.0, sumSq = 0.0;
		for (const WalkBlock& part : parts) {
			sum += part.reflectance;
			sumSq += part.reflectanceSq;
			r.singleScattering += part.single;
			r.multipleScattering += part.multiple;
			r.beyondMultiple += part.beyondMultiple;
			r.beyond += part.beyond;
			r.cut += part.cut;
			r.cutPaths += part.cutPaths;
			for (uint32_t k = 0; k < r.radiusBins; ++k) {
				r.radial[k] += part.radial[k];
				r.radialMultiple[k] += part.radialMultiple[k];
			}
		}
		const double inv = 1.0 / double(paths);
		r.reflectance = sum * inv;
		r.standardError = std::sqrt((std::max)(0.0, sumSq * inv - r.reflectance * r.reflectance) * inv);
		r.singleScattering *= inv;
		r.multipleScattering *= inv;
		r.beyondMultiple *= inv;
		r.beyond *= inv;
		r.cut *= inv;
		for (double& v : r.radial) v *= inv;
		for (double& v : r.radialMultiple) v *= inv;
		return r;
	}

} // namespace slab
