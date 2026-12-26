// Review 2026-12-26, round 4 (pshader): light falloff and cones, the froxel grid, the environment's bright part and irradiance, the
// path tracer's random numbers, UV transforms and the subsurface record, as HLSL on WARP against references in double.
#include "pshader_support.h"

#include <array>
#include <limits>

using namespace pshader;

namespace {

	// ENVIRONMENT_BRIGHT_GRID (structs.hlsli), 32 in the renderer. The table is a root buffer here, whose element DXC holds to 2048 bytes; at 32
	// it takes 4272. Everything under test takes the grid from the define.
	constexpr uint32_t kGrid = 16;

	// EnvironmentSH (structs.hlsli).
	struct Environment {
		float coefficients[9][4]{};
		float brightCone[4]{};
		float brightIrradiance[4]{};
		float brightCdf[kGrid * kGrid]{};
	};
	static_assert(sizeof(Environment) == 1200);

	const Kernel& LightKernel() {
		static const Kernel kernel(PSHADER_LIGHT_SHADER, { L"ENVIRONMENT_BRIGHT_GRID=" + std::to_wstring(kGrid) + L"u" });
		return kernel;
	}

	std::vector<Result> Run(const std::vector<Case>& cases, const std::vector<Environment>& environments = std::vector<Environment>(1)) {
		return LightKernel().Run(cases, { slab_gpu_test::Bytes(environments) });
	}
	void Control(Report& report) { LightKernel().Echo(report, { slab_gpu_test::Bytes(std::vector<Environment>(1)) }); }

	// lightModel.hlsli promises: inverse square bounded by the emitter's radius, times the window (1 - (d / range)^4)^2, zero at the range
	// "with no step", and a finite value at any distance.
	// Mutations caught: the window without its square, d in place of d^2, the bound taken off for a light without a radius.
	void Falloff(Report& report) {
		Rng rng(report.seed);
		std::vector<Case> cases;
		auto add = [&](double d2, double range, double radius) {
			Case c;
			c.op[0] = 1;
			Set(c.a, d2, range, radius);
			cases.push_back(c);
		};
		add(4.0, 100.0, 0.0);
		for (const double range : { 0.0, 1e-3, 0.5, 10.0, 1e4 }) {
			for (const double radius : { 0.0, 0.01, 2.0 }) {
				for (const double d2 : { 0.0, 1e-30, 1e-4, range * range, range * range * 1.0001, 1e12 }) {
					add(d2, range, radius);
				}
			}
		}
		for (uint32_t i = 0; i < 20000 * report.scale; ++i) {
			const double range = rng.Log(0.01, 1e4);
			const double d = range * rng.Range(0.0, 1.2);
			add(d * d, range, rng.Below(2) ? 0.0 : rng.Log(1e-3, 10.0));
		}
		const size_t sweep = cases.size();
		constexpr int kSteps = 4000;
		for (int i = 0; i < kSteps; ++i) {
			const double d = 12.0 * i / kSteps;
			add(d * d, 10.0, 0.25);
		}
		const std::vector<Result> results = Run(cases);
		report.Control(std::abs(results[0].F(0) - 0.25) < 1e-5, "a light at 2 m with a 100 m range gives 1/4, got %g", results[0].F(0));
		report.ControlOk();
		for (size_t i = 0; i < cases.size(); ++i) {
			if (!report.Finite("falloff-finite", results[i], 1, i)) {
				continue;
			}
			const double d2 = cases[i].a[0], range = cases[i].a[1], radius = cases[i].a[2], got = results[i].F(0);
			const double inverse = 1.0 / std::max({ d2, radius * radius, 1e-4 });
			const double ratio = d2 / std::max(range * range, 1e-8);
			const double window = std::max(0.0, 1.0 - ratio * ratio);
			const double want = inverse * window * window;
			if (std::abs(got - want) > 3e-5 * inverse) {
				report.Bug("falloff-value", "d^2 %g range %g radius %g: expected %g, got %g", d2, range, radius, want, got);
			}
			if (range > 0.01 && d2 > range * range * 1.00001 && got != 0.0) {
				report.Bug("falloff-range", "d^2 %g past range %g: expected 0, got %g", d2, range, got);
			}
			if (i > sweep && got > results[i - 1].F(0) * 1.00001) {
				report.Bug("falloff-monotone", "step %zu: expected at most %g, got %g", i - sweep, results[i - 1].F(0), got);
			}
		}
	}

