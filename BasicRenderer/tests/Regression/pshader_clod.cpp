// Review 2026-12-26, round 4 (pshader): CLod's visibility keys, cluster records, barycentrics, SGGX sampler, assembly inverse and sphere
// occlusion test, and the virtual shadow maps' depth and page helpers, as HLSL on WARP against references in double.
#include "pshader_support.h"

#include "ORGClusterLOD/SGGX.h"

#include <array>

using namespace pshader;
using slab_gpu_test::Check;
using slab_gpu_test::ComPtr;

namespace {

	const Kernel& ClodKernel() {
		static const Kernel kernel(PSHADER_CLOD_SHADER);
		return kernel;
	}

	Case Op(uint32_t op, uint32_t y = 0, uint32_t z = 0, uint32_t w = 0) {
		Case c;
		c.op[0] = op;
		c.op[1] = y;
		c.op[2] = z;
		c.op[3] = w;
		return c;
	}

	// visibilityPacking.hlsli and visibleClusterPacking.hlsli: every field comes back, and keys order by depth (the depth test is a 64-bit
	// minimum) whatever the ids. Mutations caught: a field one bit narrower than its shift, the depth's lowest bit dropped from the top, the
	// group id's split words exchanged.
	void Packing(Report& report) {
		Rng rng(report.seed);
		std::vector<Case> cases;
		const uint32_t keys = 8192 * report.scale;
		for (uint32_t i = 0; i < keys; ++i) {
			const uint32_t cluster = i % 5 == 0 ? 0x3FFFFFFu : i % 5 == 1 ? 0u : rng.Below(1u << 26);
			const uint32_t triangle = i % 3 == 0 ? 127u : rng.Below(128);
			Case c = Op(1, cluster, triangle);
			Set(c.a, i == 0 ? 0.0 : i == 1 ? 3.4028235e38 : i == 2 ? 1.0 : rng.Log(1e-6, 1e6));
			cases.push_back(c);
		}
		const std::array<uint32_t, 6> limits = { 1u << 10, 1u << 22, 1u << 14, 1u << 21, 1u << 20, 22u };
		for (uint32_t i = 0; i < 8192 * report.scale; ++i) {
			std::array<float, 6> v;
			for (size_t k = 0; k < 6; ++k) {
				v[k] = float(rng.Below(4) == 0 ? limits[k] - 1 : rng.Below(limits[k])); // Below 2^24: exact as floats.
			}
			Case c = Op(5);
			Set(c.a, v[0], v[1], v[2], v[3]);
			Set(c.b, v[4], v[5]);
			cases.push_back(c);
		}
		ClodKernel().Echo(report);
		const std::vector<Result> results = ClodKernel().Run(cases);
		report.Control(results[2].F(0) == 1.0f, "depth 1 comes back");
		report.ControlOk();
		std::vector<std::pair<float, uint64_t>> order;
		for (uint32_t i = 0; i < keys; ++i) {
			const float depth = cases[i].a[0];
			const uint32_t want = std::bit_cast<uint32_t>(depth) & ~1u;
			if (results[i].U(0) != want || results[i].U(3) != want || results[i].U(1) != cases[i].op[1] || results[i].U(2) != cases[i].op[2]) {
				report.Bug("viskey", "depth %g cluster %u triangle %u came back %g, %u, %u", depth, cases[i].op[1], cases[i].op[2], results[i].F(0),
					results[i].U(1), results[i].U(2));
			}
			order.emplace_back(depth, uint64_t(results[i].U(5)) << 32 | results[i].U(4));
		}
		std::sort(order.begin(), order.end());
		for (size_t i = 1; i < order.size(); ++i) {
			const bool apart = (std::bit_cast<uint32_t>(order[i].first) >> 1) != (std::bit_cast<uint32_t>(order[i - 1].first) >> 1);
			if (apart && order[i].second <= order[i - 1].second) {
				report.Bug("viskey-order", "depth %g has a key not above depth %g's", order[i].first, order[i - 1].first);
			}
		}
		for (size_t i = keys; i < cases.size(); ++i) {
			// The view, the draw, the cluster in its page, the group, the page's address with its buffer and 4 KiB step, the clip.
			const uint32_t page = uint32_t(cases[i].b[0]);
			const uint32_t want[8] = { uint32_t(cases[i].a[0]), uint32_t(cases[i].a[1]), uint32_t(cases[i].a[2]), uint32_t(cases[i].a[3]), page, page >> 18,
				page & 0x3FFFF, uint32_t(cases[i].b[1]) }; // A voxel cluster's mark is bit 31 of the last.
			for (int k = 0; k < 8; ++k) {
				if (results[i].U(k) != want[k]) {
					report.Bug("cluster-record", "field %d: expected %u, got %u", k, want[k], results[i].U(k));
				}
			}
		}
	}

	// Perspective barycentrics of the point of a clip-space triangle at an NDC position; false where the plane's 1/w is not clearly positive.
	bool Barycentrics(const std::array<std::array<double, 4>, 3>& p, double x, double y, double (&lambda)[3]) {
		// lambda_i / w_i are the affine barycentrics of the projected triangle.
		double nx[3], ny[3];
		for (size_t i = 0; i < 3; ++i) {
			nx[i] = p[i][0] / p[i][3];
			ny[i] = p[i][1] / p[i][3];
		}
		const double area = (nx[1] - nx[0]) * (ny[2] - ny[0]) - (nx[2] - nx[0]) * (ny[1] - ny[0]);
		double sum = 0.0, smallest = 1e30;
		for (size_t i = 0; i < 3; ++i) {
			const size_t j = (i + 1) % 3, k = (i + 2) % 3;
			lambda[i] = ((nx[j] - x) * (ny[k] - y) - (nx[k] - x) * (ny[j] - y)) / area / p[i][3];
			sum += lambda[i];
			smallest = std::min(smallest, 1.0 / p[i][3]);
		}
		for (double& l : lambda) {
			l /= sum;
		}
		return sum > 0.5 * smallest;
	}

