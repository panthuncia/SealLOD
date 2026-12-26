// Review 2026-12-26, round 4 (pshader): the stochastic lighting module's shadow rays, quadrant sampling, packed words and random numbers,
// as HLSL on WARP against references in double.
#include "pshader_support.h"

#include <array>

using namespace pshader;

namespace {

	const Kernel& StochasticKernel() {
		static const Kernel kernel(PSHADER_STOCHASTIC_SHADER);
		return kernel;
	}

	// StochasticLightShadowRayFrom: the directions fill the cone the emitter covers, uniformly in solid angle; the ray ends on the near side
	// of the emitter's sphere, short of it by the bias (0.01 or a thousandth of the way) and never past it; no ray from inside the emitter.
	// Found: asin's absolute error made the cone of a light 0.002 radians wide 1 to 6% too large in solid angle.
	// Mutations caught: the far intersection, a cone from atan in place of asin (rays past the limb), a bias added.
	void ShadowRay(Report& report) {
		Rng rng(report.seed);
		std::vector<Case> cases;
		struct Setup {
			V3 position, origin;
			double radius;
		};
		std::vector<Setup> setups = { { { 0, 0, 5 }, { 0, 0, 0 }, 1.0 }, { { 0, 0, -5 }, { 0, 0, 0 }, 0.0 }, { { 0, 0, 1.001 }, { 0, 0, 0 }, 1.0 } };
		for (int i = 0; i < 30; ++i) {
			const double radius = rng.Log(0.01, 3.0);
			const V3 origin = rng.Direction() * rng.Range(0, 100);
			setups.push_back({ origin + rng.Direction() * (radius * rng.Log(1.1, 1000.0) + 0.05), origin, radius });
		}
		const uint32_t samples = 4096 * report.scale;
		const auto point = [&](const Setup& s) {
			Case c;
			c.op[0] = 1;
			Set(c.a, s.position, s.radius);
			Set(c.c, s.origin);
			Set(c.d, rng.Unit(), rng.Unit());
			cases.push_back(c);
		};
		for (const Setup& s : setups) {
			for (uint32_t i = 0; i < samples; ++i) {
				point(s);
			}
		}
		const size_t inside = cases.size();
		point({ { 1, 2, 3 }, { 1, 2, 3 }, 0.0 });
		point({ { 1, 2, 3 }, { 1, 2, 3.5 }, 1.0 });
		point({ { 0, 0, 0 }, { 0, 0, 1 }, 1.0 });
		const std::vector<Result> results = StochasticKernel().Run(cases);
		for (size_t s = 0; s < setups.size(); ++s) {
			const Case& c = cases[s * samples];
			const V3 to = V3{ c.a[0], c.a[1], c.a[2] } - V3{ c.c[0], c.c[1], c.c[2] };
			const double radius = std::max(double(c.a[3]), 0.01), distance = Length(to); // STOCHASTIC_MIN_SOURCE_RADIUS
			const V3 axis = Normalize(to);
			V3 t, b;
			Frame(axis, t, b);
			// Positions are floats up to 100 from the origin; the shader's differences carry that rounding.
			const double rounding = 2e-5, whole = 1.0 - std::sqrt(std::max(0.0, 1.0 - radius * radius / (distance * distance)));
			std::vector<double> counts(64, 0.0);
			bool ok = true;
			for (uint32_t i = 0; i < samples; ++i) {
				const Result& r = results[s * samples + i];
				if (!report.Finite("shadow-ray-finite", r, 5, s * samples + i)) {
					ok = false;
					continue;
				}
				const V3 d = Vec(r);
				const double chord = Length(d - axis), share = 0.5 * chord * chord / whole, end = r.F(3);
				counts[Bin(share, 8) * 8 + Bin(Turn(Dot(d, b), Dot(d, t)), 8)] += 1.0;
				// Where the ray meets the sphere, or passes the limb at its closest.
				const double along = Dot(d, to), under = along * along - (distance * distance - radius * radius);
				const double hit = along - std::sqrt(std::max(under, 0.0));
				const double bias = std::max(0.01, hit * 1e-3), limb = 2e-3 * hit + std::sqrt(2.0 * distance * rounding);
				const bool holds = share < 1.01 && r.F(4) >= 0.0f && end <= std::max(hit - bias * 0.25, 0.0) + (under < 0.1 * radius * radius ? limb : 0.0) &&
					end >= hit - bias - limb && (r.U(5) == 1) == (end > 0.0);
				if (s == 0) {
					report.Control(holds, "a ray to a unit sphere 5 away: hit at %g, ends at %g", hit, end);
				} else if (!holds) {
					report.Bug("shadow-ray", "sphere of %g at distance %g: hit at %g, the ray ends at %g (share of the cone %g, casts %u)", radius, distance,
						hit, end, share,
						r.U(5));
				}
			}
			double statistic, limit;
			const bool uniform = !ok || UniformOk(counts, statistic, limit);
			if (s == 0) {
				report.Control(ok && uniform, "rays to a unit sphere 5 away fill its cone");
				report.ControlOk();
			} else if (!uniform) {
				report.Bug("shadow-ray-uniform", "sphere of %g at distance %g: chi^2 %g, expected below %g", radius, distance, statistic, limit);
			}
		}
		for (size_t i = inside; i < cases.size(); ++i) {
			if (report.Finite("shadow-ray-finite", results[i], 5, i) && results[i].U(5) != 0) {
				report.Bug("shadow-ray-inside", "case %zu: a ray is cast from inside the emitter", i - inside);
			}
		}
	}