	// A spot is dark past the outer cone, full inside the inner one, monotone between, with a hard edge when the two are equal.
	// EvaluateLightAtPoint is finite with the light on the point. Mutations caught: the cones swapped, a smoothstep over equal edges (NaN),
	// a normalize of a zero vector.
	void Spot(Report& report) {
		Rng rng(report.seed);
		std::vector<Case> cases;
		auto add = [&](V3 toLight, V3 direction, double outer, double inner) {
			Case c;
			c.op[0] = 2;
			Set(c.a, toLight);
			Set(c.b, direction);
			Set(c.c, outer, inner);
			cases.push_back(c);
		};
		add({ 0, 0, 1 }, { 0, 0, -1 }, 0.5, 0.8);
		add({ 0, 0, 1 }, { 0, 0, 1 }, 0.5, 0.8);
		for (uint32_t i = 0; i < 20000 * report.scale; ++i) {
			const double outer = rng.Range(-0.9, 0.999);
			const int kind = int(rng.Below(3));
			const double inner = kind == 0 ? outer : kind == 1 ? rng.Range(outer, 1.0) : rng.Range(-0.9, outer);
			const V3 axis = rng.Direction();
			V3 t, b;
			Frame(axis, t, b);
			const double cosine = std::clamp(outer + rng.Range(-0.3, 0.6), -1.0, 1.0);
			const V3 travel = axis * cosine + t * std::sqrt(std::max(0.0, 1.0 - cosine * cosine));
			add(travel * -1.0, axis, outer, inner);
		}
		const size_t spots = cases.size();
		auto light = [&](uint32_t type, V3 at, V3 travel, V3 point, double range, double radius, double outer, double inner) {
			Case c;
			c.op[0] = 14;
			c.op[1] = type;
			Set(c.a, at, 2.0);
			Set(c.b, travel);
			Set(c.c, point);
			Set(c.d, range, radius, outer, inner);
			cases.push_back(c);
		};
		light(0, { 0, 0, 2 }, { 0, 0, -1 }, { 0, 0, 0 }, 1000, 0, 0, 0); // 2 * 1/4 = 0.5
		for (uint32_t type = 0; type < 3; ++type) {
			for (const double range : { 0.0, 1.0, 1e5 }) {
				for (const double away : { 0.0, 1e-20, 1e-3, 1.0, 1e5, 1e9 }) {
					light(type, { 3, 4, 5 + away }, { 0, 0, -1 }, { 3, 4, 5 }, range, 0.0, 0.5, 0.5);
					light(type, { 3, 4 + away, 5 }, { 0, 0, -1 }, { 3, 4, 5 }, range, 0.1, 0.5, 0.9);
				}
			}
		}
		const std::vector<Result> results = Run(cases);
		report.Control(results[0].F(0) == 1.0f && results[1].F(0) == 0.0f, "a spot lights the point it faces and no point behind it");
		report.Control(std::abs(results[spots].F(0) - 0.5) < 1e-4 && results[spots].F(6) > 0.999f, "a point light 2 m above gives half its intensity");
		report.ControlOk();
		for (size_t i = 0; i < spots; ++i) {
			if (!report.Finite("spot-finite", results[i], 1, i)) {
				continue;
			}
			const V3 toLight{ cases[i].a[0], cases[i].a[1], cases[i].a[2] }, axis{ cases[i].b[0], cases[i].b[1], cases[i].b[2] };
			const double cosine = -Dot(toLight, axis), outer = cases[i].c[0], inner = cases[i].c[1], got = results[i].F(0);
			constexpr double kEdge = 1e-5;
			const double t = inner > outer ? std::clamp((cosine - outer) / (inner - outer), 0.0, 1.0) : cosine > outer ? 1.0 : 0.0;
			const double want = t * t * (3.0 - 2.0 * t); // Hermite: smoothstep's definition
			if (std::abs(cosine - outer) < kEdge || (inner > outer && inner - outer < 1e-2)) {
				if (got < 0.0 || got > 1.0) {
					report.Bug("spot-range", "expected a share in [0, 1], got %g", got);
				}
			} else if (std::abs(got - want) > 1e-3) {
				report.Bug("spot-value", "cosine %g outer %g inner %g: expected %g, got %g", cosine, outer, inner, want, got);
			}
		}
		for (size_t i = spots; i < cases.size(); ++i) {
			report.Finite("light-finite", results[i], 3, i);
			for (int k = 4; k < 8; ++k) {
				if (!std::isfinite(results[i].F(k))) {
					report.Bug("light-finite", "case %zu: component %d is %g", i, k, results[i].F(k));
				}
			}
		}
	}

