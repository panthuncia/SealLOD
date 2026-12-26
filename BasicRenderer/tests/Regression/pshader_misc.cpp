// Review 2026-12-26, round 4 (pshader): the lens's pupil and wavelength samplers, the subsurface samplers and profiles, the hair fibre in
// HLSL against the same text in C++, and the tone curves, on WARP against references in double.
#include "pshader_support.h"

#include "ORGHair/HairBsdfShared.h"

#include <array>

using namespace pshader;

namespace {

	const wchar_t* const kLens = L"PSHADER_PART=0";
	const wchar_t* const kSubsurface = L"PSHADER_PART=1";
	const wchar_t* const kHair = L"PSHADER_PART=2";
	const wchar_t* const kTone = L"PSHADER_PART=3";

	Kernel MiscKernel(const wchar_t* part) { return Kernel(PSHADER_MISC_SHADER, { std::wstring(part) }); }

	// LensSamplePupilRegion: "a point uniform over the intersection of up to 4 discs centred on the x axis ... area is the region's (the pdf
	// is 1 / area); it is 0 when the region is empty". The reference integrates the smallest half chord over x.
	// Mutations caught: an interval bounded by the wrong disc, the area of one disc for the region, a break point left unsorted.
	void Pupil(Report& report) {
		Rng rng(report.seed);
		struct Region {
			uint32_t count;
			std::array<double, 4> centre, radius;
			double lo, hi, area;
		};
		std::vector<Region> regions;
		const auto add = [&](uint32_t count, std::array<double, 4> centre, std::array<double, 4> radius) {
			Region g{ count, centre, radius, -1e30, 1e30, 0.0 };
			for (uint32_t i = 0; i < count; ++i) {
				g.centre[i] = float(centre[i]);
				g.radius[i] = float(radius[i]);
				g.lo = std::max(g.lo, g.centre[i] - g.radius[i]);
				g.hi = std::min(g.hi, g.centre[i] + g.radius[i]);
			}
			regions.push_back(g);
		};
		add(1, { 0, 0, 0, 0 }, { 1, 1, 1, 1 });
		add(4, { 2, 2, 2, 2 }, { 5, 5, 5, 5 });        // Four equal discs.
		add(4, { 0, 0.1, -0.1, 0 }, { 9, 5, 7, 6 });   // One inside the others.
		add(2, { -4, 4, 0, 0 }, { 5, 5, 0, 0 });       // A lens shape.
		add(2, { -4.9, 4.9, 0, 0 }, { 5, 5, 0, 0 });   // A thin one, 0.2 across.
		add(2, { -6, 6, 0, 0 }, { 5, 5, 0, 0 });       // Apart.
		add(0, { 0, 0, 0, 0 }, { 1, 1, 1, 1 });
		for (int i = 0; i < 40; ++i) {
			const uint32_t count = 1 + rng.Below(4);
			std::array<double, 4> centre, radius;
			for (size_t k = 0; k < 4; ++k) {
				centre[k] = rng.Range(-6, 6);
				radius[k] = rng.Range(6.5, 15);
			}
			add(count, centre, radius);
		}
		const uint32_t samples = 4096 * report.scale;
		std::vector<Case> cases;
		for (const Region& g : regions) {
			for (uint32_t i = 0; i < samples; ++i) {
				Case c;
				c.op[0] = 1;
				c.op[1] = g.count;
				Set(c.a, g.centre[0], g.centre[1], g.centre[2], g.centre[3]);
				Set(c.b, g.radius[0], g.radius[1], g.radius[2], g.radius[3]);
				const float top = 1.0f - 1.0f / 16777216.0f;
				Set(c.c, i == 0 ? 0.0f : i == 1 ? top : rng.Unit(), i == 0 ? 0.0f : i == 1 ? top : rng.Unit());
				cases.push_back(c);
			}
		}
		const Kernel kernel = MiscKernel(kLens);
		kernel.Echo(report);
		const std::vector<Result> results = kernel.Run(cases);
		for (size_t s = 0; s < regions.size(); ++s) {
			const Region& g = regions[s];
			const bool empty = g.count == 0 || g.lo >= g.hi;
			const auto chord = [&](double x) {
				double h2 = 1e30;
				for (uint32_t i = 0; i < g.count; ++i) {
					h2 = std::min(h2, g.radius[i] * g.radius[i] - (x - g.centre[i]) * (x - g.centre[i]));
				}
				return std::sqrt(std::max(h2, 0.0));
			};
			constexpr int kColumns = 16, kSteps = 2000;
			std::vector<double> columns(kColumns, 0.0);
			double area = 0.0;
			for (int i = 0; i < kColumns * kSteps && !empty; ++i) {
				const double part = 2.0 * chord(g.lo + (g.hi - g.lo) * (i + 0.5) / (kColumns * kSteps)) * (g.hi - g.lo) / (kColumns * kSteps);
				columns[size_t(i / kSteps)] += part;
				area += part;
			}
			std::vector<double> counts(kColumns * 4, 0.0), expected(kColumns * 4, 0.0);
			const double got = results[s * samples].F(2), slack = 0.01 * area + 2e-5 * g.radius[0] * g.radius[0];
			if (s == 0) {
				report.Control(std::abs(got - kPi) < 1e-4, "the unit disc's area is pi, got %g", got);
				report.ControlOk();
			}
			if (empty ? got != 0.0 : !(std::abs(got - area) <= slack)) {
				report.Bug("pupil-area", "region %zu (%u discs): expected area %g, got %g", s, g.count, area, got);
			}
			if (empty) {
				continue;
			}
			bool ok = true;
			for (uint32_t i = 0; i < samples; ++i) {
				const Result& r = results[s * samples + i];
				if (!report.Finite("pupil-finite", r, 3, i)) {
					ok = false;
					continue;
				}
				const double x = r.F(0), y = r.F(1);
				for (uint32_t k = 0; k < g.count; ++k) {
					if (std::hypot(x - g.centre[k], y) > g.radius[k] * 1.0001) {
						report.Bug("pupil-inside", "region %zu: (%g, %g) is outside disc %u", s, x, y, k);
						ok = false;
					}
				}
				counts[Bin((x - g.lo) / (g.hi - g.lo), kColumns) * 4 + Bin(0.5 + 0.5 * y / std::max(chord(x), 1e-12), 4)] += 1.0;
			}
			for (size_t i = 0; i < expected.size(); ++i) {
				expected[i] = columns[i / 4] / area / 4.0 * samples;
			}
			double statistic, limit;
			if (ok && !ChiSquareOk(counts, expected, statistic, limit)) {
				report.Bug("pupil-uniform", "region %zu (%u discs, x %g to %g): chi^2 %g, expected below %g", s, g.count, g.lo, g.hi, statistic, limit);
			}
		}
	}