	// CalcFullBary gives the barycentrics at the pixel and their change one pixel to the right and one pixel down, exactly and not to first
	// order. Mutations caught: the y derivative's sign, 2 / width used for both axes, a derivative without the perspective division.
	void Bary(Report& report) {
		Rng rng(report.seed);
		constexpr double kWidth = 1920.0, kHeight = 1080.0;
		std::vector<Case> cases;
		std::vector<double> tolerance;
		std::vector<std::array<std::array<double, 4>, 3>> triangles;
		auto add = [&](std::array<std::array<double, 4>, 3> v, double x, double y) {
			Case c = Op(2);
			float(*rows[3])[4] = { &c.a, &c.b, &c.c };
			for (size_t i = 0; i < 3; ++i) {
				for (size_t k = 0; k < 4; ++k) {
					(*rows[i])[k] = float(v[i][k]);
					v[i][k] = (*rows[i])[k];
				}
			}
			Set(c.d, x, y, kWidth, kHeight);
			double shortest = 1e30, longest = 0.0;
			double nx[3], ny[3];
			for (size_t i = 0; i < 3; ++i) {
				nx[i] = v[i][0] / v[i][3];
				ny[i] = v[i][1] / v[i][3];
			}
			for (size_t i = 0; i < 3; ++i) {
				const double edge = std::hypot(nx[(i + 1) % 3] - nx[i], ny[(i + 1) % 3] - ny[i]);
				longest = std::max(longest, edge);
				shortest = std::min(shortest, edge);
			}
			const double area = std::abs((nx[1] - nx[0]) * (ny[2] - ny[0]) - (nx[2] - nx[0]) * (ny[1] - ny[0]));
			const double height = area / longest;
			if (height < 1e-3) { // Half a pixel: left out, float NDC positions decide there.
				return;
			}
			cases.push_back(c);
			triangles.push_back(v);
			tolerance.push_back(1e-5 / height * (longest / std::max(shortest, 1e-3)) + 5e-5);
		};
		add({ { { -1, -1, 0, 1 }, { 1, -1, 0, 1 }, { -1, 1, 0, 1 } } }, -0.5, -0.5);
		add({ { { 1, -1, 0, 1 }, { -1, -1, 0, 1 }, { -1, 1, 0, 1 } } }, -0.5, -0.5);
		for (uint32_t i = 0; i < 20000 * report.scale; ++i) {
			const double w = rng.Log(0.1, 1e4), size = rng.Log(4e-3, 1.5), cx = rng.Range(-1, 1), cy = rng.Range(-1, 1);
			std::array<std::array<double, 4>, 3> v;
			for (auto& p : v) {
				const double pw = w * rng.Range(1.0, 3.0);
				p = { (cx + rng.Range(-size, size)) * pw, (cy + rng.Range(-size, size)) * pw, 0.0, pw };
			}
			double l0 = rng.Unit(), l1 = rng.Unit();
			if (l0 + l1 > 1.0) {
				l0 = 1.0 - l0;
				l1 = 1.0 - l1;
			}
			const double l2 = 1.0 - l0 - l1, pw = l0 * v[0][3] + l1 * v[1][3] + l2 * v[2][3];
			const double x = (l0 * v[0][0] + l1 * v[1][0] + l2 * v[2][0]) / pw, y = (l0 * v[0][1] + l1 * v[1][1] + l2 * v[2][1]) / pw;
			add(v, x, y);
			std::swap(v[0], v[1]);
			add(v, x, y);
		}
		const std::vector<Result> results = ClodKernel().Run(cases);
		report.Control(std::abs(results[0].F(0) - 0.5) < 1e-6 && std::abs(results[0].F(1) - 0.25) < 1e-6 && std::abs(results[0].F(5) - 1.0 / kWidth) < 1e-6,
			"half a screen's triangle at (-0.5, -0.5): expected (0.5, 0.25, 0.25) and d/dx of the second 1/1920");
		report.ControlOk();
		for (size_t i = 0; i < cases.size(); ++i) {
			const double x = cases[i].d[0], y = cases[i].d[1];
			double at[3], right[3], down[3];
			if (!Barycentrics(triangles[i], x, y, at)) {
				continue;
			}
			const bool bothNeighbours = Barycentrics(triangles[i], x + 2.0 / kWidth, y, right) && Barycentrics(triangles[i], x, y - 2.0 / kHeight, down);
			for (int k = 0; k < 3; ++k) {
				if (!(std::abs(results[i].F(k) - at[k]) <= tolerance[i])) {
					report.Bug("barycentrics", "case %zu lambda %d: expected %g, got %g (tolerance %g)", i, k, at[k], results[i].F(k), tolerance[i]);
				}
			}
			for (int k = 0; k < 2 && bothNeighbours; ++k) {
				const double dx = right[k] - at[k], dy = down[k] - at[k];
				if (!(std::abs(results[i].F(4 + k) - dx) <= tolerance[i] * (2.0 + 4.0 * std::abs(dx))) ||
					!(std::abs(results[i].F(6 + k) - dy) <= tolerance[i] * (2.0 + 4.0 * std::abs(dy)))) {
					report.Bug("barycentric-derivatives", "case %zu lambda %d: expected (%g, %g), got (%g, %g), tolerance %g", i, k, dx, dy,
						results[i].F(4 + k),
						results[i].F(6 + k), tolerance[i]);
				}
			}
		}
		if (results[0].U(3) == results[1].U(3)) {
			report.Bug("barycentric-facing", "both windings of a triangle face the same way");
		}
	}

	// The density of the visible normals of an axial SGGX seen from wi (Heitz et al. 2015, eq. 2): <wi, m> D(m) / sigma(wi), with
	// D(m) = 1 / (pi sqrt|S| (m^T S^-1 m)^2) and sigma(wi) = sqrt(wi^T S wi). S has the eigenvalue sp^2 about `axis` and sa^2 along it.
	double VisibleNormalDensity(V3 axis, double sp, double sa, V3 wi, V3 m) {
		const double along = Dot(m, axis), towards = Dot(wi, axis);
		const double inverse = (1.0 - along * along) / (sp * sp) + along * along / (sa * sa);
		const double sigma = std::sqrt(sp * sp * (1.0 - towards * towards) + sa * sa * towards * towards);
		return std::max(Dot(wi, m), 0.0) / (kPi * sp * sp * sa * inverse * inverse) / sigma;
	}

	Case SggxCase(DirectX::XMFLOAT4 packed, V3 wi, Rng& rng) {
		Case c = Op(3);
		Set(c.a, packed.x, packed.y, packed.z, packed.w);
		Set(c.b, wi);
		Set(c.c, rng.Unit(), rng.Unit());
		return c;
	}

