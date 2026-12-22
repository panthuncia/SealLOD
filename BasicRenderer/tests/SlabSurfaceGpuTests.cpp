// SlabSurfaceGpuTests (docs/material/Slab_Implementation_Plan.md P4.0): slabSurface.hlsli on WARP against SlabCore's
// SlabSurfaceModel, over the same tables (the baked ones the renderer uploads, org::materials::slab::BakedSlabTables, checked against a
// fresh org::materials::slab::BuildSlabTables), so the two differ only by float32. Every entry point is
// compared: Evaluate, DirectionalAlbedo, Sample (direction, then the CPU's pdf and value at the GPU's direction), Pdf,
// Emission and the guide. Surfaces: the CPU tests' dielectric, metals, EON, varnished metal, velvet and fuzz over the
// varnished metal (nested covers), a two-closure mix with distinct normals, a near-mirror dielectric at the roughness
// floor, and glinted metals and a glinted varnish base (the Glint extension, P5b.2) at sparse to dense levels. Lights cover the whole sphere, so zero responses
// below each closure's horizon are checked too.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <execution>
#include <numeric>
#include <string>
#include <vector>

#include <ORGMaterials/Slab/SlabSurface.h>
#include "SlabGpuHarness.h"

using namespace org::materials::slab;
using namespace slab_gpu_test;

namespace {

	// Mirrors SurfaceCase in tests/data/slab_surface_test.hlsl.
	struct SurfaceCase {
		float l[4];
		float v[4];
		float u[4];
		int32_t header[4];
		float closureData[kSurfaceMaxClosures * 5][4]; // p0 p1 p2 (normal, weight) (kind, cover)
		float coverData[kSurfaceMaxCovers * 5][4];     // p0 p1 p2 (normal, coverage) (kind, weight, parent)
		float extensionData[4][4];                     // p0 p1 p2 (kind, closure, count, strength)
		float emission[4];
	};
	static_assert(sizeof(SurfaceCase) == 16 * (9 + 5 * kSurfaceMaxClosures + 5 * kSurfaceMaxCovers));

	SlabParameters Params(Vec3 diffuse, Vec3 f0, double roughness, double sigma = 0.0) {
		SlabParameters p;
		p.diffuseAlbedo = diffuse;
		p.f0 = f0;
		p.f90 = Splat(1.0);
		p.roughness = roughness;
		p.diffuseRoughness = sigma;
		return p;
	}

	EvaluatedSurface Single(const SlabParameters& p, Vec3 n = { 0.0, 0.0, 1.0 }) {
		EvaluatedSurface s;
		s.closures.push_back(MakeSlabClosure(p, Normalize(n), 1.0, kSurfaceNoCover));
		return s;
	}

	// SlabSurfaceTests' varnished metal: gold under a tinted cover with its own normal, plus the cover's reflection.
	EvaluatedSurface Varnished(double coverage) {
		EvaluatedSurface s;
		const Vec3 coverNormal = Normalize({ -0.05, 0.1, 1.0 });
		DielectricCoverParameters cover;
		cover.transmittance = { 0.95, 0.8, 0.55 };
		cover.f0 = Splat(0.04);
		cover.roughness = 0.3;
		s.covers.push_back(MakeDielectricCover(cover, coverage, coverNormal));
		s.closures.push_back(MakeSlabClosure(Params(Splat(0.0), { 1.0, 0.78, 0.34 }, 0.35), Normalize({ 0.15, -0.05, 1.0 }), 1.0, 0));
		s.closures.push_back(MakeSlabClosure(Params(Splat(0.0), Splat(0.04), 0.3), coverNormal, coverage, kSurfaceNoCover));
		s.emission = { 0.2, 0.1, 0.05 };
		s.emissionCover = 0;
		return s;
	}