	// LensSampleWavelength: the weights average to (1, 1, 1), so a white ray stays white. Mutation caught: a fit's constant or the
	// normalization of one channel changed.
	void Wavelength(Report& report) {
		constexpr int kCount = 8192;
		std::vector<Case> cases(kCount);
		for (int i = 0; i < kCount; ++i) {
			cases[size_t(i)].op[0] = 2;
			Set(cases[size_t(i)].a, (i + 0.5) / kCount);
		}
		const Kernel kernel = MiscKernel(kLens);
		kernel.Echo(report);
		const std::vector<Result> results = kernel.Run(cases);
		double mean[3] = {};
		report.Control(std::abs(results[kCount / 2].F(0) - 580.0) < 0.1, "the middle of 380..780 nm is 580, got %g", results[kCount / 2].F(0));
		report.ControlOk();
		for (size_t i = 0; i < results.size(); ++i) {
			report.Finite("wavelength-finite", results[i], 7, i);
			for (int c = 0; c < 3; ++c) {
				mean[c] += results[i].F(4 + c) / kCount;
			}
		}
		for (int c = 0; c < 3; ++c) {
			if (!(std::abs(mean[c] - 1.0) < 0.005)) {
				report.Bug("wavelength-weight", "channel %d: the weights average %g, expected 1", c, mean[c]);
			}
		}
	}