	V3 Axis(DirectX::XMFLOAT4 packed) {
		// The encoding of a canonical (z >= 0) axis: xy over the L1 norm.
		return Normalize({ packed.x, packed.y, 1.0 - std::abs(double(packed.x)) - std::abs(double(packed.y)) });
	}

	// The histogram of SGGXSampleVNDF's normals over 8 x 8 bins of (m.axis, azimuth) against the density's integral.
	bool SggxHistogramOk(const std::vector<Result>& results, size_t first, uint32_t count, DirectX::XMFLOAT4 packed, V3 wi, double& statistic, double& limit) {
		const V3 axis = Axis(packed);
		V3 t, b;
		Frame(axis, t, b);
		std::vector<double> counts(64, 0.0), expected(64, 0.0);
		for (uint32_t i = 0; i < count; ++i) {
			const V3 m = Vec(results[first + i]);
			counts[Bin(0.5 + 0.5 * Dot(m, axis), 8) * 8 + Bin(Turn(Dot(m, b), Dot(m, t)), 8)] += 1.0;
		}
		// The lobes are narrow in z near the axis: 1/4096 a step.
		constexpr int kSubZ = 1024, kSub = 24;
		double total = 0.0;
		for (int zi = 0; zi < 8 * kSubZ; ++zi) {
			const double z = -1.0 + (zi + 0.5) / (4.0 * kSubZ), s = std::sqrt(1.0 - z * z);
			for (int pi = 0; pi < 8 * kSub; ++pi) {
				const double phi = (pi + 0.5) * 2.0 * kPi / (8.0 * kSub);
				const double p = VisibleNormalDensity(axis, packed.z, packed.w, wi, axis * z + t * (s * std::cos(phi)) + b * (s * std::sin(phi)));
				expected[size_t(zi / kSubZ) * 8 + size_t(pi / kSub)] += p;
				total += p;
			}
		}
		for (double& e : expected) {
			e *= count / total;
		}
		return ChiSquareOk(counts, expected, statistic, limit);
	}

	constexpr uint32_t kSggxSamples = 8192;

	// SGGXSampleVNDF against the density, from fibres (sp > sa) to thick discs. The disc of 0.25 : 0.5 is the control.
	// Mutations caught: the frame's k and j exchanged in Mk and Mj, r = u1 in place of sqrt(u1), the axis read unnormalized.
	void Sggx(Report& report) {
		Rng rng(report.seed);
		struct Shape {
			DirectX::XMFLOAT4 packed;
			V3 wi;
		};
		std::vector<Shape> shapes;
		std::vector<Case> cases;
		const std::array<std::array<float, 2>, 5> sigmas = { { { 0.25f, 0.5f }, { 0.4f, 0.4f }, { 0.12f, 0.5f }, { 0.5f, 0.15f }, { 0.35f, 0.2f } } };
		for (const auto& s : sigmas) {
			for (int i = 0; i < 6; ++i) {
				org::clod::sggx::AxialSGGX axial{};
				const V3 axis = i == 0 ? V3{ 0, 0, 1 } : rng.Direction();
				axial.axis = { float(axis.x), float(axis.y), float(axis.z) };
				axial.sigmaPerp = s[0];
				axial.sigmaParallel = s[1];
				const DirectX::XMFLOAT4 packed = org::clod::sggx::EncodeAxialSGGX(axial);
				const V3 wi = i == 1 ? Axis(packed) : i == 2 ? Axis(packed) * -1.0 : rng.Direction();
				shapes.push_back({ packed, wi });
				for (uint32_t k = 0; k < kSggxSamples; ++k) {
					cases.push_back(SggxCase(packed, wi, rng));
				}
			}
		}
		const std::vector<Result> results = ClodKernel().Run(cases);
		for (size_t s = 0; s < shapes.size(); ++s) {
			double statistic, limit;
			const bool ok = SggxHistogramOk(results, s * kSggxSamples, kSggxSamples, shapes[s].packed, shapes[s].wi, statistic, limit);
			const DirectX::XMFLOAT4 p = shapes[s].packed;
			if (s == 0) {
				report.Control(ok, "sigma 0.25 : 0.5 about z follows its density: chi^2 %g, limit %g", statistic, limit);
				report.ControlOk();
			} else if (!ok) {
				report.Bug("sggx-histogram", "sigma %g : %g, wi (%g, %g, %g): chi^2 %g, expected below %g", p.z, p.w, shapes[s].wi.x, shapes[s].wi.y,
					shapes[s].wi.z, statistic, limit);
			}
			for (uint32_t k = 0; k < kSggxSamples; ++k) {
				const Result& r = results[s * kSggxSamples + k];
				if (report.Finite("sggx-finite", r, 3, k) && Dot(Vec(r), shapes[s].wi) < -1e-4) {
					report.Bug("sggx-facing", "a sampled normal faces away from the viewer: %g", Dot(Vec(r), shapes[s].wi));
				}
			}
		}
	}