	// Two uncovered closures with distinct normals and partial weights: a plastic and a metal blended by a mask.
	EvaluatedSurface TwoClosureMix() {
		EvaluatedSurface s;
		s.closures.push_back(MakeSlabClosure(Params({ 0.2, 0.5, 0.7 }, Splat(0.04), 0.6, 0.5), Normalize({ -0.2, 0.1, 1.0 }), 0.6, kSurfaceNoCover));
		s.closures.push_back(MakeSlabClosure(Params(Splat(0.0), { 0.95, 0.64, 0.54 }, 0.2), Normalize({ 0.1, 0.25, 1.0 }), 0.4, kSurfaceNoCover));
		s.emission = { 0.3, 0.6, 0.9 };
		return s;
	}

	// SlabSurfaceTests' velvet: a fuzz cover and the fuzz's sheen over a dielectric.
	EvaluatedSurface Velvet(double w, double fuzzRoughness) {
		EvaluatedSurface s;
		const Vec3 n = Normalize({ 0.1, 0.05, 1.0 });
		const FuzzParameters fuzz{ { 0.9, 0.55, 0.6 }, fuzzRoughness };
		s.covers.push_back(MakeFuzzCover(fuzz, w, n));
		s.closures.push_back(MakeSlabClosure(Params({ 0.5, 0.08, 0.12 }, Splat(0.04), 0.6, 0.3), n, 1.0, 0));
		s.closures.push_back(MakeFuzzClosure(fuzz, n, w, kSurfaceNoCover));
		s.emission = { 0.05, 0.1, 0.2 };
		s.emissionCover = 0;
		return s;
	}

	// SlabSurfaceTests' fuzz over a coat over a metal: nested covers, three closures.
	EvaluatedSurface FuzzOverVarnish(double fuzzWeight, double coatWeight) {
		EvaluatedSurface s;
		const Vec3 coatNormal = Normalize({ -0.05, 0.1, 1.0 });
		const FuzzParameters fuzz{ { 0.8, 0.8, 0.95 }, 0.4 };
		DielectricCoverParameters coat;
		coat.transmittance = { 0.95, 0.8, 0.55 };
		coat.f0 = Splat(0.04);
		coat.roughness = 0.3;
		s.covers.push_back(MakeFuzzCover(fuzz, fuzzWeight, coatNormal));
		s.covers.push_back(MakeDielectricCover(coat, coatWeight, coatNormal, 1.0, 0));
		s.closures.push_back(MakeSlabClosure(Params(Splat(0.0), { 1.0, 0.78, 0.34 }, 0.35), Normalize({ 0.15, -0.05, 1.0 }), 1.0, 1));
		s.closures.push_back(MakeSlabClosure(Params(Splat(0.0), Splat(0.04), 0.3), coatNormal, coatWeight, 0));
		s.closures.push_back(MakeFuzzClosure(fuzz, coatNormal, fuzzWeight, kSurfaceNoCover));
		s.emission = { 0.2, 0.1, 0.05 };
		s.emissionCover = 1;
		return s;
	}

	// A glint context at a chosen level and blend (SlabGlintTests' Context), at a fixed position.
	GlintContext Glint(uint32_t level, double blend, double sigma, double microRoughness, uint32_t seed) {
		GlintContext c;
		c.level = level;
		c.blend = blend;
		c.sigma = { sigma * sigma, 0.3 * sigma * sigma, 0.8 * sigma * sigma };
		c.microRoughness = microRoughness;
		c.cell = { (seed * 7919u) % kGlintPeriodCells, (seed * 104729u + 13u) % kGlintPeriodCells };
		c.fraction = { 0.37, 0.81 };
		return c;
	}

	EvaluatedSurface Glinted(EvaluatedSurface s, const GlintContext& g, uint32_t closure) {
		s.extensions.push_back(MakeGlintExtension(g, closure));
		return s;
	}

	struct NamedSurface {
		std::string name;
		EvaluatedSurface surface;
	};