	// slabSubsurfaceHybrid.hlsli's samplers follow the densities it states: Burley's radial profile (its CDF is
	// 1 - e^(-r/d) / 4 - 3 e^(-r/3d) / 4), Henyey-Greenstein, and exponential flights. Each sample goes through its CDF, which must come out
	// uniform. Mutations caught: the two exponentials' shares exchanged, g's sign, a mean free path in place of its inverse.
	void SubsurfaceSampling(Report& report) {
		Rng rng(report.seed);
		const uint32_t samples = 16384 * report.scale;
		struct Run {
			int kind;
			double parameter;
			V3 axis;
		};
		std::vector<Run> runs;
		for (const double d : { 1.0, 1e-5, 0.003, 50.0 }) {
			runs.push_back({ 1, d, {} });
		}
		for (const double g : { 0.0, 5e-4, 2e-3, 0.3, -0.3, 0.95, -0.95 }) {
			runs.push_back({ 3, g, { 0, 0, 1 } });
			runs.push_back({ 3, g, { 0, 0, -1 } });
			runs.push_back({ 3, g, rng.Direction() });
		}
		for (const double sigma : { 1.0, 1e4, 1e-3 }) {
			runs.push_back({ 4, sigma, {} });
		}
		std::vector<Case> cases;
		for (const Run& run : runs) {
			for (uint32_t i = 0; i < samples; ++i) {
				Case c;
				c.op[0] = uint32_t(run.kind);
				const float u0 = rng.Unit(), u1 = i == 0 ? 1.0f - 1.0f / 16777216.0f : rng.Unit();
				if (run.kind == 1) {
					Set(c.a, run.parameter, u0, u1);
				} else if (run.kind == 3) {
					Set(c.a, run.axis, run.parameter);
					Set(c.b, u0, u1);
				} else { // The second channel alone.
					Set(c.a, 0.0, 0.7, 0.0);
					Set(c.b, 123.0, run.parameter, 456.0);
					Set(c.c, u0, u1);
				}
				cases.push_back(c);
			}
		}
		const size_t black = cases.size();
		{
			Case c;
			c.op[0] = 4; // No weight in any channel, no medium.
			cases.push_back(c);
		}
		const Kernel kernel = MiscKernel(kSubsurface);
		kernel.Echo(report);
		const std::vector<Result> results = kernel.Run(cases);
		for (size_t s = 0; s < runs.size(); ++s) {
			const Run& run = runs[s];
			const double p = run.kind == 1 ? double(float(run.parameter)) : run.parameter;
			V3 t{}, b{};
			if (run.kind == 3) {
				Frame(Normalize(run.axis), t, b);
			}
			std::vector<double> counts(run.kind == 3 ? 128 : 32, 0.0);
			bool finite = true;
			for (uint32_t i = 0; i < samples; ++i) {
				const Result& r = results[s * samples + i];
				if (!report.Finite("subsurface-finite", r, 4, s * samples + i)) {
					finite = false;
					continue;
				}
				if (run.kind == 1) {
					counts[Bin(1.0 - 0.25 * std::exp(-r.F(0) / p) - 0.75 * std::exp(-r.F(0) / (3.0 * p)), 32)] += 1.0;
				} else if (run.kind == 4) {
					counts[Bin(1.0 - std::exp(-r.F(3) * p), 32)] += 1.0;
				} else {
					const V3 d = Vec(r);
					const double mu = std::clamp(Dot(d, run.axis), -1.0, 1.0);
					const double cdf = std::abs(p) < 1e-3
						? 0.5 + 0.5 * mu
						: (1.0 - p * p) / (2.0 * p) * (1.0 / std::sqrt(1.0 + p * p - 2.0 * p * mu) - 1.0 / (1.0 + p));
					counts[Bin(cdf, 32) * 4 + Bin(Turn(Dot(d, b), Dot(d, t)), 4)] += 1.0;
				}
			}
			double statistic, limit;
			const bool ok = finite && UniformOk(counts, statistic, limit);
			if (s == 0) {
				report.Control(ok, "radii at d = 1 follow the profile");
				report.ControlOk();
			} else if (finite && !ok) {
				report.Bug(run.kind == 1 ? "burley-radius" : run.kind == 3 ? "henyey-greenstein" : "flight",
					"parameter %g, axis (%g, %g, %g): chi^2 %g, expected below %g",
					run.parameter, run.axis.x, run.axis.y, run.axis.z, statistic, limit);
			}
		}
		if (report.Finite("subsurface-black", results[black], 4, black) &&
			std::abs(results[black].F(0) + results[black].F(1) + results[black].F(2) - 1.0) > 1e-5) {
			report.Bug("subsurface-black", "the channel probabilities of black sum to %g", results[black].F(0) + results[black].F(1) + results[black].F(2));
		}
	}