	// LightSampleConeDirection is uniform over the cone's solid angle: 1 - cos theta and the azimuth are both uniform. The basis under it is
	// orthonormal and right handed for every axis, the poles included.
	// Mutations caught: u.x not scaled to the cone, theta uniform in place of its cosine, a basis that breaks at z = -1.
	void Cone(Report& report) {
		Rng rng(report.seed);
		std::vector<V3> axes = { { 0, 0, 1 }, { 0, 0, -1 }, { 1, 0, 0 }, { 0, -1, 0 }, Normalize({ 1e-4, 1e-4, -1 }), Normalize({ 1, 1, -1e-7 }) };
		std::vector<Case> basis;
		for (int i = 0; i < 4000; ++i) {
			const V3 n = i < int(axes.size()) ? axes[size_t(i)] : i < 1000 ? Normalize({ rng.Range(-1e-3, 1e-3), rng.Range(-1e-3, 1e-3),
				-1 }) : rng.Direction();
			Case c;
			c.op[0] = 4;
			Set(c.a, n);
			basis.push_back(c);
		}
		const std::vector<Result> bases = Run(basis);
		report.Control(Length(Vec(bases[0]) - V3{ 1, 0, 0 }) < 1e-6, "the basis about +z starts at +x");
		report.ControlOk();
		for (size_t i = 0; i < bases.size(); ++i) {
			const V3 n{ basis[i].a[0], basis[i].a[1], basis[i].a[2] }, t = Vec(bases[i]), b = Vec(bases[i], 4);
			const double error = std::max({ std::abs(Dot(t, t) - 1), std::abs(Dot(b, b) - 1), std::abs(Dot(t, b)), std::abs(Dot(t, n)), std::abs(Dot(b, n)),
				Length(Cross(t, b) - n) });
			if (!(error < 1e-3)) {
				report.Bug("basis", "n (%g, %g, %g): expected an orthonormal right-handed frame, error %g", n.x, n.y, n.z, error);
			}
		}

		axes.push_back(rng.Direction());
		axes.push_back(rng.Direction());
		const double halves[] = { 0.0047, 0.05, 0.6, kPi / 2, kPi };
		const uint32_t samples = 6400 * report.scale;
		std::vector<Case> cases;
		for (const V3 axis : axes) {
			for (const double half : halves) {
				for (uint32_t i = 0; i < samples; ++i) {
					Case c;
					c.op[0] = 3;
					Set(c.a, axis, half);
					Set(c.b, i == 0 ? 0.0f : rng.Unit(), i == 1 ? 0.0f : rng.Unit());
					cases.push_back(c);
				}
			}
		}
		const std::vector<Result> results = Run(cases);
		size_t at = 0;
		for (const V3 axisIn : axes) {
			const V3 axis{ float(axisIn.x), float(axisIn.y), float(axisIn.z) };
			V3 t, b;
			Frame(Normalize(axis), t, b);
			for (const double half : halves) {
				std::vector<double> counts(64, 0.0);
				const double whole = 2.0 * std::sin(half / 2) * std::sin(half / 2);
				bool ok = true;
				for (uint32_t i = 0; i < samples; ++i, ++at) {
					if (!report.Finite("cone-finite", results[at], 3, at)) {
						ok = false;
						continue;
					}
					const V3 d = Vec(results[at]);
					// 1 - cos through the half chord, which keeps a sun's half-angle.
					const double chord = Length(d - axis);
					const double oneMinusCos = 0.5 * chord * chord;
					if (std::abs(Dot(d, d) - 1) > 1e-5 || oneMinusCos > whole * 1.001 + 1e-10) {
						report.Bug("cone-inside", "half angle %g: 1 - cos %g past the cone's %g", half, oneMinusCos, whole);
						ok = false;
					}
					counts[Bin(oneMinusCos / whole, 8) * 8 + Bin(Turn(Dot(d, b), Dot(d, t)), 8)] += 1.0;
				}
				double statistic, limit;
				if (ok && !UniformOk(counts, statistic, limit)) {
					report.Bug("cone-uniform", "axis (%g, %g, %g) half angle %g: chi^2 %g, expected below %g", axis.x, axis.y, axis.z, half, statistic, limit);
				}
			}
		}
	}