	std::vector<NamedSurface> Surfaces() {
		return {
			{ "dielectric", Single(Params({ 0.6, 0.3, 0.2 }, Splat(0.04), 0.4)) },
			{ "rough metal", Single(Params(Splat(0.0), { 0.95, 0.64, 0.54 }, 0.7)) },
			{ "smooth metal", Single(Params(Splat(0.0), { 0.91, 0.92, 0.92 }, 0.15)) },
			{ "near mirror", Single(Params({ 0.1, 0.1, 0.1 }, Splat(0.04), 0.06)) },
			{ "eon", Single(Params({ 0.8, 0.7, 0.5 }, Splat(0.04), 0.6, 0.8), { 0.2, 0.1, 1.0 }) },
			{ "varnished 0.7", Varnished(0.7) },
			{ "varnished 1", Varnished(1.0) },
			{ "two-closure mix", TwoClosureMix() },
			{ "velvet", Velvet(0.8, 0.5) },
			{ "velvet low roughness", Velvet(1.0, 0.08) },
			{ "fuzz over varnish", FuzzOverVarnish(0.7, 0.9) },
			{ "glinted metal", Glinted(Single(Params(Splat(0.0), { 0.95, 0.64, 0.54 }, 0.45)), Glint(2, 0.4, 0.15, 0.08, 1), 0) },
			{ "glinted metal sparse", Glinted(Single(Params(Splat(0.0), { 0.91, 0.92, 0.92 }, 0.6)), Glint(0, 0.0, 0.05, 0.03, 2), 0) },
			{ "glinted metal dense", Glinted(Single(Params(Splat(0.0), { 0.91, 0.92, 0.92 }, 0.3)), Glint(9, 0.6, 0.2, 0.02, 3), 0) },
			{ "glinted varnish", Glinted(Varnished(0.7), Glint(3, 0.25, 0.12, 0.05, 4), 0) },
		};
	}

	void Put(float* out, Vec3 a, double w) {
		out[0] = float(a.x);
		out[1] = float(a.y);
		out[2] = float(a.z);
		out[3] = float(w);
	}

	Vec3 Get(const float* in) { return { double(in[0]), double(in[1]), double(in[2]) }; }

	// A kind payload's three float4 rows, as the GPU holds them.
	void PutPayload(float (*rows)[4], const KindPayload& p) {
		for (size_t i = 0; i < p.size(); ++i) rows[i / 4][i % 4] = float(p[i]);
	}

	KindPayload GetPayload(const float (*rows)[4]) {
		KindPayload p{};
		for (size_t i = 0; i < p.size(); ++i) p[i] = double(rows[i / 4][i % 4]);
		return p;
	}

	void Flatten(const EvaluatedSurface& s, SurfaceCase& c) {
		Require(s.closures.size() <= kSurfaceMaxClosures && s.covers.size() <= kSurfaceMaxCovers, "surface exceeds slabSurface.hlsli's capacities");
		c.header[0] = int32_t(s.closures.size());
		c.header[1] = int32_t(s.covers.size());
		c.header[2] = s.emissionCover;
		for (size_t i = 0; i < s.closures.size(); ++i) {
			const SurfaceClosure& closure = s.closures[i];
			PutPayload(&c.closureData[i * 5], closure.payload);
			Put(c.closureData[i * 5 + 3], closure.normal, closure.weight);
			Put(c.closureData[i * 5 + 4], { double(closure.kind), double(closure.cover), 0.0 }, 0.0);
		}
		for (size_t k = 0; k < s.covers.size(); ++k) {
			const SurfaceCover& cover = s.covers[k];
			PutPayload(&c.coverData[k * 5], cover.payload);
			Put(c.coverData[k * 5 + 3], cover.normal, cover.coverage);
			Put(c.coverData[k * 5 + 4], { double(cover.kind), cover.weight, double(cover.parent) }, 0.0);
		}
		for (const SurfaceExtension& d : s.extensions) {
			PutPayload(&c.extensionData[0], d.payload);
			Put(c.extensionData[3], { double(d.kind), double(d.closure), double(s.extensions.size()) }, d.strength);
		}
		Put(c.emission, s.emission, 0.0);
	}