	// The profile's integral over a plane at a depth t below the entry is the transmittance screenSpaceSubsurface.hlsli uses for a slab of
	// thickness t, 1 at t = 0. The fitted profile's energy stays in [0, 1] and its distance positive and finite for every medium.
	// Mutations caught: the factor 3 off one of the two exponentials, 4 pi for 8 pi, a division by an empty medium.
	void SubsurfaceProfile(Report& report) {
		Rng rng(report.seed);
		constexpr int kSteps = 4000;
		std::vector<Case> cases;
		struct Slab {
			double thickness, d;
		};
		std::vector<Slab> slabs;
		for (const double d : { 1.0, 1e-3, 10.0 }) {
			for (const double t : { 0.0, 0.1, 1.0, 5.0 }) {
				slabs.push_back({ t * d, d });
				Case c;
				c.op[0] = 2;
				Set(c.b, d, 2.0 * d, 0.5 * d);
				Set(c.a, t * d);
				cases.push_back(c); // The transmittance.
				for (int i = 0; i < kSteps; ++i) {
					Set(c.a, t * d + 120.0 * d * std::pow((i + 0.5) / kSteps, 2.0));
					cases.push_back(c);
				}
			}
		}
		const size_t media = cases.size();
		for (uint32_t i = 0; i < 20000 * report.scale; ++i) {
			Case c;
			c.op[0] = 5;
			const auto sigma = [&] { return rng.Below(8) == 0 ? 0.0 : rng.Log(1e-3, 1e7); };
			const double s[3] = { sigma(), sigma(), sigma() };
			Set(c.a, s[0], s[1], s[2], i % 5 == 0 ? 0.999 : i % 5 == 1 ? -0.999 : rng.Range(-0.95, 0.95));
			Set(c.b, s[0] + (i % 3 ? sigma() : 0.0), s[1] + (i % 3 ? sigma() : 0.0), s[2] + (i % 3 ? sigma() : 0.0));
			cases.push_back(c);
		}
		const Kernel kernel = MiscKernel(kSubsurface);
		kernel.Echo(report);
		const std::vector<Result> results = kernel.Run(cases);
		for (size_t s = 0; s < slabs.size(); ++s) {
			const size_t first = s * (kSteps + 1);
			for (int c = 0; c < 3; ++c) {
				double sum = 0.0;
				for (int i = 0; i < kSteps; ++i) {
					const double x = (i + 0.5) / kSteps, r = cases[first + 1 + size_t(i)].a[0];
					sum += results[first + 1 + size_t(i)].F(c) * 2.0 * kPi * r * 120.0 * slabs[s].d * 2.0 * x / kSteps;
				}
				const double transmittance = results[first].F(4 + c);
				const bool ok = std::abs(sum - transmittance) < 2e-3;
				if (s == 0 && c == 0) {
					report.Control(ok && std::abs(sum - 1.0) < 2e-3, "the profile integrates to 1 over a plane, got %g (transmittance %g)", sum, transmittance);
					report.ControlOk();
				} else if (!ok) {
					report.Bug("subsurface-transmittance", "thickness %g d %g channel %d: the profile integrates to %g, the transmittance is %g",
						slabs[s].thickness, slabs[s].d,
						c, sum, transmittance);
				}
			}
		}
		for (size_t i = media; i < cases.size(); ++i) {
			for (int c = 0; c < 3; ++c) {
				const double d = results[i].F(c), energy = results[i].F(4 + c);
				if (!(std::isfinite(d) && d > 0.0 && energy >= 0.0 && energy <= 1.0)) {
					report.Bug("subsurface-energy", "sigma_s %g sigma_t %g g %g: distance %g energy %g", cases[i].a[c], cases[i].b[c], cases[i].a[3], d,
						energy);
				}
			}
		}
	}