	// StochasticSampleQuadrant returns 1 / (4 p) for the quadrant's probability p: the mean of its weight over any part of the unit square is
	// that part's area, for every mask. The point stays in the quadrant named, and in [0, 1)^2.
	// Mutations caught: the weight's 4 left out, the remapped number not rescaled by the quadrant's own share.
	void Quadrant(Report& report) {
		Rng rng(report.seed);
		constexpr uint32_t kSide = 128;
		std::vector<Case> cases;
		for (uint32_t mask = 0; mask < 16; ++mask) {
			for (uint32_t i = 0; i < kSide * kSide; ++i) { // Stratified.
				Case c;
				c.op[0] = 2;
				c.op[1] = mask;
				Set(c.a, i == 0 ? 0.0 : (i % kSide + rng.Unit()) / kSide, i == 0 ? 0.0 : (i / kSide + rng.Unit()) / kSide);
				c.a[0] = std::min(c.a[0], 1.0f - 1.0f / 16777216.0f);
				c.a[1] = std::min(c.a[1], 1.0f - 1.0f / 16777216.0f);
				cases.push_back(c);
			}
		}
		const std::vector<Result> results = StochasticKernel().Run(cases);
		for (const uint32_t mask : { 15u, 0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u }) {
			std::vector<double> area(64, 0.0);
			for (uint32_t i = 0; i < kSide * kSide; ++i) {
				const Result& r = results[size_t(mask) * kSide * kSide + i];
				if (!report.Finite("quadrant-finite", r, 3, i)) {
					continue;
				}
				if (!(r.F(0) >= 0.0f && r.F(0) < 1.0f && r.F(1) >= 0.0f && r.F(1) < 1.0f) || r.U(3) != r.U(4)) {
					report.Bug("quadrant-point", "mask %u: (%.9g, %.9g) is said to be in quadrant %u and lies in %u", mask, r.F(0), r.F(1), r.U(3), r.U(4));
				}
				area[Bin(r.F(1), 8) * 8 + Bin(r.F(0), 8)] += double(r.F(2)) / (kSide * kSide);
			}
			for (size_t i = 0; i < 64; ++i) {
				// The least a cell gets is about three columns of 32 jittered samples: a deviation of 0.03.
				const bool ok = std::abs(area[i] * 64.0 - 1.0) < 0.2;
				if (mask == 15) {
					report.Control(ok, "all quadrants alike: a cell weighs %g of its area", area[i] * 64.0);
				} else if (!ok) {
					report.Bug("quadrant-weight", "mask %u: cell (%zu, %zu) weighs %g of its area", mask, i % 8, i / 8, area[i] * 64.0);
				}
			}
			if (mask == 15) {
				report.ControlOk();
			}
		}
	}