	// A depth lies between its slice's boundaries (LightGridSliceBoundary is documented as the slice coordinate's inverse), slices do not
	// decrease with depth, and every pixel and depth gives a cell of the table.
	// Mutations caught: the near slices left out of one of the two functions, the last tile of a screen that is no multiple of the tile.
	void Froxel(Report& report) {
		Rng rng(report.seed);
		std::vector<Case> cases;
		auto add = [&](double depth, double zNear, double zFar, uint32_t slices, uint32_t px, uint32_t py) {
			Case c;
			c.op[0] = 5;
			c.op[1] = px;
			c.op[2] = py;
			Set(c.a, depth, zNear, zFar, 6.0); // ResourceManager.cpp: clusterZSplitDepth 6
			Set(c.b, 20, 12, slices, 97);      // a 1920 x 1080 screen at 97 pixel tiles: the last column and row are cut
			cases.push_back(c);
		};
		add(1.0, 0.1, 1000.0, 24, 0, 0);
		struct Range {
			double zNear, zFar;
			uint32_t slices;
			size_t first, count;
		};
		std::vector<Range> ranges;
		for (const double zNear : { 0.001, 0.1, 5.9999, 10.0 }) {
			for (const double zFar : { 50.0, 1e3, 1e7 }) {
				for (const uint32_t slices : { 24u, 16u, 5u, 4u, 1u }) {
					Range range{ zNear, zFar, slices, cases.size(), 400 };
					for (size_t i = 0; i < range.count; ++i) {
						const double depth = zNear * std::pow(zFar / zNear, double(i) / double(range.count - 1));
						add(depth, zNear, zFar, slices, rng.Below(1920), rng.Below(1080));
					}
					ranges.push_back(range);
					for (const double depth : { 0.0, zNear * 0.5, 6.0, std::nextafter(6.0f, 0.0f) * 1.0, zFar * 2.0, 3.4e38 }) {
						add(depth, zNear, zFar, slices, 1919, 1079);
					}
				}
			}
		}
		const std::vector<Result> results = Run(cases);
		report.Control(results[0].U(1) == 0 && std::abs(results[0].F(2) - 0.1) < 1e-5 && std::abs(results[0].F(3) - 1.575) < 1e-4,
			"depth 1 of 0.1..6 in 4 slices is slice 0 (0.1 to 1.575), got slice %u (%g to %g)", results[0].U(1), results[0].F(2), results[0].F(3));
		report.ControlOk();
		for (size_t i = 0; i < cases.size(); ++i) {
			const uint32_t slices = uint32_t(cases[i].b[2]);
			if (!std::isfinite(results[i].F(0)) || !std::isfinite(results[i].F(2)) || !std::isfinite(results[i].F(3))) {
				report.Bug("froxel-finite", "depth %g near %g far %g slices %u", cases[i].a[0], cases[i].a[1], cases[i].a[2], slices);
				continue;
			}
			if (results[i].U(1) >= slices || results[i].U(4) != std::min(cases[i].op[1] / 97, 19u) || results[i].U(5) != std::min(cases[i].op[2] / 97, 11u) ||
				results[i].U(6) >= results[i].U(7) || results[i].U(7) != 20u * 12u * slices) {
				report.Bug("froxel-cell", "pixel (%u, %u) depth %g: slice %u of %u, tile (%u, %u), cell %u of %u", cases[i].op[1], cases[i].op[2],
					cases[i].a[0],
					results[i].U(1), slices, results[i].U(4), results[i].U(5), results[i].U(6), results[i].U(7));
			}
		}
		for (const Range& range : ranges) {
			for (size_t i = range.first; i < range.first + range.count; ++i) {
				const double depth = cases[i].a[0], lo = results[i].F(2), hi = results[i].F(3);
				constexpr double kSlack = 1e-3;
				// Grids of four slices or fewer end at the split, and the last slice takes what lies past it.
				const bool open = range.slices <= 4 && results[i].U(1) + 1 == range.slices;
				if (depth < lo * (1 - kSlack) || (!open && depth > hi * (1 + kSlack))) {
					report.Bug("froxel-bounds", "near %g far %g slices %u: depth %g in slice %u, which spans %g to %g", range.zNear, range.zFar, range.slices,
						depth,
						results[i].U(1), lo, hi);
				}
				if (i > range.first && results[i].U(1) < results[i - 1].U(1)) {
					report.Bug("froxel-monotone", "near %g far %g slices %u: slice %u at depth %g after %u", range.zNear, range.zFar, range.slices,
						results[i].U(1), depth, results[i - 1].U(1));
				}
			}
		}
	}

	Environment BrightEnvironment(V3 axis, double w, const std::function<double(uint32_t ring, uint32_t wedge)>& radiance) {
		Environment e;
		Set(e.brightCone, axis, w);
		double total = 0.0;
		std::vector<double> sums(kGrid * kGrid);
		for (uint32_t cell = 0; cell < kGrid * kGrid; ++cell) {
			// sphericalHarmonics.hlsl weights a cell by its radiance times its solid angle, which grows as 2 ring + 1.
			total += radiance(cell / kGrid, cell % kGrid) * (2.0 * (cell / kGrid) + 1.0);
			sums[cell] = total;
		}
		for (uint32_t cell = 0; cell < kGrid * kGrid; ++cell) {
			e.brightCdf[cell] = cell + 1 == kGrid * kGrid ? 1.0f : float(sums[cell] / total);
		}
		return e;
	}