	// HairCoreTests checks HairBsdfShared.h as C++. Here the HLSL compile of the same text gives the same values, and finite ones along the
	// fibre, back to back, and at every end of the material's parameters. Mutation caught: a clamp taken out before an acos or sqrt.
	void Hair(Report& report) {
		using namespace org::hair;
		Rng rng(report.seed);
		const auto unit = [](V3 v) { return pshader::Normalize(V3{ float(v.x), float(v.y), float(v.z) }); };
		std::vector<Case> cases;
		for (uint32_t i = 0; i < 20000 * report.scale; ++i) {
			Case c;
			c.op[0] = 1;
			c.op[1] = i & 3;
			const V3 tangent = unit(i % 9 == 0 ? V3{ 0, 0, 1 } : rng.Direction());
			const V3 view = i % 5 == 1 ? tangent : i % 5 == 2 ? tangent * -1.0 : rng.Direction();
			const V3 light = i % 7 == 1 ? view : i % 7 == 2 ? view * -1.0 : i % 7 == 3 ? tangent : rng.Direction();
			const auto unitParameter = [&] { return i == 0 ? 0.3 : rng.Below(4) == 0 ? double(rng.Below(2)) : double(rng.Unit()); };
			Set(c.a, tangent, unitParameter());
			Set(c.b, view, unitParameter());
			Set(c.c, light, i == 0 ? 0.035 : rng.Range(0.0, 0.2));
			const auto sigma = [&] { return rng.Below(4) == 0 ? 0.0 : rng.Log(1e-3, 100.0); };
			Set(c.d, sigma(), sigma(), sigma(), i == 0 ? 1.55 : rng.Range(1.0, 2.5));
			cases.push_back(c);
		}
		const Kernel kernel = MiscKernel(kHair);
		kernel.Echo(report);
		const std::vector<Result> results = kernel.Run(cases);
		report.ControlOk();
		for (size_t i = 0; i < cases.size(); ++i) {
			const Case& c = cases[i];
			if (!report.Finite("hair-finite", results[i], 7, i)) {
				continue;
			}
			const Float3 tangent{ c.a[0], c.a[1], c.a[2] }, view{ c.b[0], c.b[1], c.b[2] }, light{ c.c[0], c.c[1], c.c[2] };
			HairBsdfMaterial material{};
			material.sigmaA = { c.d[0], c.d[1], c.d[2] };
			material.betaM = c.a[3];
			material.betaN = c.b[3];
			material.alpha = c.c[3];
			material.eta = c.d[3];
			const HairBsdfLobes lobes = HairBsdfForView(HairBsdfMakeLobes(material), tangent, view);
			const Float3 value = HairBsdfEvaluate(lobes, tangent, view, light, HAIR_LOBE_ALL);
			Float3 direction;
			const Float3 environment = HairBsdfEnvironmentSample(lobes, tangent, view, c.op[1], direction);
			const float want[7] = { value.x, value.y, value.z, 0.0f, environment.x, environment.y, environment.z };
			for (int k = 0; k < 7; ++k) {
				// Along the fibre or exactly back to back the azimuth is a quotient of roundings: only finite there.
				const bool degenerate = i % 5 == 1 || i % 5 == 2 || (i % 7 >= 1 && i % 7 <= 3);
				if (k != 3 && !degenerate && std::abs(results[i].F(k) - want[k]) > 0.02 * (std::abs(want[k]) + 0.1)) {
					report.Bug("hair-value", "case %zu component %d: C++ gives %g, HLSL %g", i, k, want[k], results[i].F(k));
				}
			}
		}
	}