	// pshader-2: a voxel cell whose triangles share one normal. The builder writes SGGXFromNormal for it, compressed: sigma 1e-4 across the
	// normal and 0.5 along it. The visible normals of that distribution are the normal itself: seen at cosine c, the share further than an
	// angle a from it is about (sp / (sa a))^2, 4e-6 at 0.1 radians. ClodFetchVoxel shades with the sampled normal.
	// The control is a rougher cell, 0.05 : 0.5, against its density.
	void FlatVoxel(Report& report) {
		Rng rng(report.seed);
		std::vector<Case> cases;
		org::clod::sggx::AxialSGGX rough{};
		rough.sigmaPerp = 0.05f;
		const DirectX::XMFLOAT4 roughPacked = org::clod::sggx::EncodeAxialSGGX(rough);
		const V3 roughView = Normalize({ 0.6, 0.0, 0.8 });
		for (uint32_t k = 0; k < kSggxSamples; ++k) {
			cases.push_back(SggxCase(roughPacked, roughView, rng));
		}
		struct Cell {
			DirectX::XMFLOAT4 packed;
			V3 wi;
			double cosine;
		};
		std::vector<Cell> cells;
		for (const V3 normal : { V3{ 0, 0, 1 }, V3{ 1, 0, 0 }, Normalize({ 1, 2, 3 }) }) {
			for (const float sigma : { 0.0f, 1e-3f, 5e-3f }) {
				for (const double cosine : { 1.0, 0.8, 0.4 }) {
					DirectX::XMFLOAT4 packed = org::clod::sggx::EncodeAxialSGGX(org::clod::sggx::CompressSGGXToAxial(
						org::clod::sggx::SGGXFromNormal({ float(normal.x), float(normal.y), float(normal.z) })));
					packed.z = std::max(packed.z, sigma); // 0: the builder's own.
					V3 t, b;
					Frame(normal, t, b);
					cells.push_back({ packed, normal * cosine + t * std::sqrt(1.0 - cosine * cosine), cosine });
					for (uint32_t k = 0; k < kSggxSamples; ++k) {
						cases.push_back(SggxCase(packed, cells.back().wi, rng));
					}
				}
			}
		}
		const std::vector<Result> results = ClodKernel().Run(cases);
		double statistic, limit;
		report.Control(SggxHistogramOk(results, 0, kSggxSamples, roughPacked, roughView, statistic, limit),
			"sigma 0.05 : 0.5 follows its density: chi^2 %g, limit %g", statistic, limit);
		report.Control(cells[0].packed.z <= 1.1e-4f && cells[0].packed.w > 0.49f, "a cell of one normal packs to sigma 1e-4 : 0.5, got %g : %g",
			cells[0].packed.z, cells[0].packed.w);
		report.ControlOk();
		for (size_t s = 0; s < cells.size(); ++s) {
			const V3 axis = Axis(cells[s].packed);
			std::vector<double> angles;
			for (uint32_t k = 0; k < kSggxSamples; ++k) {
				const V3 m = Vec(results[(s + 1) * kSggxSamples + k]);
				angles.push_back(std::atan2(Length(Cross(m, axis)), std::abs(Dot(m, axis))));
			}
			std::sort(angles.begin(), angles.end());
			const double tilt = cells[s].packed.z / cells[s].packed.w;
			// Head on, the share past tan = t is 1 / (1 + (t / tilt)^2): 95% lie within 4.4 tilts. Ten leave room for a slanted view.
			const double p95 = angles[size_t(kSggxSamples * 0.95)], bound = 10.0 * tilt + 2e-3;
			if (!(p95 <= bound)) {
				report.Bug("pshader-2", "sigma %g : %g seen at cosine %g: 95%% of the normals should lie within %g radians of the cell's, got %g (median %g)",
					cells[s].packed.z, cells[s].packed.w, cells[s].cosine, bound, p95, angles[kSggxSamples / 2]);
			}
		}
	}

	// The transform p -> R S p + t of an assembly part, S uniform (mirrored for some), inverted and applied back.
	void AssemblyCases(Rng& rng, double lo, double hi, uint32_t count, std::vector<Case>& cases) {
		for (uint32_t i = 0; i < count; ++i) {
			const double scale = rng.Log(lo, hi);
			const V3 x = rng.Direction();
			V3 y, z;
			Frame(x, y, z);
			if (rng.Below(3) == 0) {
				z = z * -1.0;
			}
			Case c = Op(4);
			Set(c.a, V3{ x.x, y.x, z.x } * scale, rng.Range(-1, 1));
			Set(c.b, V3{ x.y, y.y, z.y } * scale, rng.Range(-1, 1));
			Set(c.c, V3{ x.z, y.z, z.z } * scale, rng.Range(-1, 1));
			Set(c.d, rng.Direction() * rng.Range(0.5, 2.0), scale);
			cases.push_back(c);
		}
	}
	double AssemblyError(const Case& c, const Result& r) { return Length(Vec(r) - V3{ c.d[0], c.d[1], c.d[2] }); }

	// Mutations caught: the translation not carried through the inverse, the cofactors transposed.
	void Assembly(Report& report) {
		Rng rng(report.seed);
		std::vector<Case> cases;
		AssemblyCases(rng, 1.0, 1.0001, 1, cases);
		AssemblyCases(rng, 0.005, 200.0, 20000 * report.scale, cases);
		const std::vector<Result> results = ClodKernel().Run(cases);
		report.Control(AssemblyError(cases[0], results[0]) < 1e-4, "a rigid transform inverts");
		report.ControlOk();
		for (size_t i = 0; i < cases.size(); ++i) {
			const double bound = 2e-5 * (3.0 + 2.0 / cases[i].d[3]);
			if (!(AssemblyError(cases[i], results[i]) <= bound)) {
				report.Bug("assembly-inverse", "scale %g: a point comes back %g away (bound %g)", cases[i].d[3], AssemblyError(cases[i], results[i]), bound);
			}
		}
	}

	// pshader-5: the same for a part drawn at a thousandth of its units (millimetres in a scene of metres).
	void SmallAssembly(Report& report) {
		Rng rng(report.seed);
		std::vector<Case> cases;
		AssemblyCases(rng, 0.01, 0.0101, 100, cases);
		AssemblyCases(rng, 0.0005, 0.002, 500, cases);
		const std::vector<Result> results = ClodKernel().Run(cases);
		for (size_t i = 0; i < cases.size(); ++i) {
			const double error = AssemblyError(cases[i], results[i]), bound = 2e-5 * (3.0 + 2.0 / cases[i].d[3]);
			if (i < 100) {
				report.Control(error <= bound, "scale 0.01: a point comes back %g away", error);
				if (i == 99) {
					report.ControlOk();
				}
			} else if (!(error <= bound)) {
				report.Bug("pshader-5", "scale %g: expected the point (%g, %g, %g) back, got (%g, %g, %g)", cases[i].d[3], cases[i].d[0], cases[i].d[1],
					cases[i].d[2],
					results[i].F(0), results[i].F(1), results[i].F(2));
			}
		}
	}