	// The surface as the GPU receives it: every value rounded to float32, so both sides start from identical inputs.
	EvaluatedSurface Unflatten(const SurfaceCase& c) {
		EvaluatedSurface s;
		for (int32_t i = 0; i < c.header[0]; ++i) {
			SurfaceClosure closure;
			closure.payload = GetPayload(&c.closureData[i * 5]);
			closure.normal = Get(c.closureData[i * 5 + 3]);
			closure.weight = c.closureData[i * 5 + 3][3];
			closure.kind = ClosureKind(uint32_t(c.closureData[i * 5 + 4][0]));
			closure.cover = int(c.closureData[i * 5 + 4][1]);
			s.closures.push_back(closure);
		}
		for (int32_t k = 0; k < c.header[1]; ++k) {
			SurfaceCover cover;
			cover.payload = GetPayload(&c.coverData[k * 5]);
			cover.normal = Get(c.coverData[k * 5 + 3]);
			cover.coverage = c.coverData[k * 5 + 3][3];
			cover.kind = CoverKind(uint32_t(c.coverData[k * 5 + 4][0]));
			cover.weight = c.coverData[k * 5 + 4][1];
			cover.parent = int(c.coverData[k * 5 + 4][2]);
			s.covers.push_back(cover);
		}
		if (c.extensionData[3][2] > 0.0f) {
			SurfaceExtension d;
			d.payload = GetPayload(&c.extensionData[0]);
			d.kind = ExtensionKind(uint32_t(c.extensionData[3][0]));
			d.closure = uint32_t(c.extensionData[3][1]);
			d.strength = c.extensionData[3][3];
			s.extensions.push_back(d);
		}
		s.emission = Get(c.emission);
		s.emissionCover = c.header[2];
		return s;
	}

	double Frac(double x) { return x - std::floor(x); }

	// Relative error of a GPU triple against the CPU's, scaled by the CPU's largest channel plus an absolute floor.
	double TripleError(const float* gpu, Vec3 ref, double floor) {
		const double r[3] = { ref.x, ref.y, ref.z };
		const double scale = (std::max)({ std::abs(ref.x), std::abs(ref.y), std::abs(ref.z) }) + floor;
		double worst = 0.0;
		for (int ch = 0; ch < 3; ++ch) {
			if (!std::isfinite(gpu[ch])) return 1.0e30;
			worst = (std::max)(worst, std::abs(double(gpu[ch]) - r[ch]) / scale);
		}
		return worst;
	}

	double ScalarError(float gpu, double ref, double floor) {
		if (!std::isfinite(gpu)) return 1.0e30;
		return std::abs(double(gpu) - ref) / (std::abs(ref) + floor);
	}

	// One compared quantity: its worst error, where, and its tolerance.
	struct Metric {
		const char* name;
		double tolerance;
		double worst = 0.0;
		size_t worstCase = 0;
		size_t failures = 0;
	};

} // namespace

