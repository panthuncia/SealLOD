#include "SlabCore/SlabGlint.h"

#include <algorithm>
#include <cmath>

#include "SlabCore/SlabStorage.h"

namespace slab {

	namespace {

		constexpr double kInvSqrt2 = 0.70710678118654752440;

		double UnitFloat(uint32_t u) { return double(u >> 8) * (1.0 / 16777216.0); }

		double Smoothstep(double a, double b, double x) {
			if (b <= a) return x >= b ? 1.0 : 0.0;
			const double t = std::clamp((x - a) / (b - a), 0.0, 1.0);
			return t * t * (3.0 - 2.0 * t);
		}

		double GaussianInterval(double center, double sigma, double lo, double hi) {
			if (hi <= lo) return 0.0;
			const double scale = kInvSqrt2 / sigma;
			return 0.5 * (std::erf((hi - center) * scale) - std::erf((lo - center) * scale));
		}

		// The footprint Gaussian in l0-cells at offset d.
		struct SpatialGaussian {
			double ixx = 0.0, ixy = 0.0, iyy = 0.0; // the inverse covariance
			double norm = 0.0;
			double operator()(double dx, double dy) const {
				return norm * std::exp(-0.5 * (ixx * dx * dx + 2.0 * ixy * dx * dy + iyy * dy * dy));
			}
		};

		SpatialGaussian MakeSpatialGaussian(const std::array<double, 3>& s) {
			SpatialGaussian g;
			const double det = (std::max)(s[0] * s[2] - s[1] * s[1], 1.0e-30);
			g.ixx = s[2] / det;
			g.ixy = -s[1] / det;
			g.iyy = s[0] / det;
			g.norm = 1.0 / (2.0 * kPi * std::sqrt(det));
			return g;
		}

		// The point's l-cell and its position within it, for level l = l0 + shift.
		struct LevelPoint {
			std::array<uint32_t, 2> cell;
			std::array<double, 2> fraction;
			uint32_t period;
		};

		LevelPoint AtLevel(const GlintContext& c, uint32_t shift) {
			LevelPoint p;
			const double scale = 1.0 / double(1u << shift);
			const uint32_t mask = (1u << shift) - 1u;
			p.period = kGlintPeriodCells >> shift;
			for (int a = 0; a < 2; ++a) {
				p.cell[a] = c.cell[a] >> shift;
				p.fraction[a] = (double(c.cell[a] & mask) + c.fraction[a]) * scale;
			}
			return p;
		}

		uint32_t Wrap(int64_t cell, uint32_t period) {
			const int64_t p = int64_t(period);
			return uint32_t(((cell % p) + p) % p);
		}

		uint32_t MicroRoughnessCode(double m) {
			const double v = std::log(std::clamp(m, kGlintMinMicroRoughness, kGlintMaxMicroRoughness) / kGlintMinMicroRoughness) /
							 std::log(kGlintMaxMicroRoughness / kGlintMinMicroRoughness);
			return uint32_t(std::lround(std::clamp(v, 0.0, 1.0) * 255.0));
		}

		double MicroRoughnessOfCode(uint32_t code) {
			return kGlintMinMicroRoughness * std::pow(kGlintMaxMicroRoughness / kGlintMinMicroRoughness, double(code) / 255.0);
		}

	} // namespace