	// vsmDepth.hlsli and vsmClipmap.hlsli. Depths come back within a step of a float's 24 bits over the range and never as the cleared or
	// missing value; a face's mips tile its canvas without overlap; masks and wrapped coordinates match counting by hand; the selected clip
	// reaches the position and the one below does not.
	// Mutations caught: a rebase the wrong way round or applied to cleared texels, a mip's origin off by its own size, a mask row shifted
	// by the wrong width, floor in place of ceil for the clip.
	void Vsm(Report& report) {
		Rng rng(report.seed);
		std::vector<Case> cases;
		ClodKernel().Echo(report);

		constexpr uint32_t kDepths = 5000;
		for (uint32_t i = 0; i < kDepths; ++i) {
			Case c = Op(6);
			const double zNear = i < 2 ? 0.0 : rng.Range(-1e4, 1e4), range = i < 2 ? 1000.0 : rng.Log(1.0, 1e6);
			Set(c.a, zNear + range * (i < 4 ? double(i & 1) : rng.Range(-0.2, 1.2)), zNear, range, i < 100 ? 0.0 : rng.Range(-0.3, 0.3) * range);
			cases.push_back(c);
		}
		const size_t mips = cases.size();
		for (uint32_t mip = 0; mip < 8; ++mip) {
			for (uint32_t i = 0; i < 2000; ++i) {
				Case c = Op(7, mip, rng.Below(1u << 24));
				Set(c.a, i < 4 ? double(i & 1) : rng.Unit(), i < 4 ? double(i >> 1) : rng.Unit());
				cases.push_back(c);
			}
		}
		const size_t blocks = cases.size();
		for (uint32_t i = 0; i < 10000; ++i) {
			cases.push_back(Op(8, i < 100 ? 31 : rng.Below(32), i < 50 ? 31 : rng.Below(32), rng.Below(118)));
		}
		const size_t rects = cases.size();
		for (uint32_t bits = 0; bits < 256; ++bits) {
			if ((bits & 3) <= ((bits >> 4) & 3) && ((bits >> 2) & 3) <= ((bits >> 6) & 3)) {
				cases.push_back(Op(9, bits, bits & 1));
			}
		}
		const size_t wraps = cases.size();
		for (uint32_t i = 0; i < 10000; ++i) {
			Case c = Op(10, rng.Below(128), i % 3 ? rng.Below(128) : rng.Next(), i % 50 ? 128 : 0);
			const uint32_t per = rng.Below(2) ? 4 : 8;
			const uint32_t x0 = rng.Below(128 * per), y0 = rng.Below(128 * per);
			const uint32_t x1 = std::min(x0 + rng.Below(3 * per), 128 * per - 1), y1 = std::min(y0 + rng.Below(3 * per), 128 * per - 1);
			Set(c.a, x0, y0, x1, y1);
			Set(c.b, x0 / per + rng.Below(3), y0 / per + rng.Below(3), per);
			cases.push_back(c);
		}
		const size_t clips = cases.size();
		for (uint32_t i = 0; i < 10000; ++i) {
			Case c = Op(11, i < 100 ? rng.Below(2) : 1 + rng.Below(22));
			const double texel = i % 100 == 0 ? 0.0 : rng.Log(1e-4, 0.1);
			const V3 camera = rng.Direction() * rng.Range(0, 1000);
			Set(c.a, camera + rng.Direction() * (i % 7 == 0 ? 0.0 : rng.Log(1e-2, 1e6)), texel);
			Set(c.b, camera, 0.0);
			cases.push_back(c);
		}
		const std::vector<Result> results = ClodKernel().Run(cases);
		report.Control(results[0].U(0) == 0 && results[1].U(0) == 0xFFFFFF00u, "the near plane encodes to 0 and the far one to the largest depth");
		report.ControlOk();

		for (size_t i = 0; i < mips; ++i) {
			const double depth = cases[i].a[0], zNear = cases[i].a[1], range = cases[i].a[2], delta = cases[i].a[3];
			const double step = range * 3e-7 + (std::abs(zNear) + range) * 3e-7;
			const double first = std::clamp(depth, zNear, zNear + range), second = std::clamp(first + delta, zNear, zNear + range);
			if (results[i].U(0) > 0xFFFFFF00u || results[i].U(2) > 0xFFFFFF00u || !(std::abs(results[i].F(1) - first) <= step) ||
				!(std::abs(results[i].F(3) - second) <= 3 * step)) {
				report.Bug("vsm-depth", "near %g range %g: depth %g decodes to %g; moved by %g expected %g, got %g", zNear, range, depth, results[i].F(1),
					delta, second,
					results[i].F(3));
			}
			if (results[i].U(4) != 0xFFFFFFFEu || results[i].U(5) != 0xFFFFFFFFu) {
				report.Bug("vsm-cleared", "cleared and missing texels became %#x and %#x", results[i].U(4), results[i].U(5));
			}
		}
		for (size_t i = mips; i < blocks; ++i) {
			const uint32_t mip = cases[i].op[1], pages = results[i].U(3);
			const Result& r = results[i];
			const bool inside = r.U(0) >= r.U(4) && r.U(1) >= r.U(5) && r.U(0) < r.U(4) + pages && r.U(1) < r.U(5) + pages;
			const double wantX = std::floor(std::min(double(cases[i].a[0]), 0.99999) * pages), gotX = double(r.U(0)) - r.U(4);
			if (pages != 128u >> mip || !inside || r.U(2) != mip || std::abs(gotX - wantX) > 1.0) {
				report.Bug("vsm-local-mip", "mip %u uv (%g, %g): page (%u, %u) of origin (%u, %u) size %u, read back as mip %u", mip, cases[i].a[0],
					cases[i].a[1], r.U(0),
					r.U(1), r.U(4), r.U(5), pages, r.U(2));
			}
			if (r.U(7) != ((cases[i].op[2] & 0xFFFFFFu) | (mip << 24))) {
				report.Bug("vsm-candidate", "slice %u mip %u came back %#x", cases[i].op[2], mip, r.U(7));
			}
		}
		for (size_t i = blocks; i < rects; ++i) {
			const Result& r = results[i];
			const uint32_t page = r.U(5) / r.U(6) * r.U(7) + r.U(4) / r.U(6);
			if (r.U(0) != cases[i].op[1] || r.U(1) != cases[i].op[2] || r.U(2) != cases[i].op[3]) {
				report.Bug("vsm-block", "block (%u, %u) of slice %u came back (%u, %u) of %u", cases[i].op[1], cases[i].op[2], cases[i].op[3], r.U(0), r.U(1),
					r.U(2));
			}
			if (page != cases[i].op[1] || r.U(4) % r.U(6) != cases[i].op[2] || r.U(5) % r.U(6) != cases[i].op[3]) {
				report.Bug("vsm-atlas", "page %u texel (%u, %u) is at (%u, %u)", cases[i].op[1], cases[i].op[2], cases[i].op[3], r.U(4), r.U(5));
			}
		}
		for (size_t i = rects; i < wraps; ++i) {
			const uint32_t bits = cases[i].op[1], x0 = bits & 3, y0 = (bits >> 2) & 3, x1 = (bits >> 4) & 3, y1 = (bits >> 6) & 3;
			uint32_t mask = 0;
			for (uint32_t y = y0; y <= y1; ++y) {
				for (uint32_t x = x0; x <= x1; ++x) {
					mask |= 1u << (y * 4 + x);
				}
			}
			const Result& r = results[i];
			if (r.U(0) != x0 || r.U(1) != y0 || r.U(2) != x1 || r.U(3) != y1 || r.U(4) != (bits & 1) || r.U(5) != mask || r.U(6) != bits || r.U(7) != mask) {
				report.Bug("vsm-rect", "rect %#x: expected mask %#x, got %#x with bounds %#x and page mask %#x", bits, mask, r.U(5), r.U(6), r.U(7));
			}
		}
		for (size_t i = wraps; i < clips; ++i) {
			const Case& c = cases[i];
			const int64_t resolution = c.op[3];
			const int64_t want = resolution ? ((int64_t(c.op[1]) - int64_t(c.op[2])) % resolution + resolution) % resolution : 0;
			if (results[i].U(0) != uint32_t(want)) {
				report.Bug("vsm-wrap", "page %u offset %u of %u: expected %lld, got %u", c.op[1], c.op[2], c.op[3], static_cast<long long>(want),
					results[i].U(0));
			}
			const uint32_t per = uint32_t(c.b[2]);
			uint64_t mask = 0;
			for (uint32_t y = 0; y < per; ++y) {
				for (uint32_t x = 0; x < per; ++x) {
					const double gx = double(c.b[0]) * per + x, gy = double(c.b[1]) * per + y;
					if (gx >= c.a[0] && gx <= c.a[2] && gy >= c.a[1] && gy <= c.a[3]) {
						mask |= 1ull << (y * per + x);
					}
				}
			}
			const uint64_t got = uint64_t(results[i].U(3)) << 32 | results[i].U(2);
			if (got != mask) {
				report.Bug("vsm-receiver-mask", "%u subpages, rect (%g, %g)-(%g, %g), page (%g, %g): expected %#llx, got %#llx", per, c.a[0], c.a[1], c.a[2],
					c.a[3], c.b[0],
					c.b[1], static_cast<unsigned long long>(mask), static_cast<unsigned long long>(got));
			}
		}
		for (size_t i = clips; i < cases.size(); ++i) {
			const Case& c = cases[i];
			const uint32_t count = c.op[1], selected = results[i].U(1);
			if (!std::isfinite(results[i].F(0)) || !std::isfinite(results[i].F(2)) || selected > (count ? count - 1 : 0)) {
				report.Bug("vsm-clip-range", "clip %u of %u, level %g, texel %g", selected, count, results[i].F(0), results[i].F(2));
				continue;
			}
			if (count == 0 || c.a[3] == 0.0f) {
				continue;
			}
			const double distance = Length(V3{ c.a[0], c.a[1], c.a[2] } - V3{ c.b[0], c.b[1], c.b[2] });
			// Half a clip's width less the page the snapping can lose on each side.
			const auto reach = [&](uint32_t clip) { return 0.5 * c.a[3] * results[i].U(3) * (126.0 / 128.0) * std::exp2(double(clip)); };
			if ((selected + 1 < count && distance > reach(selected) * 1.0001) || (selected > 0 && distance < reach(selected - 1) * 0.9999)) {
				report.Bug("vsm-clip", "distance %g with clip 0 texels of %g: clip %u reaches %g", distance, c.a[3], selected, reach(selected));
			}
		}
	}