	// The packed words: entries, ray pixels, the bound ("rounded up", steps of 1/512 in log2) and RGB9E5, whose mean over uniform rounding is
	// the colour itself. Mutations caught: a bound rounded to nearest (rays skipped), a pixel's y one bit short, an exponent taken from red
	// alone, rounding applied after the clamp to 511 (a colour at the top of an exponent darkens).
	void Words(Report& report) {
		Rng rng(report.seed);
		std::vector<Case> cases;
		StochasticKernel().Echo(report);
		constexpr uint32_t kPacks = 5000;
		for (uint32_t i = 0; i < kPacks; ++i) {
			Case c;
			c.op[0] = 3;
			c.op[1] = i < 10 ? 0xFFFF : rng.Below(0x10000);
			c.op[2] = i < 10 ? 0x3FFF : rng.Below(0x4000);
			c.op[3] = rng.Below(16);
			cases.push_back(c);
		}
		constexpr uint32_t kBounds = 5000;
		for (uint32_t i = 0; i < kBounds; ++i) {
			Case c;
			c.op[0] = 4;
			Set(c.a, i == 0 ? 1.0 : i == 1 ? 0.0 : i == 2 ? -1.0 : i % 2 ? rng.Log(1e-6, 4e9) : std::exp2(double(rng.Below(16384)) / 512.0) - 1.0);
			cases.push_back(c);
		}
		struct Colour {
			V3 rgb;
		};
		std::vector<Colour> colours = { { { 1, 0.5, 0.25 } }, { { 0, 0, 0 } }, { { 1e6, 0, 0 } }, { { 1e9, 1e9, 1e9 } }, { { 511, 511, 511 } }, { { 511.5, 1,
			1 } },
			{ { 1e-12, 1e-12, 0 } } };
		for (int i = 0; i < 300; ++i) {
			colours.push_back({ { rng.Log(1e-4, 1e6), rng.Log(1e-4, 1e6), rng.Below(5) ? rng.Log(1e-4, 1e6) : 0.0 } });
		}
		constexpr uint32_t kRounds = 256;
		for (const Colour& colour : colours) {
			for (uint32_t i = 0; i < kRounds; ++i) {
				Case c;
				c.op[0] = 5;
				Set(c.a, colour.rgb, (i + 0.5) / kRounds);
				cases.push_back(c);
			}
		}
		const std::vector<Result> results = StochasticKernel().Run(cases);
		report.Control(std::abs(results[kPacks].F(0) - 1.0) < 1e-3, "a bound of 1 comes back as %g", results[kPacks].F(0));
		report.ControlOk();
		for (size_t i = 0; i < kPacks; ++i) {
			const Case& c = cases[i];
			const Result& r = results[i];
			const uint32_t want = c.op[1] | (c.op[2] & 0xFF) << 20 | c.op[3] << 28;
			if (r.U(0) != want || r.U(1) != c.op[1] || r.U(2) != c.op[1] || r.U(3) != c.op[2] || r.U(4) != (c.op[3] & 3)) {
				report.Bug("ray-words", "entry %u/%u/%u became %#x, pixel (%u, %u) slot %u came back (%u, %u) slot %u", c.op[1], c.op[2] & 0xFF, c.op[3],
					r.U(0), c.op[1],
					c.op[2], c.op[3] & 3, r.U(2), r.U(3), r.U(4));
			}
		}
		for (size_t i = kPacks; i < kPacks + kBounds; ++i) {
			const double bound = std::max(cases[i].a[0], 0.0f), got = results[i].F(0);
			// The code stops at 16383, 2^32 less a 512th. log2 and exp2 are good to a few units in the last place of the exponent.
			const double top = std::exp2(16383.0 / 512.0) - 1.0, rounding = 2e-5 * (1.0 + bound);
			if (!std::isfinite(got) || got < std::min(bound, top) - rounding || got > (1.0 + bound) * std::exp2(1.0 / 512.0) - 1.0 + rounding ||
				results[i].U(1) != 0) {
				report.Bug("sample-bound", "bound %g came back as %g (at least the bound, at most a 512th of an octave above), stray bits %#x", bound, got,
					results[i].U(1));
			}
		}
		for (size_t s = 0; s < colours.size(); ++s) {
			const size_t first = kPacks + kBounds + s * kRounds;
			double mean[3] = {};
			const double top = 511.0 * 2048.0; // The largest mantissa at the largest exponent, 31 - 20.
			double want[3], brightest = 0.0;
			for (size_t c = 0; c < 3; ++c) {
				want[c] = std::min(double(cases[first].a[c]), top);
				brightest = std::max(brightest, want[c]);
			}
			const double step = std::max(brightest / 255.0, std::exp2(-20.0));
			for (uint32_t i = 0; i < kRounds; ++i) {
				const Result& r = results[first + i];
				if (!report.Finite("rgb9e5-finite", r, 3, first + i)) {
					continue;
				}
				for (int c = 0; c < 3; ++c) {
					mean[c] += r.F(c) / kRounds;
					if (std::abs(r.F(c) - want[c]) > step * 1.001) {
						report.Bug("rgb9e5-step", "(%g, %g, %g) channel %d: %g is more than a step (%g) off", want[0], want[1], want[2], c, r.F(c), step);
					}
				}
			}
			for (int c = 0; c < 3; ++c) {
				if (std::abs(mean[c] - want[c]) > step / kRounds * 1.5 + brightest * 1e-6) {
					report.Bug("rgb9e5-mean", "(%g, %g, %g) channel %d: the mean over the rounding is %g", want[0], want[1], want[2], c, mean[c]);
				}
			}
		}
	}