	// environmentBright.hlsli: "The density to weight it with is EnvironmentBrightPdf". So 1 / pdf averaged over the samples that land in any
	// part of the cone is that part's solid angle, and an integrand f gives its integral. The bounds are six standard errors.
	// Mutations caught: the defensive share left out of the density, cell areas taken as equal, wedges numbered the other way round in one of
	// the two functions, a cell below an equal cumulative value picked.
	void Bright(Report& report) {
		Rng rng(report.seed);
		const uint32_t samples = 65536 * report.scale;
		struct Setup {
			const char* name;
			V3 axis;
			double w;
			std::function<double(uint32_t, uint32_t)> table;
		};
		const auto tent = [](double r) { return std::max(0.0, 1.0 - 2.0 * r); };
		const std::vector<Setup> setups = {
			{ "even", { 0, 0, 1 }, 0.05, [](uint32_t, uint32_t) { return 1.0; } },
			{ "lobed", Normalize({ 0.3, -0.5, -0.8 }), 0.0053, [](uint32_t k, uint32_t j) { return j >= kGrid * 3 / 4 ? 0.0 : std::exp(-0.2 * k) * (1.0 + j % 3); } },
			{ "whole sphere", { 0, 1, 0 }, 2.0, [](uint32_t k, uint32_t j) { return 1.0 + (k * 7 + j * 3) % 5; } },
			{ "below", { 0, 0, -1 }, 0.01, [](uint32_t k, uint32_t) { return k < kGrid / 3 ? 3.0 : 0.5; } },
		};
		std::vector<Environment> environments;
		std::vector<Case> cases;
		for (const Setup& s : setups) {
			environments.push_back(BrightEnvironment(s.axis, s.w, s.table));
			for (uint32_t i = 0; i < samples; ++i) {
				Case c;
				c.op[0] = 6;
				c.op[1] = uint32_t(environments.size() - 1);
				Set(c.a, rng.Unit(), rng.Unit(), rng.Unit());
				cases.push_back(c);
			}
		}
		const size_t cells = cases.size();
		for (uint32_t cell = 0; cell < kGrid * kGrid; ++cell) {
			Case c;
			c.op[0] = 7;
			c.op[1] = 1;
			c.op[2] = cell;
			Set(c.a, rng.Range(0.05, 0.95), rng.Range(0.05, 0.95));
			cases.push_back(c);
		}
		const std::vector<Result> results = Run(cases, environments);

		constexpr int kRings = 4, kWedges = 4;
		for (size_t s = 0; s < setups.size(); ++s) {
			const V3 axis{ environments[s].brightCone[0], environments[s].brightCone[1], environments[s].brightCone[2] };
			const double w = environments[s].brightCone[3], whole = 2.0 * kPi * w;
			std::vector<double> sum(kRings * kWedges, 0.0), square(kRings * kWedges, 0.0);
			double tentSum = 0.0, tentSquare = 0.0;
			V3 t, b;
			Frame(axis, t, b);
			uint32_t zero = 0;
			for (uint32_t i = 0; i < samples; ++i) {
				const Result& r = results[s * samples + i];
				if (!report.Finite("bright-finite", r, 4, s * samples + i)) {
					continue;
				}
				const V3 d = Vec(r);
				const double pdf = r.F(3), chord = Length(d - axis), radius2 = 0.5 * chord * chord / w;
				if (radius2 > 1.001 + 1e-7 / w * 0.01) {
					report.Bug("bright-inside", "%s: a sample at %g of the cone's solid angle", setups[s].name, radius2);
				}
				if (!(pdf > 0.0)) {
					++zero; // On the rim, where 1 - cos rounds past the cone's.
					continue;
				}
				const size_t bin = Bin(std::min(radius2, 1.0), kRings) * kWedges + Bin(Turn(Dot(d, b), Dot(d, t)), kWedges);
				sum[bin] += 1.0 / pdf;
				square[bin] += 1.0 / (pdf * pdf);
				const double f = tent(std::sqrt(radius2)) / pdf;
				tentSum += f;
				tentSquare += f * f;
			}
			if (zero > samples / 100) {
				report.Bug("bright-density", "%s: %u of %u samples have no density", setups[s].name, zero, samples);
			}
			const double n = samples;
			const auto check = [&](const char* property, const char* what, double total, double squares, double want, double slack) {
				const double mean = total / n, error = std::sqrt(std::max(squares / n - mean * mean, 0.0) / n);
				const bool ok = std::abs(mean - want) <= 6.0 * error + slack * want;
				if (s == 0) {
					report.Control(ok, "a uniform table: %s is %g, expected %g", what, mean, want);
				} else if (!ok) {
					report.Bug(property, "%s: %s expected %g, got %g (standard error %g)", setups[s].name, what, want, mean, error);
				}
			};
			for (int i = 0; i < kRings * kWedges && w > 1e-4; ++i) {
				check("bright-solid-angle", "a sixteenth of the cone", sum[size_t(i)], square[size_t(i)], whole / (kRings * kWedges), 0.005);
			}
			// The integral of 1 - 2r over r^2 < 1/4, with solid angle uniform in r^2: 1/4 - 1/6 = 1/12 of the cone.
			check("bright-tent", "the tent's integral", tentSum, tentSquare, whole / 12.0, 0.03);
			if (s == 0) {
				report.ControlOk();
			}
		}
		double fractions = 0.0;
		for (uint32_t cell = 0; cell < kGrid * kGrid; ++cell) {
			const Result& r = results[cells + cell];
			fractions += r.F(4);
			if (r.U(3) != cell) {
				report.Bug("bright-cell", "a direction of cell %u is found in cell %u", cell, r.U(3));
			}
		}
		if (std::abs(fractions - 1.0) > 1e-4) {
			report.Bug("bright-fractions", "the cells' solid angles sum to %g of the cone", fractions);
		}
	}