	// ----- The sphere occlusion test

	constexpr uint32_t kHzb = 128, kHzbMips = 8;
	using Pyramid = std::vector<std::vector<float>>; // mip 0 first

	Pyramid BuildPyramid(std::vector<float> top) {
		Pyramid mips = { std::move(top) };
		for (uint32_t size = kHzb / 2; size > 0; size /= 2) {
			const std::vector<float>& above = mips.back();
			std::vector<float> mip(size * size);
			for (uint32_t y = 0; y < size; ++y) {
				for (uint32_t x = 0; x < size; ++x) {
					const uint32_t w = size * 2;
					mip[y * size + x] = std::max({ above[2 * y * w + 2 * x], above[2 * y * w + 2 * x + 1], above[(2 * y + 1) * w + 2 * x],
						above[(2 * y + 1) * w + 2 * x + 1] });
				}
			}
			mips.push_back(std::move(mip));
		}
		return mips;
	}

	// SlabGpuHarness's RunOnGpu with depth pyramids at the heap's first indices.
	std::vector<Result> RunOcclusion(const std::vector<Case>& cases, const std::vector<Pyramid>& pyramids) {
		static const Kernel kernel(PSHADER_CLOD_SHADER, { L"PSHADER_OCCLUSION=1", L"PSHADER_HZB_SIZE=128", L"PSHADER_HZB_MIPS=8" });
		bool isWarp = false;
		ID3D12Device* const device = slab_gpu_test::TestDevice(isWarp);

		D3D12_ROOT_PARAMETER1 parameters[3]{};
		parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
		parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
		parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		parameters[2].Constants = { 0, 9, 1 };
		D3D12_VERSIONED_ROOT_SIGNATURE_DESC rootDesc{};
		rootDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
		D3D12_STATIC_SAMPLER_DESC pointClamp{}; // g_pointClamp (cbuffers.hlsli)
		pointClamp.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
		pointClamp.AddressU = pointClamp.AddressV = pointClamp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		pointClamp.MaxLOD = D3D12_FLOAT32_MAX;
		rootDesc.Desc_1_1 = { 3, parameters, 1, &pointClamp, D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED };
		ComPtr<ID3DBlob> rootBlob, rootErrors;
		Check(D3D12SerializeVersionedRootSignature(&rootDesc, &rootBlob, &rootErrors), "root signature");
		ComPtr<ID3D12RootSignature> root;
		Check(device->CreateRootSignature(0, rootBlob->GetBufferPointer(), rootBlob->GetBufferSize(), IID_PPV_ARGS(&root)), "root");
		D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
		psoDesc.pRootSignature = root.Get();
		psoDesc.CS = { kernel.dxil.data(), kernel.dxil.size() };
		ComPtr<ID3D12PipelineState> pso;
		Check(device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&pso)), "pipeline");

		ID3D12CommandQueue* const queue = slab_gpu_test::TestQueue(device);
		ComPtr<ID3D12CommandAllocator> allocator;
		Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&allocator)), "allocator");
		ComPtr<ID3D12GraphicsCommandList> list;
		Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, allocator.Get(), pso.Get(), IID_PPV_ARGS(&list)), "list");

		std::vector<ComPtr<ID3D12Resource>> keep;
		D3D12_DESCRIPTOR_HEAP_DESC heapDesc{ D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, UINT(pyramids.size()), D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
		ComPtr<ID3D12DescriptorHeap> heap;
		Check(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&heap)), "descriptor heap");
		D3D12_CPU_DESCRIPTOR_HANDLE slot = heap->GetCPUDescriptorHandleForHeapStart();
		const UINT increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		const auto transition = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
			D3D12_RESOURCE_BARRIER barrier{};
			barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			barrier.Transition.pResource = resource;
			barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			barrier.Transition.StateBefore = before;
			barrier.Transition.StateAfter = after;
			list->ResourceBarrier(1, &barrier);
		};
		for (const Pyramid& pyramid : pyramids) {
			D3D12_RESOURCE_DESC desc{};
			desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
			desc.Width = kHzb;
			desc.Height = kHzb;
			desc.DepthOrArraySize = 1;
			desc.MipLevels = kHzbMips;
			desc.Format = DXGI_FORMAT_R32_FLOAT;
			desc.SampleDesc.Count = 1;
			D3D12_HEAP_PROPERTIES properties{};
			properties.Type = D3D12_HEAP_TYPE_DEFAULT;
			ComPtr<ID3D12Resource> texture;
			Check(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture)),
				"pyramid");
			D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprints[kHzbMips]{};
			UINT64 bytes = 0;
			device->GetCopyableFootprints(&desc, 0, kHzbMips, 0, footprints, nullptr, nullptr, &bytes);
			auto upload = slab_gpu_test::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, size_t(bytes), D3D12_RESOURCE_STATE_GENERIC_READ);
			uint8_t* mapped = nullptr;
			Check(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped)), "map pyramid");
			for (uint32_t mip = 0; mip < kHzbMips; ++mip) {
				const uint32_t size = kHzb >> mip;
				for (uint32_t y = 0; y < size; ++y) {
					std::memcpy(mapped + footprints[mip].Offset + size_t(y) * footprints[mip].Footprint.RowPitch, pyramid[mip].data() + size_t(y) * size,
						size * sizeof(float));
				}
			}
			upload->Unmap(0, nullptr);
			for (uint32_t mip = 0; mip < kHzbMips; ++mip) {
				D3D12_TEXTURE_COPY_LOCATION to{}, from{};
				to.pResource = texture.Get();
				to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
				to.SubresourceIndex = mip;
				from.pResource = upload.Get();
				from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
				from.PlacedFootprint = footprints[mip];
				list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
			}
			transition(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
			device->CreateShaderResourceView(texture.Get(), nullptr, slot);
			slot.ptr += increment;
			keep.push_back(texture);
			keep.push_back(upload);
		}

		const size_t inputBytes = cases.size() * sizeof(Case), outputBytes = cases.size() * sizeof(Result);
		auto input = slab_gpu_test::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, inputBytes, D3D12_RESOURCE_STATE_GENERIC_READ);
		void* mapped = nullptr;
		Check(input->Map(0, nullptr, &mapped), "map cases");
		std::memcpy(mapped, cases.data(), inputBytes);
		input->Unmap(0, nullptr);
		auto output = slab_gpu_test::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, outputBytes, D3D12_RESOURCE_STATE_COMMON,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		auto readback = slab_gpu_test::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, outputBytes, D3D12_RESOURCE_STATE_COPY_DEST);
		transition(output.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		ID3D12DescriptorHeap* heaps[] = { heap.Get() };
		list->SetDescriptorHeaps(1, heaps);
		list->SetComputeRootSignature(root.Get());
		list->SetComputeRootShaderResourceView(0, input->GetGPUVirtualAddress());
		list->SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
		list->SetComputeRoot32BitConstant(2, UINT(inputBytes), 0);
		list->Dispatch(UINT((cases.size() + 63) / 64), 1, 1);
		transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
		list->CopyResource(readback.Get(), output.Get());
		Check(list->Close(), "close");
		ID3D12CommandList* lists[] = { list.Get() };
		queue->ExecuteCommandLists(1, lists);
		ComPtr<ID3D12Fence> fence;
		Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
		Check(queue->Signal(fence.Get(), 1), "signal");
		Check(fence->SetEventOnCompletion(1, nullptr), "wait");
		Check(device->GetDeviceRemovedReason(), "device");
		std::vector<Result> results(cases.size());
		Check(readback->Map(0, nullptr, &mapped), "map results");
		std::memcpy(results.data(), mapped, outputBytes);
		readback->Unmap(0, nullptr);
		return results;
	}

	// The first pixel whose centre ray meets the sphere in front of what the depth buffer holds there; the camera looks down -z with a 90
	// degree square view, and depth is -z.
	bool VisiblePixel(const std::vector<float>& depth, V3 centre, double radius, uint32_t& px, uint32_t& py, double& hit) {
		for (py = 0; py < kHzb; ++py) {
			for (px = 0; px < kHzb; ++px) {
				const V3 ray{ (px + 0.5) * 2.0 / kHzb - 1.0, 1.0 - (py + 0.5) * 2.0 / kHzb, -1.0 };
				const double a = Dot(ray, ray), b = Dot(ray, centre), c = Dot(centre, centre) - radius * radius, d = b * b - a * c;
				if (d <= 0.0) {
					continue;
				}
				hit = (b - std::sqrt(d)) / a; // Along a ray of z -1 the parameter is the depth.
				if (hit > 0.0 && hit < depth[py * kHzb + px] * 0.999) {
					return true;
				}
			}
		}
		return false;
	}

	// pshader-1: a sphere is culled only when the pyramid hides all of it, in each of the test's four forms, whose extents are the angles of the
	// sphere's tangents [left, bottom, right, top]. The reference casts every pixel's ray at the culled spheres.
	// Controls: spheres on the view's vertical plane, whole on the screen, are never culled wrongly; a full occluder culls every one of them
	// and an empty depth buffer none.
	void Occlusion(Report& report) {
		Rng rng(report.seed);
		constexpr float kOccluder = 1.0f, kFar = 1e6f;
		std::vector<std::vector<float>> depths = { std::vector<float>(kHzb * kHzb, kOccluder), std::vector<float>(kHzb * kHzb, kFar) };
		for (int scene = 0; scene < 10; ++scene) {
			// A wall with gaps the height of the screen.
			std::vector<float> depth(kHzb * kHzb, kOccluder);
			for (int gap = 0; gap < 2; ++gap) {
				const uint32_t x0 = 16 + rng.Below(80), width = 4 + rng.Below(16);
				for (uint32_t y = 0; y < kHzb; ++y) {
					for (uint32_t x = x0; x < x0 + width; ++x) {
						depth[y * kHzb + x] = kFar;
					}
				}
			}
			depths.push_back(std::move(depth));
		}
		std::vector<Pyramid> pyramids;
		for (const auto& depth : depths) {
			pyramids.push_back(BuildPyramid(depth));
		}
		std::vector<Case> cases;
		std::vector<int> kinds;
		const auto add = [&](int kind, V3 centre, double radius, uint32_t scene) {
			Case c = Op(1, scene);
			Set(c.a, centre, radius);
			cases.push_back(c);
			kinds.push_back(kind);
		};
		for (uint32_t i = 0; i < 4000 * report.scale; ++i) {
			// Controls: on the vertical plane, inside the view.
			const double z = rng.Range(6.0, 20.0), radius = z * rng.Range(0.02, 0.25), y = z * rng.Range(-0.5, 0.5);
			add(0, { 0.0, y, -z }, radius, i % 3 == 0 ? 0 : i % 3 == 1 ? 1 : 2 + rng.Below(10));
		}
		for (uint32_t i = 0; i < 8000 * report.scale; ++i) {
			// Whole on the screen, anywhere: a perspective sphere is wider than tall away from that plane.
			const double z = rng.Range(6.0, 20.0), radius = z * rng.Range(0.02, 0.25);
			add(1, { z * rng.Range(-0.55, 0.55), z * rng.Range(-0.55, 0.55), -z }, radius, 2 + rng.Below(10));
		}
		while (cases.size() < 20000 * report.scale) {
			// Rising 1 to 6 pixels over the bottom edge, or hanging as far below the top one.
			const double distance = rng.Range(8.0, 20.0), sine = rng.Range(0.1, 0.4);
			const double edge = std::atan(-1.0 + rng.Range(1.0, 6.0) * 2.0 / kHzb), centre = edge - std::asin(sine);
			const V3 at{ distance * rng.Range(-0.2, 0.2), distance * std::sin(centre) * (rng.Below(2) ? 1.0 : -1.0), -distance * std::cos(centre) };
			if (-at.z > 1.2 * distance * sine) {
				add(2, at, distance * sine, 2 + rng.Below(10));
			}
		}
		const std::vector<Result> results = RunOcclusion(cases, pyramids);
		int culled[3] = {}, wrong[3] = {};
		for (int pass = 0; pass < 2; ++pass) { // The controls first.
			for (size_t i = 0; i < cases.size(); ++i) {
				const int kind = kinds[i];
				if ((kind == 0) != (pass == 0)) {
					continue;
				}
				const uint32_t scene = cases[i].op[1];
				const V3 centre{ cases[i].a[0], cases[i].a[1], cases[i].a[2] };
				const double radius = cases[i].a[3];
				const double depth = -centre.z;
				const double x = std::atan2(centre.x, depth), y = std::atan2(centre.y, depth);
				const double dx = std::asin(radius / std::hypot(centre.x, depth)), dy = std::asin(radius / std::hypot(centre.y, depth));
				const double angles[4] = { x - dx, y - dy, x + dx, y + dy };
				for (int edge = 0; edge < 4; ++edge) {
					if (!(std::abs(std::atan(double(results[i].F(4 + edge))) - angles[edge]) < 1e-4)) {
						report.Bug("sphere-extents", "sphere (%g, %g, %g) radius %g: edge %d expected at %g, got %g", centre.x, centre.y, centre.z, radius, edge,
							std::tan(angles[edge]), results[i].F(4 + edge));
					}
				}
				uint32_t forms = 0; // A bit for each form that culls.
				for (int form = 0; form < 4; ++form) {
					forms |= results[i].U(form) != 0 ? 1u << form : 0u;
				}
				if (scene < 2) {
					report.Control(forms == (scene == 0 ? 15u : 0u), "a sphere behind a full wall is culled, one before an empty depth buffer is not (case %zu)", i);
				}
				if (forms == 0) {
					continue;
				}
				++culled[kind];
				uint32_t px, py;
				double hit;
				if (!VisiblePixel(depths[scene], centre, radius, px, py, hit)) {
					continue;
				}
				++wrong[kind];
				report.Control(kind != 0, "a sphere on the vertical plane is culled only when hidden (case %zu)", i);
				report.Bug("pshader-1", "%s sphere (%g, %g, %g) radius %g is culled (forms %x), but pixel (%u, %u) sees it at depth %g through a gap of the wall",
					kind == 1 ? "an on-screen" : "a clipped", centre.x, centre.y, centre.z, radius, forms, px, py, hit);
			}
			if (pass == 0) {
				report.Control(culled[0] > 100, "some controls are culled");
				report.ControlOk();
			}
		}
		std::printf("wrongly culled of culled: on-screen %d of %d, clipped %d of %d\n", wrong[1], culled[1], wrong[2], culled[2]);
	}

} // namespace

int main(int argc, char** argv) {
	return Main(argc, argv, { { "pshader-1", Occlusion }, { "pshader-2", FlatVoxel }, { "pshader-5", SmallAssembly }, { "packing", Packing }, { "bary", Bary },
		{ "sggx", Sggx }, { "assembly", Assembly }, { "vsm", Vsm } });
}