	GlintContext PrepareGlintContext(const GlintParameters& p, std::array<double, 2> uv, std::array<double, 2> dUVdx, std::array<double, 2> dUVdy) {
		GlintContext c;
		c.microRoughness = std::clamp(p.microRoughness, kGlintMinMicroRoughness, kGlintMaxMicroRoughness);
		const double r0 = std::sqrt((std::max)(p.density, 1.0e-12));
		const double k = p.filterWidth * p.filterWidth * r0 * r0;
		// Sigma_s = f^2 (u_x u_x^T + u_y u_y^T), in level-0 cells.
		const double sxx = k * (dUVdx[0] * dUVdx[0] + dUVdy[0] * dUVdy[0]);
		const double sxy = k * (dUVdx[0] * dUVdx[1] + dUVdy[0] * dUVdy[1]);
		const double syy = k * (dUVdx[1] * dUVdx[1] + dUVdy[1] * dUVdy[1]);
		const double half = 0.5 * (sxx + syy);
		const double major = half + std::sqrt((std::max)(0.25 * (sxx - syy) * (sxx - syy) + sxy * sxy, 0.0));
		const double lambda = (std::max)(0.0, std::log2(kGlintLevelScale * std::sqrt((std::max)(major, 1.0e-30))));
		c.level = (std::min)(uint32_t(std::floor(lambda)), 63u);
		c.blend = c.level == 63u ? 0.0 : lambda - double(c.level);
		const double cellScale = std::ldexp(1.0, -int(c.level));
		const double floor2 = kGlintMinFootprintSigma * kGlintMinFootprintSigma;
		c.sigma = { sxx * cellScale * cellScale + floor2, sxy * cellScale * cellScale, syy * cellScale * cellScale + floor2 };
		for (int a = 0; a < 2; ++a) {
			const double x = uv[a] * r0 * cellScale;
			const double whole = std::floor(x);
			c.cell[a] = Wrap(int64_t(std::fmod(whole, double(kGlintPeriodCells))), kGlintPeriodCells);
			c.fraction[a] = x - whole;
		}
		return c;
	}

	std::array<double, 2> GlintToDisk(Vec3 h, double alpha) {
		const Vec3 v = Normalize(Vec3{ h.x / alpha, h.y / alpha, h.z });
		return { v.x, v.y };
	}

	Vec3 GlintFromDisk(std::array<double, 2> q, double alpha) {
		const double z = std::sqrt((std::max)(0.0, 1.0 - q[0] * q[0] - q[1] * q[1]));
		return Normalize(Vec3{ alpha * q[0], alpha * q[1], z });
	}

	double GlintAngularSigma(double oneMinusQ2, double alpha, double microRoughness) {
		return (std::max)(microRoughness * oneMinusQ2 * kInvSqrt2 / alpha, 1.0e-6);
	}

	double GlintDiskComplement(Vec3 h, double alpha) {
		const double z = Normalize(Vec3{ h.x / alpha, h.y / alpha, h.z }).z;
		return z * z;
	}

	std::array<uint32_t, 4> GlintHash(std::array<uint32_t, 4> v) {
		for (uint32_t& x : v) x = x * 1664525u + 1013904223u;
		v[0] += v[1] * v[3];
		v[1] += v[2] * v[0];
		v[2] += v[0] * v[1];
		v[3] += v[1] * v[2];
		for (uint32_t& x : v) x ^= x >> 16u;
		v[0] += v[1] * v[3];
		v[1] += v[2] * v[0];
		v[2] += v[0] * v[1];
		v[3] += v[1] * v[2];
		return v;
	}

	GlintCandidate GlintCandidateAt(uint32_t level, std::array<uint32_t, 2> cellS, std::array<uint32_t, 2> cellA) {
		const std::array<uint32_t, 4> h = GlintHash({ cellS[0], cellS[1], cellA[0] | (cellA[1] << 16u), level });
		const std::array<uint32_t, 4> h2 = GlintHash(h);
		GlintCandidate g;
		g.spatial = { UnitFloat(h[0]), UnitFloat(h[1]) };
		g.angular = { UnitFloat(h[2]), UnitFloat(h[3]) };
		g.roulette = UnitFloat(h2[0]);
		return g;
	}

	double GlintRoulette(double r, double w) {
		return Smoothstep((std::max)(0.0, r - kGlintRouletteSoftness), (std::min)(1.0, r + kGlintRouletteSoftness), w);
	}

	double GlintGaussianRectangle(std::array<double, 2> q, double sigma, std::array<double, 2> lo, std::array<double, 2> hi) {
		return GaussianInterval(q[0], sigma, lo[0], hi[0]) * GaussianInterval(q[1], sigma, lo[1], hi[1]);
	}