	// The same promise for the narrowest cone sphericalHarmonics.hlsl writes for a 1024 texel cube face: two texels (0.0039 radians) past a
	// sun of one texel, so w = 7.6e-6. The table follows the texel's bilinear tent. A ring found from 1 - dot(direction, axis), which moves
	// in steps of 2^-24, a 127th of this cone, and is off by the axis's own rounding for every sample alike, gives the density of a neighbouring
	// ring: EnvironmentBrightCellOf takes the chord instead. A wide cone with the same table is the control.
	void NarrowSun(Report& report) {
		Rng rng(report.seed);
		const uint32_t samples = 65536 * report.scale;
		const auto tent = [](double r) { return std::max(0.0, 1.0 - 2.0 * r); };
		const auto table = [&](uint32_t k, uint32_t) { return tent(double(k) / kGrid); };
		std::vector<Environment> environments = { BrightEnvironment(Normalize({ 0.4, 0.7, -0.3 }), 0.01, table) };
		for (int i = 0; i < 8; ++i) {
			environments.push_back(BrightEnvironment(rng.Direction(), 7.6e-6, table));
		}
		std::vector<Case> cases;
		for (uint32_t e = 0; e < environments.size(); ++e) {
			for (uint32_t i = 0; i < samples; ++i) {
				Case c;
				c.op[0] = 6;
				c.op[1] = e;
				Set(c.a, rng.Unit(), rng.Unit(), rng.Unit());
				cases.push_back(c);
			}
		}
		const std::vector<Result> results = Run(cases, environments);
		for (size_t e = 0; e < environments.size(); ++e) {
			const V3 axis{ environments[e].brightCone[0], environments[e].brightCone[1], environments[e].brightCone[2] };
			const V3 unit = Normalize(axis);
			const double w = environments[e].brightCone[3];
			double sum = 0.0, square = 0.0;
			for (uint32_t i = 0; i < samples; ++i) {
				const Result& r = results[e * samples + i];
				const double pdf = r.F(3), chord = Length(Normalize(Vec(r)) - unit);
				if (pdf > 0.0) {
					const double f = tent(std::sqrt(0.5 * chord * chord / w)) / pdf;
					sum += f;
					square += f * f;
				}
			}
			const double mean = sum / samples, error = std::sqrt(std::max(square / samples - mean * mean, 0.0) / samples);
			const double want = 2.0 * kPi * w / 12.0; // As above.
			const bool ok = std::abs(mean - want) <= 6.0 * error + 0.03 * want;
			if (e == 0) {
				report.Control(ok, "a cone of w 0.01 gives %g, expected %g", mean, want);
				report.ControlOk();
			} else if (!ok) {
				report.Bug("pshader-4", "a one texel sun about (%g, %g, %g): expected the integral %g, got %g (%+.1f%%, standard error %.1f%%)", axis.x, axis.y,
					axis.z, want, mean, 100.0 * (mean / want - 1.0), 100.0 * error / want);
			}
		}
	}

	// Irradiance from the coefficients EnvironmentIrradiance's convention stores (the radiance projected on the shader's basis, times
	// kEnvironmentSHScale) is the clamped cosine integral of the radiance: exact for a radiance of the first three bands. A bright part adds
	// its irradiance times the cosine. Mutations caught: any wrong constant of a band, two basis functions exchanged.
	void Irradiance(Report& report) {
		Rng rng(report.seed);
		// The shader's scales and basis at quadrature directions.
		constexpr int kTheta = 64, kPhi = 128;
		std::vector<Case> cases;
		std::vector<V3> directions;
		std::vector<double> weights;
		for (int i = 0; i < kTheta; ++i) {
			const double z = -1.0 + (i + 0.5) * 2.0 / kTheta;
			for (int j = 0; j < kPhi; ++j) {
				const double phi = (j + 0.5) * 2.0 * kPi / kPhi, s = std::sqrt(1.0 - z * z);
				directions.push_back({ s * std::cos(phi), s * std::sin(phi), z });
				weights.push_back(4.0 * kPi / (kTheta * kPhi));
				for (uint32_t basis = 0; basis < 9; ++basis) {
					Case c;
					c.op[0] = 9;
					c.op[1] = basis;
					Set(c.a, directions.back());
					cases.push_back(c);
				}
			}
		}
		const std::vector<Result> basis = Run(cases);
		// Radiances: a constant, then random quadratics (all three bands), written as polynomials here and not in the shader's basis.
		constexpr int kRadiances = 12;
		std::vector<std::array<double, 9>> polynomials(kRadiances);
		polynomials[0] = { 1, 0, 0, 0, 0, 0, 0, 0, 0 };
		for (int e = 1; e < kRadiances; ++e) {
			for (double& p : polynomials[size_t(e)]) {
				p = rng.Range(-1.0, 1.0);
			}
			polynomials[size_t(e)][0] += 4.0;
		}
		const auto radiance = [&](int e, V3 d) {
			const auto& p = polynomials[size_t(e)];
			return p[0] + p[1] * d.x + p[2] * d.y + p[3] * d.z + p[4] * d.x * d.x + p[5] * d.y * d.y + p[6] * d.x * d.y + p[7] * d.y * d.z + p[8] * d.x * d.z;
		};
		std::vector<Environment> environments(kRadiances + 1);
		for (int e = 0; e < kRadiances; ++e) {
			for (size_t k = 0; k < 9; ++k) {
				double projection = 0.0;
				for (size_t i = 0; i < directions.size(); ++i) {
					projection += radiance(e, directions[i]) * basis[i * 9 + k].F(1) * weights[i];
				}
				environments[size_t(e)].coefficients[k][0] = float(projection * basis[k].F(0));
			}
		}
		Set(environments[kRadiances].brightCone, V3{ 0, 1, 0 }, 1e-5);
		Set(environments[kRadiances].brightIrradiance, 5, 6, 7);
		std::vector<Case> queries;
		for (int e = 0; e <= kRadiances; ++e) {
			for (int i = 0; i < 40; ++i) {
				Case c;
				c.op[0] = 8;
				c.op[1] = uint32_t(e);
				Set(c.a, i == 0 ? V3{ 0, 0, 1 } : i == 1 ? V3{ 0, 0, -1 } : rng.Direction());
				queries.push_back(c);
			}
		}
		const std::vector<Result> results = Run(queries, environments);
		report.Control(std::abs(results[0].F(0) - kPi) < 0.01, "a sky of radiance 1 gives irradiance pi, got %g", results[0].F(0));
		report.ControlOk();
		for (size_t i = 0; i < queries.size(); ++i) {
			const int e = int(queries[i].op[1]);
			const V3 n{ queries[i].a[0], queries[i].a[1], queries[i].a[2] };
			if (!report.Finite("irradiance-finite", results[i], 3, i)) {
				continue;
			}
			if (e == kRadiances) {
				if (std::abs(results[i].F(1) - 6.0 * std::max(n.y, 0.0)) > 1e-4) {
					report.Bug("irradiance-bright", "n.y %g: expected %g, got %g", n.y, 6.0 * std::max(n.y, 0.0), results[i].F(1));
				}
				continue;
			}
			// The reference integrates over n's own hemisphere, so the clamp needs no fine quadrature.
			V3 t, b;
			Frame(n, t, b);
			double want = 0.0;
			for (int a = 0; a < 48; ++a) {
				const double cos2 = (a + 0.5) / 48.0, c = std::sqrt(cos2), s = std::sqrt(1.0 - cos2); // cos^2 uniform: cosine weighted
				for (int j = 0; j < 32; ++j) {
					const double phi = (j + 0.5) * 2.0 * kPi / 32.0;
					want += radiance(e, n * c + t * (s * std::cos(phi)) + b * (s * std::sin(phi))) * kPi / (48.0 * 32.0);
				}
			}
			if (std::abs(results[i].F(0) - want) > 0.02) {
				report.Bug("irradiance-value", "radiance %d, n (%g, %g, %g): expected %g, got %g", e, n.x, n.y, n.z, want, results[i].F(0));
			}
		}
	}