	// tonemapping.hlsl's curves for every radiance a half float target holds: finite, not negative, black to black, grey to grey, brighter
	// grey to no darker grey, and at most 1 for the two that say so (Reinhard-Jodie passes 1 for bright saturated colours by design).
	// Mutations caught: the neutral curve's division by a zero peak, an ACES matrix transposed (its greys pick up a tint), an uncut toe.
	void Tone(Report& report) {
		Rng rng(report.seed);
		std::vector<Case> cases;
		const char* const names[] = { "", "Reinhard-Jodie", "Khronos neutral", "ACES", "display gamma" };
		constexpr int kGreys = 2000;
		const auto add = [&](uint32_t curve, V3 colour) {
			Case c;
			c.op[0] = curve;
			Set(c.a, colour);
			cases.push_back(c);
		};
		for (uint32_t curve = 1; curve <= 4; ++curve) {
			add(curve, { 0, 0, 0 });
			for (int i = 1; i < kGreys; ++i) {
				const double grey = 1e-5 * std::pow(65504.0 / 1e-5, double(i) / (kGreys - 1)) * (curve == 4 ? 1.0 / 65504.0 : 1.0);
				add(curve, { grey, grey, grey });
			}
			for (int i = 0; i < kGreys; ++i) {
				const auto channel = [&] { return rng.Below(4) == 0 ? 0.0 : rng.Log(1e-6, 65504.0) * (curve == 4 ? 1.0 / 65504.0 : 1.0); };
				const double r = channel(), g = channel(), b = channel();
				add(curve, { r, g, b });
			}
		}
		const Kernel kernel = MiscKernel(kTone);
		kernel.Echo(report);
		const std::vector<Result> results = kernel.Run(cases);
		report.ControlOk();
		for (size_t i = 0; i < cases.size(); ++i) {
			const uint32_t curve = cases[i].op[0];
			const size_t at = i % (2 * kGreys);
			const V3 in{ cases[i].a[0], cases[i].a[1], cases[i].a[2] };
			if (!report.Finite("tone-finite", results[i], 3, i)) {
				continue;
			}
			const V3 out = Vec(results[i]);
			const double low = std::min({ out.x, out.y, out.z }), high = std::max({ out.x, out.y, out.z });
			if (low < -1e-6 || (curve != 1 && high > 1.0001)) {
				report.Bug("tone-range", "%s: (%g, %g, %g) becomes (%g, %g, %g)", names[curve], in.x, in.y, in.z, out.x, out.y, out.z);
			}
			if (at == 0 && high > 1e-4) {
				report.Bug("tone-black", "%s: black becomes %g", names[curve], high);
			}
			if (at < kGreys && high - low > 5e-3) {
				report.Bug("tone-grey", "%s: grey %g becomes (%g, %g, %g)", names[curve], in.x, out.x, out.y, out.z);
			}
			if (at > 0 && at < kGreys && out.y < Vec(results[i - 1]).y - 1e-5) {
				report.Bug("tone-monotone", "%s: grey %g gives %g, a darker one %g", names[curve], in.x, out.y, Vec(results[i - 1]).y);
			}
			if (curve == 4 && std::abs(out.x - std::pow(in.x, 1.0 / 2.2)) > 1e-4) {
				report.Bug("tone-gamma", "%g: expected %g, got %g", in.x, std::pow(in.x, 1.0 / 2.2), out.x);
			}
		}
	}

} // namespace

int main(int argc, char** argv) {
	return Main(argc, argv, { { "pupil", Pupil }, { "wavelength", Wavelength }, { "subsurface-sampling", SubsurfaceSampling },
		{ "subsurface-profile", SubsurfaceProfile }, { "hair", Hair }, { "tone", Tone } });
}