	GlintLevelTerms GlintLevel(const GlintContext& c, uint32_t level, double w, std::array<double, 2> q, double sigmaA) {
		GlintLevelTerms terms;
		const double whole = GlintGaussianRectangle(q, sigmaA, { -1.0, -1.0 }, { 1.0, 1.0 });
		if (level > kGlintMaxExplicitLevel) {
			terms.compensation = whole;
			return terms;
		}
		const uint32_t shift = level - c.level;
		const LevelPoint p = AtLevel(c, shift);
		const SpatialGaussian gs = MakeSpatialGaussian(c.sigma);
		const double cellsPerAxis = double(1u << level);
		const double cellWidth = 2.0 / cellsPerAxis; // angular cell width in q
		const double spatialScale = double(1u << shift); // l-cells to l0-cells
		// The 2 x 2 neighbourhoods nearest the point: base = floor(coordinate - 1/2).
		const int baseS[2] = { p.fraction[0] < 0.5 ? -1 : 0, p.fraction[1] < 0.5 ? -1 : 0 };
		const int64_t baseA[2] = { int64_t(std::floor((q[0] + 1.0) * 0.5 * cellsPerAxis - 0.5)),
			int64_t(std::floor((q[1] + 1.0) * 0.5 * cellsPerAxis - 0.5)) };
		const double inverseTwoSigma2 = 0.5 / (sigmaA * sigmaA);
		const double angularNorm = 1.0 / (2.0 * kPi * sigmaA * sigmaA);
		double sum = 0.0;
		for (int sy = 0; sy < 2; ++sy) {
			for (int sx = 0; sx < 2; ++sx) {
				const int rx = baseS[0] + sx, ry = baseS[1] + sy;
				const std::array<uint32_t, 2> cellS = { Wrap(int64_t(p.cell[0]) + rx, p.period), Wrap(int64_t(p.cell[1]) + ry, p.period) };
				for (int ay = 0; ay < 2; ++ay) {
					for (int ax = 0; ax < 2; ++ax) {
						const int64_t cx = baseA[0] + ax, cy = baseA[1] + ay;
						if (cx < 0 || cy < 0 || cx >= int64_t(cellsPerAxis) || cy >= int64_t(cellsPerAxis)) continue;
						const GlintCandidate g = GlintCandidateAt(level, cellS, { uint32_t(cx), uint32_t(cy) });
						const double mx = (double(cx) + g.angular[0]) * cellWidth - 1.0;
						const double my = (double(cy) + g.angular[1]) * cellWidth - 1.0;
						if (mx * mx + my * my > 1.0) continue;
						const double dx = (p.fraction[0] - (double(rx) + g.spatial[0])) * spatialScale;
						const double dy = (p.fraction[1] - (double(ry) + g.spatial[1])) * spatialScale;
						const double qx = q[0] - mx, qy = q[1] - my;
						const double ga = angularNorm * std::exp(-(qx * qx + qy * qy) * inverseTwoSigma2);
						sum += GlintRoulette(g.roulette, w) * gs(dx, dy) * ga;
					}
				}
			}
		}
		// 1 / K: one candidate per l-cell and angular cell, 4^l0 / 4 per unit l0-cell area and unit q area at every level.
		terms.explicitSum = sum * 4.0 * std::ldexp(1.0, -2 * int(c.level));
		const std::array<double, 2> lo = { (std::max)(-1.0, double(baseA[0]) * cellWidth - 1.0), (std::max)(-1.0, double(baseA[1]) * cellWidth - 1.0) };
		const std::array<double, 2> hi = { (std::min)(1.0, double(baseA[0] + 2) * cellWidth - 1.0), (std::min)(1.0, double(baseA[1] + 2) * cellWidth - 1.0) };
		terms.compensation = (std::max)(0.0, whole - GlintGaussianRectangle(q, sigmaA, lo, hi));
		return terms;
	}

	double GlintLevelBruteForce(const GlintContext& c, uint32_t level, std::array<double, 2> q, double sigmaA, int spatialRadius) {
		const uint32_t shift = level - c.level;
		const LevelPoint p = AtLevel(c, shift);
		const SpatialGaussian gs = MakeSpatialGaussian(c.sigma);
		const uint32_t cellsPerAxis = 1u << level;
		const double cellWidth = 2.0 / double(cellsPerAxis);
		const double spatialScale = double(1u << shift);
		const double angularNorm = 1.0 / (2.0 * kPi * sigmaA * sigmaA);
		double sum = 0.0;
		for (int ry = -spatialRadius; ry <= spatialRadius; ++ry) {
			for (int rx = -spatialRadius; rx <= spatialRadius; ++rx) {
				const std::array<uint32_t, 2> cellS = { Wrap(int64_t(p.cell[0]) + rx, p.period), Wrap(int64_t(p.cell[1]) + ry, p.period) };
				for (uint32_t cy = 0; cy < cellsPerAxis; ++cy) {
					for (uint32_t cx = 0; cx < cellsPerAxis; ++cx) {
						const GlintCandidate g = GlintCandidateAt(level, cellS, { cx, cy });
						const double mx = (double(cx) + g.angular[0]) * cellWidth - 1.0;
						const double my = (double(cy) + g.angular[1]) * cellWidth - 1.0;
						if (mx * mx + my * my > 1.0) continue;
						const double dx = (p.fraction[0] - (double(rx) + g.spatial[0])) * spatialScale;
						const double dy = (p.fraction[1] - (double(ry) + g.spatial[1])) * spatialScale;
						const double qx = q[0] - mx, qy = q[1] - my;
						sum += gs(dx, dy) * angularNorm * std::exp(-0.5 * (qx * qx + qy * qy) / (sigmaA * sigmaA));
					}
				}
			}
		}
		return sum * 4.0 * std::ldexp(1.0, -2 * int(c.level));
	}