	// PathRng: numbers in [0, 1), uniform alone and in pairs over a pixel's dimensions, neighbouring pixels, frames and samples.
	// Mutations caught: a 32-bit value divided to exactly 1, a seed that sums pixel and frame (neighbours repeat).
	void Random(Report& report) {
		constexpr uint32_t kSize = 128;
		std::vector<Case> cases;
		const uint32_t frame = uint32_t(report.seed) * 1000u;
		for (uint32_t f = 0; f < 2; ++f) {
			for (uint32_t sample = 0; sample < 2; ++sample) {
				for (uint32_t i = 0; i < kSize * kSize; ++i) {
					Case c;
					c.op[0] = 10;
					c.op[1] = i % kSize;
					c.op[2] = i / kSize;
					c.op[3] = frame + f;
					Set(c.a, sample);
					cases.push_back(c);
				}
			}
		}
		const std::vector<Result> results = Run(cases);
		Control(report);
		report.ControlOk();
		for (size_t i = 0; i < results.size(); ++i) {
			for (int k = 0; k < 4; ++k) {
				if (!(results[i].F(k) >= 0.0f && results[i].F(k) < 1.0f)) {
					report.Bug("random-range", "case %zu dimension %d: %g is not in [0, 1)", i, k, results[i].F(k));
				}
			}
		}
		const auto pairs = [&](const char* name, size_t offset, int k0, int k1) {
			std::vector<double> counts(256, 0.0);
			for (size_t i = 0; i + offset < results.size(); ++i) {
				counts[Bin(results[i].F(k0), 16) * 16 + Bin(results[i + offset].F(k1), 16)] += 1.0;
			}
			double statistic, limit;
			if (!UniformOk(counts, statistic, limit)) {
				report.Bug("random-pairs", "%s: chi^2 %g, expected below %g", name, statistic, limit);
			}
		};
		pairs("dimensions 0 and 1", 0, 0, 1);
		pairs("dimensions 1 and 2", 0, 1, 2);
		pairs("dimensions 0 and 3", 0, 0, 3);
		pairs("the pixel to the right", 1, 0, 0);
		pairs("the pixel below", kSize, 0, 0);
		pairs("the pixel below to the left", kSize - 1, 0, 0);
		pairs("the next sample", kSize * kSize, 0, 0);
		pairs("the next frame", 2 * kSize * kSize, 0, 0);
	}