	// StochasticRng: in [0, 1), uniform in pairs over dimensions, neighbouring pixels, frames and streams. The temporal sequence is a
	// golden-ratio rotation: a pixel's any 64 frames in a row leave no gap wider than 3 / 64.
	// Mutations caught: the hash of pixel.x + pixel.y (diagonals repeat), a stream added past the frame's multiple.
	void Random(Report& report) {
		constexpr uint32_t kSize = 128;
		std::vector<Case> cases;
		const uint32_t frame = uint32_t(report.seed) * 977u;
		for (uint32_t f = 0; f < 2; ++f) {
			for (uint32_t stream = 0; stream < 2; ++stream) {
				for (uint32_t i = 0; i < kSize * kSize; ++i) {
					Case c;
					c.op[0] = 6;
					c.op[1] = i % kSize;
					c.op[2] = i / kSize;
					c.op[3] = frame + f;
					Set(c.a, stream);
					cases.push_back(c);
				}
			}
		}
		const size_t sequences = cases.size();
		constexpr uint32_t kPixels = 64, kFrames = 64;
		for (uint32_t p = 0; p < kPixels; ++p) {
			for (uint32_t f = 0; f < kFrames; ++f) {
				Case c;
				c.op[0] = 6;
				c.op[1] = p * 31;
				c.op[2] = p * 7;
				c.op[3] = 0xFFFFFFE0u + f; // Across the frame counter's wrap.
				cases.push_back(c);
			}
		}
		StochasticKernel().Echo(report);
		report.ControlOk();
		const std::vector<Result> results = StochasticKernel().Run(cases);
		for (size_t i = 0; i < results.size(); ++i) {
			for (int k = 0; k < 4; ++k) {
				if (!(results[i].F(k) >= 0.0f && results[i].F(k) < 1.0f)) {
					report.Bug("random-range", "case %zu dimension %d: %g is not in [0, 1)", i, k, results[i].F(k));
				}
			}
		}
		const auto pairs = [&](const char* name, size_t offset, int k0, int k1) {
			std::vector<double> counts(256, 0.0);
			for (size_t i = 0; i + offset < sequences; ++i) {
				counts[Bin(results[i].F(k0), 16) * 16 + Bin(results[i + offset].F(k1), 16)] += 1.0;
			}
			double statistic, limit;
			if (!UniformOk(counts, statistic, limit)) {
				report.Bug("random-pairs", "%s: chi^2 %g, expected below %g", name, statistic, limit);
			}
		};
		pairs("dimensions 0 and 1", 0, 0, 1);
		pairs("dimensions 1 and 2", 0, 1, 2);
		pairs("the pixel to the right", 1, 0, 0);
		pairs("the pixel below", kSize, 0, 0);
		pairs("the pixel below to the left", kSize - 1, 0, 0);
		pairs("the next stream", kSize * kSize, 0, 0);
		pairs("the next frame", 2 * kSize * kSize, 0, 0);
		pairs("the sequence of the pixel to the right", 1, 3, 3);
		for (uint32_t p = 0; p < kPixels; ++p) {
			std::vector<double> values;
			for (uint32_t f = 0; f < kFrames; ++f) {
				values.push_back(results[sequences + p * kFrames + f].F(3));
			}
			std::sort(values.begin(), values.end());
			double gap = values.front() + 1.0 - values.back();
			for (size_t i = 1; i < values.size(); ++i) {
				gap = std::max(gap, values[i] - values[i - 1]);
			}
			if (gap > 3.0 / kFrames) {
				report.Bug("sequence-gap", "pixel %u: %u frames leave a gap of %g", p, kFrames, gap);
			}
		}
	}

} // namespace

int main(int argc, char** argv) {
	return Main(argc, argv, { { "shadow-ray", ShadowRay }, { "quadrant", Quadrant }, { "words", Words }, { "random", Random } });
}