	double GlintModulation(const GlintContext& c, double alpha, Vec3 h) {
		if (h.z <= 0.0) return 0.0;
		const std::array<double, 2> q = GlintToDisk(h, alpha);
		const double sigmaA = GlintAngularSigma(GlintDiskComplement(h, alpha), alpha, c.microRoughness);
		// The facet kernel's mass over the angular square: a facet broader than the base lobe reaches past it, and dividing
		// by that mass keeps the surface mean at 1 (without it a microroughness of 0.6 alpha left the mean 4% low).
		const double whole = GlintGaussianRectangle(q, sigmaA, { -1.0, -1.0 }, { 1.0, 1.0 });
		if (whole <= 0.0) return 0.0;
		double s = 0.0;
		const double w0 = 1.0 - c.blend;
		if (w0 > 0.0) {
			const GlintLevelTerms t = GlintLevel(c, c.level, w0, q, sigmaA);
			s += t.explicitSum + w0 * t.compensation;
		}
		if (c.blend > 0.0) {
			const GlintLevelTerms t = GlintLevel(c, c.level + 1u, c.blend, q, sigmaA);
			s += t.explicitSum + c.blend * t.compensation;
		}
		return s / whole;
	}

	std::array<uint32_t, 4> EncodeGlint(const GlintContext& c) {
		std::array<uint32_t, 4> bits{};
		for (int a = 0; a < 2; ++a) {
			uint32_t cell = c.cell[a] % kGlintPeriodCells;
			uint32_t fraction = uint32_t(std::lround(std::clamp(c.fraction[a], 0.0, 1.0) * double(1u << kGlintFractionBits)));
			if (fraction >= (1u << kGlintFractionBits)) {
				fraction = 0;
				cell = (cell + 1u) % kGlintPeriodCells;
			}
			bits[a] = (cell << kGlintFractionBits) | fraction;
		}
		bits[0] |= (std::min)(c.level, 63u) << 26u;
		bits[2] = uint32_t(FloatToHalf(float(c.sigma[0]))) | (uint32_t(FloatToHalf(float(c.sigma[1]))) << 16u);
		bits[3] = uint32_t(FloatToHalf(float(c.sigma[2]))) | (uint32_t(std::lround(std::clamp(c.blend, 0.0, 1.0) * 255.0)) << 16u) |
				  (MicroRoughnessCode(c.microRoughness) << 24u);
		return bits;
	}

	GlintContext DecodeGlint(const std::array<uint32_t, 4>& bits) {
		GlintContext c;
		const uint32_t fractionMask = (1u << kGlintFractionBits) - 1u;
		const uint32_t cellMask = kGlintPeriodCells - 1u;
		for (int a = 0; a < 2; ++a) {
			c.cell[a] = (bits[a] >> kGlintFractionBits) & cellMask;
			c.fraction[a] = double(bits[a] & fractionMask) / double(1u << kGlintFractionBits);
		}
		c.level = bits[0] >> 26u;
		c.sigma = { HalfToFloat(uint16_t(bits[2] & 0xffffu)), HalfToFloat(uint16_t(bits[2] >> 16u)), HalfToFloat(uint16_t(bits[3] & 0xffffu)) };
		c.blend = double((bits[3] >> 16u) & 0xffu) / 255.0;
		c.microRoughness = MicroRoughnessOfCode(bits[3] >> 24u);
		return c;
	}

} // namespace slab