	// A material's UV transform: gradients are the transform's own derivative, and the footprint scale the square root of its area change,
	// both under mirroring and collapse too. Mutations caught: the offset applied to a gradient, the matrix transposed for one of them, a
	// signed determinant (NaN for a mirrored transform).
	void Uv(Report& report) {
		Rng rng(report.seed);
		std::vector<Case> cases;
		auto add = [&](std::array<double, 4> m, double ox, double oy, double u, double v, double du, double dv) {
			Case c;
			c.op[0] = 11;
			Set(c.a, m[0] - 1.0, m[1], m[2], m[3] - 1.0);
			Set(c.b, ox, oy, u, v);
			Set(c.c, du, dv);
			cases.push_back(c);
		};
		add({ 2, 0, 0, 3 }, 0.5, 0.25, 1, 1, 1, 1);
		add({ -1, 0, 0, 1 }, 0, 0, 0.25, 0.75, 1, 0);
		add({ 0, 0, 0, 0 }, 0.5, 0.5, 3, 4, 1, 1);
		for (uint32_t i = 0; i < 5000 * report.scale; ++i) {
			add({ rng.Range(-8, 8), rng.Range(-8, 8), rng.Range(-8, 8), rng.Range(-8, 8) }, rng.Range(-4, 4), rng.Range(-4, 4), rng.Range(-20, 20),
				rng.Range(-20, 20), rng.Range(-1, 1), rng.Range(-1, 1));
		}
		const std::vector<Result> results = Run(cases);
		report.Control(results[0].F(0) == 2.5f && results[0].F(1) == 3.25f, "scale (2, 3), offset (0.5, 0.25) takes (1, 1) to (2.5, 3.25)");
		report.ControlOk();
		for (size_t i = 0; i < cases.size(); ++i) {
			if (!report.Finite("uv-finite", results[i], 5, i)) {
				continue;
			}
			const Case& c = cases[i];
			const double m00 = 1.0 + c.a[0], m01 = c.a[1], m10 = c.a[2], m11 = 1.0 + c.a[3];
			const double want[5] = { m00 * c.b[2] + m01 * c.b[3] + c.b[0], m10 * c.b[2] + m11 * c.b[3] + c.b[1], m00 * c.c[0] + m01 * c.c[1],
				m10 * c.c[0] + m11 * c.c[1], std::sqrt(std::abs(m00 * m11 - m01 * m10)) };
			for (int k = 0; k < 5; ++k) {
				if (std::abs(results[i].F(k) - want[k]) > (k == 4 ? 5e-3 : 1e-4)) {
					report.Bug("uv-value", "case %zu component %d (uv, gradient, scale): expected %g, got %g", i, k, want[k], results[i].F(k));
				}
			}
		}
	}

	// The screen-space subsurface record. The octahedral unit vector has 65536 steps an axis: at most 1e-4 radians off (half a step is
	// 1.5e-5 in the plane, stretched by less than 3). Energies and distances are half floats: 2^-10 relative, 2^-24 absolute.
	// Mutations caught: the fold's sign taken of 0 as 0 (poles and seams collapse), the axes swapped below the equator, a word misplaced.
	void Pack(Report& report) {
		Rng rng(report.seed);
		std::vector<Case> cases;
		auto unit = [&](V3 n) {
			Case c;
			c.op[0] = 12;
			Set(c.a, n);
			cases.push_back(c);
		};
		unit({ 0, 0, 1 });
		for (int x = -1; x <= 1; ++x) {
			for (int y = -1; y <= 1; ++y) {
				for (int z = -1; z <= 1; ++z) {
					if (x || y || z) {
						const V3 n = Normalize({ double(x), double(y), double(z) });
						unit(n);
						unit(Normalize(n + V3{ 1e-7, -1e-7, -1e-7 }));
						unit(Normalize(n + V3{ -1e-7, 1e-7, 1e-7 }));
					}
				}
			}
		}
		for (uint32_t i = 0; i < 20000 * report.scale; ++i) {
			unit(rng.Direction());
		}
		const size_t units = cases.size();
		{
			Case zero;
			zero.op[0] = 12;
			cases.push_back(zero); // No normal: anything finite.
		}
		const size_t records = cases.size();
		for (uint32_t i = 0; i < 5000 * report.scale; ++i) {
			Case c;
			c.op[0] = 13;
			Set(c.a, rng.Unit(), i % 7 ? rng.Unit() : 0.0, i % 11 ? rng.Unit() : 1.0);
			Set(c.b, rng.Log(1e-7, 1e4), rng.Log(1e-7, 1e4), rng.Log(1e-7, 1e4));
			Set(c.c, rng.Direction());
			cases.push_back(c);
		}
		const std::vector<Result> results = Run(cases);
		report.Control(results[0].F(2) > 0.9999f, "+z comes back");
		report.ControlOk();
		for (size_t i = 0; i < units; ++i) {
			const V3 n{ cases[i].a[0], cases[i].a[1], cases[i].a[2] }, got = Vec(results[i]);
			if (!(Length(got - n) < 1e-4)) {
				report.Bug("pack-unit", "expected (%g, %g, %g), got (%g, %g, %g)", n.x, n.y, n.z, got.x, got.y, got.z);
			}
		}
		report.Finite("pack-zero", results[units], 3, units);
		for (size_t i = records; i < cases.size(); ++i) {
			for (int k = 0; k < 3; ++k) {
				const double energy = cases[i].a[k], d = cases[i].b[k];
				if (!(std::abs(results[i].F(k) - energy) <= energy / 1024 + 6e-8) || !(std::abs(results[i].F(4 + k) - d) <= d / 1024 + 6e-8)) {
					report.Bug("pack-record", "channel %d: energy %g came back %g, distance %g came back %g", k, energy, results[i].F(k), d,
						results[i].F(4 + k));
				}
			}
		}
	}

} // namespace

int main(int argc, char** argv) {
	return Main(argc, argv, { { "falloff", Falloff }, { "spot", Spot }, { "cone", Cone }, { "froxel", Froxel }, { "bright", Bright }, { "pshader-4",
		NarrowSun },
		{ "irradiance", Irradiance }, { "random", Random }, { "uv", Uv }, { "pack", Pack } });
}