int main() {
	try {
		const std::vector<NamedSurface> surfaces = Surfaces();
		std::vector<SurfaceCase> cases;
		std::vector<std::string> labels;
		std::vector<Vec3> views;
		for (double theta : { 0.05, 0.5, 1.0, 1.35, 1.5 }) views.push_back(DirectionFromAngles(theta, 2.4 * theta + 0.3));
		std::vector<Vec3> lights;
		for (int t = 0; t < 8; ++t) {
			for (int p = 0; p < 6; ++p) lights.push_back(DirectionFromAngles((double(t) + 0.5) / 8.0 * 0.62 * kPi, (double(p) + 0.25 * t) / 6.0 * 2.0 * kPi));
		}
		lights.push_back(DirectionFromAngles(0.75 * kPi, 1.0)); // below every horizon
		for (const NamedSurface& named : surfaces) {
			SurfaceCase base{};
			Flatten(named.surface, base);
			for (size_t vi = 0; vi < views.size(); ++vi) {
				for (size_t li = 0; li < lights.size(); ++li) {
					SurfaceCase c = base;
					Put(c.l, lights[li], 0.0);
					Put(c.v, views[vi], 0.0);
					// The R2 sequence for u.xy and the golden ratio for the lobe coordinate.
					const double n = double(cases.size()) + 1.0;
					Put(c.u, { Frac(n * 0.7548776662466927), Frac(n * 0.5698402909980532), Frac(n * 0.6180339887498949 + 0.5) }, 0.0);
					cases.push_back(c);
					labels.push_back(named.name + " view " + std::to_string(vi) + " light " + std::to_string(li));
				}
			}
		}

		// The GPU and the CPU model read the baked tables the renderer uploads; they must equal a fresh build.
		const SlabTables& tables = BakedSlabTables();
		{
			const SlabTables fresh = BuildSlabTables();
			double worst = 0.0;
			for (size_t i = 0; i < fresh.ggx.size(); ++i) {
				worst = (std::max)({ worst, double(std::abs(fresh.ggx[i][0] - tables.ggx[i][0])), double(std::abs(fresh.ggx[i][1] - tables.ggx[i][1])) });
			}
			for (size_t i = 0; i < fresh.ggxF82.size(); ++i) worst = (std::max)(worst, double(std::abs(fresh.ggxF82[i] - tables.ggxF82[i])));
			for (size_t i = 0; i < fresh.fon.size(); ++i) worst = (std::max)(worst, double(std::abs(fresh.fon[i] - tables.fon[i])));
			for (size_t i = 0; i < fresh.average.size(); ++i) {
				for (int c = 0; c < 2; ++c) worst = (std::max)(worst, double(std::abs(fresh.average[i][c] - tables.average[i][c])));
			}
			std::printf("baked tables vs a fresh build: worst %.3g\n", worst);
			Require(worst <= 1.0e-6, "SlabCore/src/SlabTablesBaked.inc is stale: run SlabTablesBake <path to it>");
		}
		uint32_t instructions = 0;
		const auto shader = CompileComputeShader(SLAB_SURFACE_TEST_SHADER, SLAB_GPU_TEST_INCLUDE_DIR, {}, &instructions);
		const std::vector<uint8_t> bytes = RunOnGpu(shader, { Bytes(cases), Bytes(tables.ggx), Bytes(tables.fon), Bytes(tables.average), Bytes(tables.fuzz) },
			cases.size() * 8 * sizeof(float) * 4, static_cast<uint32_t>((cases.size() + 63) / 64));
		std::vector<float> gpu(cases.size() * 32);
		std::memcpy(gpu.data(), bytes.data(), bytes.size());

		// Tolerances: float32 against double over identical tables, set from the measured worst errors (2026-12-07: evaluate
		// 1.4e-6, albedo 1.9e-7, sample direction 5.6e-5, sample pdf 5.2e-5, sample value 5.4e-6, pdf 8.7e-7, emission 7.3e-8,
		// guide 5.1e-5) with 3-10x margin; responses near zero are judged against an absolute floor. Glinted cases (P5b.2) add
		// their conditioning allowance (Conditioning below); with it, 2026-12-08: evaluate 4.9e-6, sample value 3.1e-5,
		// modulation 1.5e-5 (the glinted metal: float noise near grazing half vectors). OP9.3b: evaluate 1.83e-5 at the smooth
		// metal's grazing view, where the compensation lobe is (1 - Ess(mu_l)) (1 - Ess(mu_v)) / (1 - Ess_avg), small complements
		// read through float table coordinates (W111); evaluate holds 5e-5.
		enum { kEvaluate, kAlbedo, kSampleDirection, kSamplePdf, kSampleValue, kPdf, kEmission, kGuide, kModulation, kMetricCount };
		std::vector<Metric> metrics = {
			{ "evaluate", 5.0e-5 }, { "albedo", 2.0e-6 }, { "sample direction", 2.0e-4 }, { "sample pdf", 2.0e-4 },
			{ "sample value", 5.0e-5 }, { "pdf", 1.0e-5 }, { "emission", 1.0e-6 }, { "guide", 2.0e-4 }, { "modulation", 3.0e-5 },
		};
		std::vector<std::array<double, kMetricCount>> errors(cases.size());
		// What a glinted case's float conditioning allows: each glint-sensitive error is scaled by tolerance / (tolerance +
		// conditioning), so it is judged against the tolerance plus the allowance and reported on the tolerance's scale.
		const auto Scale = [&metrics](double& error, int metric, double conditioning) {
			error *= metrics[metric].tolerance / (metrics[metric].tolerance + conditioning);
		};
		std::vector<uint8_t> lobeOutcome(cases.size(), 0); // 0 match, 1 at a boundary (skipped), 2 mismatch
		std::vector<size_t> indices(cases.size());
		std::iota(indices.begin(), indices.end(), size_t(0));
		std::for_each(std::execution::par, indices.begin(), indices.end(), [&](size_t i) {
			const SurfaceCase& c = cases[i];
			const SlabSurfaceModel model(tables, Unflatten(c));
			const Vec3 l = Get(c.l), v = Get(c.v), u = Get(c.u);
			const float* out = &gpu[i * 32];
			auto& e = errors[i];
			e.fill(0.0);
			// A facet sigma wide in the disk turns the float error of q (about 6e-8) into a relative error near 6e-8 / sigma (2.4e-4
			// at sigma 1e-3, grazing half vectors on a smooth base): the glint's own conditioning, allowed on top of each
			// glint-sensitive tolerance as 8 x that, at the direction compared.
			const auto Conditioning = [&](Vec3 light) {
				if (model.Surface().extensions.empty()) return 0.0;
				const SurfaceExtension& d = model.Surface().extensions[0];
				const SurfaceClosure& closure = model.Surface().closures[d.closure];
				const LocalFrame frame = MakeLocalFrame(closure.normal);
				const double roughness = KindOf(closure).Shape(tables, closure).roughness, alpha = roughness * roughness;
				const Vec3 h = Normalize(frame.ToLocal(light) + frame.ToLocal(Get(c.v)));
				return h.z > 0.0 ? 8.0 * 6.0e-8 / GlintAngularSigma(GlintDiskComplement(h, alpha), alpha, GlintExtensionContext(d).microRoughness) : 0.0;
			};
			const SurfaceResponse f = model.Evaluate(l, v);
			e[kEvaluate] = (std::max)(TripleError(out + 0, f.diffuse, 1.0e-3), TripleError(out + 4, f.specular, 1.0e-3));
			const SurfaceResponse a = model.DirectionalAlbedo(v);
			e[kAlbedo] = (std::max)(TripleError(out + 8, a.diffuse, 1.0e-3), TripleError(out + 12, a.specular, 1.0e-3));
			e[kEmission] = TripleError(out + 24, model.Emission(v), 1.0e-6);
			e[kPdf] = ScalarError(out[27], model.Pdf(l, v), 1.0e-3);
			if (!model.Surface().extensions.empty()) {
				const SurfaceExtension& d = model.Surface().extensions[0];
				const SurfaceClosure& closure = model.Surface().closures[d.closure];
				const LocalFrame frame = MakeLocalFrame(closure.normal);
				const double roughness = KindOf(closure).Shape(tables, closure).roughness;
				const Vec3 h = Normalize(frame.ToLocal(l) + frame.ToLocal(v));
				// S has mean 1: an absolute floor of 1e-2 on that scale.
				e[kModulation] = h.z > 0.0 ? ScalarError(out[30], KindOf(d).Modulation(d, roughness * roughness, h, frame), 1.0e-2) : 0.0;
			}
			{
				const double conditioning = Conditioning(l);
				Scale(e[kEvaluate], kEvaluate, conditioning);
				Scale(e[kModulation], kModulation, conditioning);
			}
			const SurfaceGuide guide = model.MakeGuide(v);
			e[kGuide] = ScalarError(out[28], SlabSurfaceModel::GuideImportance(guide, l, v), 1.0e-3);

			const SurfaceSample s = model.Sample(v, u);
			const uint32_t gpuCode = uint32_t(out[23]);
			const bool gpuValid = gpuCode >= 16u;
			const uint32_t gpuLobe = gpuCode & 15u;
			if (gpuLobe != s.lobe) {
				const std::vector<double> p = model.LobeProbabilities(v);
				double cumulative = 0.0, nearest = 1.0;
				for (double pk : p) {
					cumulative += pk;
					nearest = (std::min)(nearest, std::abs(u.z - cumulative));
				}
				lobeOutcome[i] = nearest < 1.0e-5 ? 1 : 2;
				return;
			}
			if (gpuValid != s.valid) {
				// Validity is pdf > 0: a direction at a closure's horizon may round either way.
				lobeOutcome[i] = s.valid && s.pdf > 1.0e-4 ? 2 : 1;
				return;
			}
			if (!s.valid) return;
			const Vec3 gl = Get(out + 16);
			e[kSampleDirection] = MaxComponent({ std::abs(gl.x - s.l.x), std::abs(gl.y - s.l.y), std::abs(gl.z - s.l.z) });
			// The pdf and value at the GPU's own direction, so a sharp lobe's sensitivity to the direction is not counted twice.
			const double pdf = model.Pdf(gl, v);
			e[kSamplePdf] = ScalarError(out[19], pdf, 1.0e-3);
			if (pdf > 0.0) e[kSampleValue] = TripleError(out + 20, model.Evaluate(gl, v).Total() * (1.0 / pdf), 1.0e-3);
			Scale(e[kSampleValue], kSampleValue, Conditioning(gl));
			e[kGuide] = (std::max)(e[kGuide], ScalarError(out[29], SlabSurfaceModel::GuideImportance(guide, gl, v), 1.0e-3));
		});

		size_t boundary = 0, mismatched = 0;
		for (size_t i = 0; i < cases.size(); ++i) {
			boundary += lobeOutcome[i] == 1;
			if (lobeOutcome[i] == 2 && mismatched++ < 10) std::printf("FAIL %s: lobe/validity mismatch\n", labels[i].c_str());
			for (int m = 0; m < kMetricCount; ++m) {
				Metric& metric = metrics[m];
				if (errors[i][m] > metric.worst) {
					metric.worst = errors[i][m];
					metric.worstCase = i;
				}
				if (errors[i][m] > metric.tolerance && metric.failures++ < 5) {
					std::printf("FAIL %s: %s error %.3g > %.3g\n", labels[i].c_str(), metric.name, errors[i][m], metric.tolerance);
				}
			}
		}
		std::printf("%u DXIL instructions, %zu cases, %zu lobe picks at a boundary skipped\n", instructions, cases.size(), boundary);
		size_t failures = mismatched;
		for (const Metric& metric : metrics) {
			std::printf("  %-16s worst %.3g (tolerance %.3g) at %s\n", metric.name, metric.worst, metric.tolerance, labels[metric.worstCase].c_str());
			failures += metric.failures;
		}
		Require(boundary * 100 < cases.size(), "too many lobe picks at a boundary");
		Require(failures == 0, std::to_string(failures) + " comparisons outside tolerance");
		std::puts("SlabSurfaceGpuTests passed");
		return 0;
	}
	catch (const std::exception& e) {
		std::fprintf(stderr, "SlabSurfaceGpuTests failed: %s\n", e.what());
		return 1;
	}
}
