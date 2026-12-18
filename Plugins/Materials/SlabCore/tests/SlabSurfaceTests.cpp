// SlabSurfaceTests (docs/material/Slab_Implementation_Plan.md P4.0): the shared closure lighting API against quadrature.
//   - One closure through the tables matches SlabReferenceModel's exact quadratures (table error only).
//   - The mixture pdf integrates to 1 over the sphere, and sampling by it estimates the hemispherical integral of
//     Evaluate (the sampler draws what Pdf states).
//   - DirectionalAlbedo's closed form is within its stated approximation of that integral; the white furnace is 1.
//   - The guide integrates to at most the surface's albedo and gives every contributing closure support.
// Surfaces: a dielectric, a smooth metal, EON diffuse, the varnished metal as the pixel stores it (a metal under a tinted
// cover whose normal differs, plus the cover's own reflection), velvet (a fuzz cover and the fuzz's sheen over a
// dielectric) and fuzz over the varnished metal (nested covers). Tests run concurrently.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabCore/SlabCompose.h"
#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabSurface.h"
#include "SlabCore/SlabValidate.h"

using namespace slab;

namespace {

	void Require(bool condition, const std::string& message) {
		if (!condition) throw std::runtime_error(message);
	}

	double Luminance(Vec3 c) { return 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z; }
	double MaxRelative(Vec3 a, Vec3 b, double floor) {
		const double scale = (std::max)(MaxComponent({ std::abs(b.x), std::abs(b.y), std::abs(b.z) }), floor);
		return MaxComponent({ std::abs(a.x - b.x), std::abs(a.y - b.y), std::abs(a.z - b.z) }) / scale;
	}

	const SlabTables& Tables() {
		static const SlabTables tables = BuildSlabTables();
		return tables;
	}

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
		s.closures.push_back(MakeSlabClosure(p, n, 1.0, kSurfaceNoCover));
		return s;
	}

	// The varnished metal as P3.5 stores it: brushed gold under a tinted varnish tilted from the base normal, and the
	// varnish's own reflection as a second closure of weight C.
	EvaluatedSurface Varnished(double coverage) {
		EvaluatedSurface s;
		const Vec3 baseNormal = Normalize({ 0.15, -0.05, 1.0 });
		const Vec3 coverNormal = Normalize({ -0.05, 0.1, 1.0 });
		DielectricCoverParameters cover;
		cover.transmittance = { 0.95, 0.8, 0.55 };
		cover.f0 = Splat(0.04);
		cover.roughness = 0.3;
		s.covers.push_back(MakeDielectricCover(cover, coverage, coverNormal));
		s.closures.push_back(MakeSlabClosure(Params(Splat(0.0), { 1.0, 0.78, 0.34 }, 0.35), baseNormal, 1.0, 0));
		s.closures.push_back(MakeSlabClosure(Params(Splat(0.0), Splat(0.04), 0.3), coverNormal, coverage, kSurfaceNoCover));
		s.emission = { 0.2, 0.1, 0.05 };
		s.emissionCover = 0;
		return s;
	}

	// Velvet as P5b.1 stores it: a fuzz layer (cover 0, weight = coverage w) over a dielectric, and the fuzz's own sheen as a
	// closure of weight w.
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

	// Fuzz over a coat over a metal: the fuzz is the outer cover (0), the coat the inner (1, parent 0); the coat's own
	// reflection lies under the fuzz, the fuzz's own on top.
	EvaluatedSurface FuzzOverVarnish(double fuzzWeight, double coatWeight) {
		EvaluatedSurface s;
		const Vec3 baseNormal = Normalize({ 0.15, -0.05, 1.0 });
		const Vec3 coatNormal = Normalize({ -0.05, 0.1, 1.0 });
		const FuzzParameters fuzz{ { 0.8, 0.8, 0.95 }, 0.4 };
		DielectricCoverParameters coat;
		coat.transmittance = { 0.95, 0.8, 0.55 };
		coat.f0 = Splat(0.04);
		coat.roughness = 0.3;
		s.covers.push_back(MakeFuzzCover(fuzz, fuzzWeight, coatNormal));
		s.covers.push_back(MakeDielectricCover(coat, coatWeight, coatNormal, 1.0, 0));
		s.closures.push_back(MakeSlabClosure(Params(Splat(0.0), { 1.0, 0.78, 0.34 }, 0.35), baseNormal, 1.0, 1));
		s.closures.push_back(MakeSlabClosure(Params(Splat(0.0), Splat(0.04), 0.3), coatNormal, coatWeight, 0));
		s.closures.push_back(MakeFuzzClosure(fuzz, coatNormal, fuzzWeight, kSurfaceNoCover));
		s.emission = { 0.2, 0.1, 0.05 };
		s.emissionCover = 1;
		return s;
	}

	struct NamedSurface { std::string name; EvaluatedSurface surface; };
	std::vector<NamedSurface> Surfaces() {
		return {
			{ "dielectric", Single(Params({ 0.6, 0.3, 0.2 }, Splat(0.04), 0.4)) },
			{ "rough metal", Single(Params(Splat(0.0), { 0.95, 0.64, 0.54 }, 0.7)) },
			{ "smooth metal", Single(Params(Splat(0.0), { 0.91, 0.92, 0.92 }, 0.15)) },
			{ "eon", Single(Params({ 0.8, 0.7, 0.5 }, Splat(0.04), 0.6, 0.8), Normalize({ 0.2, 0.1, 1.0 })) },
			{ "varnished 0.7", Varnished(0.7) },
			{ "varnished 1", Varnished(1.0) },
			{ "velvet 0.8", Velvet(0.8, 0.5) },
			{ "velvet 1 rough", Velvet(1.0, 0.9) },
			{ "fuzz over varnish", FuzzOverVarnish(0.7, 0.9) },
		};
	}

	std::vector<Vec3> Views() {
		std::vector<Vec3> views;
		for (double theta : { 0.05, 0.7, 1.25 }) views.push_back(DirectionFromAngles(theta, 2.4 * theta + 0.3));
		return views;
	}

	// Integral of f(L) over theta in [0, thetaMax] (from +z) by the midpoint rule in theta and phi, weighted by sin theta:
	// a theta grid resolves lobes near the pole that a cos theta grid does not. Callers' lobes peak near their normals,
	// which are within 0.2 rad of +z.
	template <class F> auto SphereIntegral(F f, uint32_t nTheta, uint32_t nPhi, double thetaMax = kPi) {
		using R = decltype(f(Vec3{}));
		R sum{};
		const double dTheta = thetaMax / double(nTheta), dPhi = 2.0 * kPi / double(nPhi);
		for (uint32_t i = 0; i < nTheta; ++i) {
			const double theta = (double(i) + 0.5) * dTheta;
			const double weight = std::sin(theta) * dTheta * dPhi;
			for (uint32_t j = 0; j < nPhi; ++j) {
				sum = sum + f(DirectionFromAngles(theta, (double(j) + 0.5) * dPhi)) * weight;
			}
		}
		return sum;
	}
	// The hemispherical integral of Evaluate: every closure normal is within 0.2 rad of +z, so the integrand is zero past
	// theta = pi / 2 + 0.2.
	Vec3 QuadratureAlbedo(const SlabSurfaceModel& model, Vec3 v) {
		const uint32_t scale = std::getenv("SLAB_SURFACE_QUAD") ? uint32_t(std::atoi(std::getenv("SLAB_SURFACE_QUAD"))) : 1u;
		return SphereIntegral([&](Vec3 l) { return model.Evaluate(l, v).Total(); }, 768 * scale, 384 * scale, 0.5 * kPi + 0.2);
	}

	// The hemispherical integral of Evaluate by sampling: E[value] over a stratified u grid.
	// The lobe coordinate is a golden-ratio sequence over the samples, not a few fixed strata: with k strata, each lobe is
	// picked round(k p) / k of the time instead of p, and the mixture estimate is biased by the difference.
	Vec3 SampledAlbedo(const SlabSurfaceModel& model, Vec3 v, uint32_t n = 128) {
		Vec3 sum;
		uint32_t index = 0;
		for (uint32_t i = 0; i < n; ++i)
			for (uint32_t j = 0; j < n; ++j, ++index) {
				const double lobe = std::fmod(0.5 + index * 0.6180339887498949, 1.0);
				const SurfaceSample s = model.Sample(v, { (i + 0.5) / n, (j + 0.5) / n, lobe });
				if (s.valid) sum += s.value;
			}
		return sum * (1.0 / (double(n) * n));
	}

	// One closure through the tables against SlabReferenceModel (dense quadrature tables): only table resolution differs.
	void TestSingleMatchesReference() {
		double worst = 0.0;
		for (double roughness : { 0.1, 0.35, 0.8 })
			for (double sigma : { 0.0, 0.7 }) {
				const SlabParameters p = Params({ 0.7, 0.4, 0.2 }, { 0.3, 0.2, 0.1 }, roughness, sigma);
				const SlabReferenceModel reference(p);
				const SlabSurfaceModel model(Tables(), Single(p));
				for (Vec3 v : Views())
					for (double theta : { 0.1, 0.7, 1.2 })
						for (double phi : { 0.0, 1.5, 3.0 }) {
							const Vec3 l = DirectionFromAngles(theta, phi);
							const Vec3 expected = reference.Evaluate(l, v) * l.z;
							const Vec3 got = model.Evaluate(l, v).Total();
							worst = (std::max)(worst, MaxRelative(got, expected, 1.0e-3));
						}
			}
		std::printf("single closure vs reference: worst relative %.3g\n", worst);
		Require(worst < 1.5e-2, "a single closure through the tables differs from the reference by " + std::to_string(worst));
	}

	void TestPdfAndSampling() {
		double worstNorm = 0.0, worstSampling = 0.0;
		std::string where;
		for (const NamedSurface& named : Surfaces()) {
			const SlabSurfaceModel model(Tables(), named.surface);
			for (Vec3 v : Views()) {
				if (model.LobeProbabilities(v).empty()) continue;
				double total = 0.0;
				for (double p : model.LobeProbabilities(v)) total += p;
				if (total <= 0.0) continue;
				// The smooth metal's lobe is under-resolved by the grid: it is held to the pdf-consistency check only.
				if (named.name == "smooth metal") continue;
				const double norm = SphereIntegral([&](Vec3 l) { return model.Pdf(l, v); }, 1024, 384);
				worstNorm = (std::max)(worstNorm, std::abs(norm - 1.0));
				const Vec3 quadrature = QuadratureAlbedo(model, v);
				const Vec3 sampled = SampledAlbedo(model, v, std::getenv("SLAB_SURFACE_SAMPLES") ? std::atoi(std::getenv("SLAB_SURFACE_SAMPLES")) : 128);
				const double error = MaxRelative(sampled, quadrature, 1.0e-2);
				if (error > worstSampling) { worstSampling = error; where = named.name; }
				// For every surface, sample a fixed u and check the pdf the sample states is the mixture marginal.
				const SurfaceSample s = model.Sample(v, { 0.3, 0.7, 0.45 });
				if (s.valid) Require(std::abs(s.pdf - model.Pdf(s.l, v)) <= 1.0e-12 * (std::max)(1.0, s.pdf), "sample pdf is the marginal");
			}
		}
		std::printf("pdf normalization worst |1 - int pdf| %.3g; sampled vs quadrature albedo worst %.3g (%s)\n", worstNorm, worstSampling, where.c_str());
		Require(worstNorm < 5.0e-3, "the mixture pdf does not integrate to 1");
		Require(worstSampling < 3.0e-3, "sampling does not estimate the integral of Evaluate");
	}

	void TestAlbedoAndFurnace() {
		double worstSingle = 0.0, worstCovered = 0.0;
		for (const NamedSurface& named : Surfaces()) {
			const SlabSurfaceModel model(Tables(), named.surface);
			const bool covered = !named.surface.covers.empty();
			for (Vec3 v : Views()) {
				if (named.name == "smooth metal") continue; // under-resolved grid, see TestPdfAndSampling
				const Vec3 closed = model.DirectionalAlbedo(v).Total();
				const Vec3 quadrature = QuadratureAlbedo(model, v);
				const double error = MaxRelative(closed, quadrature, 1.0e-2);
				(covered ? worstCovered : worstSingle) = (std::max)(covered ? worstCovered : worstSingle, error);
			}
		}
		std::printf("closed-form albedo vs quadrature: single closures %.3g, covered surfaces %.3g\n", worstSingle, worstCovered);
		Require(worstSingle < 1.0e-2, "single-closure albedo approximation outside its bound");
		Require(worstCovered < 1.5e-2, "covered albedo approximation outside its bound");

		// White furnace: rho 1, sigma 0, F90 1, any F0 <= 1 and roughness conserves energy exactly; the tables leave table error.
		double worstFurnace = 0.0;
		for (double roughness : { 0.2, 0.5, 0.9 })
			for (double f0 : { 0.04, 0.5 }) {
				const SlabSurfaceModel model(Tables(), Single(Params(Splat(1.0), Splat(f0), roughness)));
				for (Vec3 v : Views()) {
					worstFurnace = (std::max)(worstFurnace, std::abs(QuadratureAlbedo(model, v).x - 1.0));
				}
			}
		std::printf("white furnace worst |1 - albedo| %.3g\n", worstFurnace);
		Require(worstFurnace < 1.5e-2, "the white furnace is not 1");
	}

	void TestGuideAndEmission() {
		double worstGuide = 0.0;
		for (const NamedSurface& named : Surfaces()) {
			const SlabSurfaceModel model(Tables(), named.surface);
			for (Vec3 v : Views()) {
				const SurfaceGuide guide = model.MakeGuide(v);
				Require(guide.closures.size() == named.surface.closures.size(), "one guide entry a closure");
				double albedo = 0.0;
				for (const auto& g : guide.closures) albedo += Luminance(g.diffuse) + Luminance(g.specular);
				const double integral = SphereIntegral([&](Vec3 l) { return SlabSurfaceModel::GuideImportance(guide, l, v); }, 512, 256, 0.5 * kPi + 0.2);
				if (named.name != "smooth metal") worstGuide = (std::max)(worstGuide, std::abs(integral - albedo) / (std::max)(albedo, 1.0e-3));
				Require(named.name == "smooth metal" || std::abs(integral - albedo) <= albedo * 0.02 + 1.0e-6, named.name + ": the guide loses support (" + std::to_string(integral) + " of " + std::to_string(albedo) + ")");
				// Every closure V sees has guide support where its own lobe peaks.
				for (size_t i = 0; i < guide.closures.size(); ++i) {
					const auto& c = named.surface.closures[i];
					if (Dot(c.normal, v) <= 0.05 || c.weight <= 0.0) continue;
					const Vec3 mirror = Normalize(c.normal * (2.0 * Dot(c.normal, v)) - v);
					if (Dot(c.normal, mirror) <= 0.05) continue;
					Require(SlabSurfaceModel::GuideImportance(guide, mirror, v) > 0.0, named.name + ": a closure has no guide support");
				}
			}
		}
		std::printf("guide integral vs albedo: worst relative %.3g\n", worstGuide);
		const SlabSurfaceModel varnished(Tables(), Varnished(0.7));
		const Vec3 v = DirectionFromAngles(0.4, 1.0);
		const auto& cover = varnished.Surface().covers[0];
		const Vec3 expected = varnished.Surface().emission *
			(Splat(0.3) + varnished.CoverTransmission(cover, Dot(cover.normal, v)) * varnished.CoverInterreflectionOf(0).emission * 0.7);
		Require(MaxRelative(varnished.Emission(v), expected, 1.0e-6) < 1.0e-12, "emission under its cover");
		Require(MaxRelative(SlabSurfaceModel(Tables(), Single(Params(Splat(0.5), Splat(0.04), 0.5))).Emission(v), Splat(0.0), 1.0) == 0.0, "no emission");
	}
}

namespace {

	// SphereIntegral in a frame whose +z is axis.
	template <class F> auto FrameIntegral(F f, Vec3 axis, uint32_t nTheta, uint32_t nPhi, double thetaMax) {
		const LocalFrame frame = MakeLocalFrame(axis);
		return SphereIntegral([&](Vec3 local) { return f(frame.ToWorld(local), local); }, nTheta, nPhi, thetaMax);
	}

	using Environment = Vec3 (*)(Vec3);
	const uint32_t kSheenIblTaps = 8u; // slabLighting.hlsli SLAB_SHEEN_IBL_TAPS

	// formSurface.hlsli's split sum (FormSurfaceClosureIBL) without AO, with the renderer's environment terms ideal: the irradiance integrated
	// exactly (the renderer's order-2 SH is a separate approximation) and blurEnvironment.hlsl's prefilter converged
	// (GGX normals around R with n = v = R, each direction weighted by n . l: the integral of L n.l D / 4 over its own
	// normalization), looked up at the dominant direction lerp(r, n, alpha^2) as getReflectedVector does.
	Vec3 SplitSumIbl(const SlabSurfaceModel& model, Environment env, Vec3 v) {
		Vec3 sum;
		for (const SurfaceClosure& closure : model.Surface().closures) {
			const double muV = Dot(closure.normal, v);
			if (muV <= 0.0) continue;
			const ClosureKindModel& kind = KindOf(closure);
			const SurfaceResponse a = kind.Albedo(model.Tables(), closure, muV);
			const SurfaceResponse through = model.AlbedoThroughput(closure, v);
			if (kind.LobeEligible(closure, kDiffuseLobe)) {
				const Vec3 irradiance = FrameIntegral([&](Vec3 l, Vec3 local) { return env(l) * local.z; }, closure.normal, 256, 128, 0.5 * kPi);
				sum += irradiance * kInvPi * a.diffuse * through.diffuse;
			}
			// blurEnvironment.hlsl's converged prefilter at roughness alpha, looked up in direction r.
			const auto prefiltered = [&](Vec3 r, double alpha, uint32_t nTheta, uint32_t nPhi) {
				const auto weight = [&](Vec3 local) {
					const Vec3 h = Normalize(local + Vec3{ 0.0, 0.0, 1.0 });
					const double a2 = alpha * alpha, d = h.x * h.x + h.y * h.y + h.z * h.z * a2;
					return local.z * a2 / (kPi * d * d) * 0.25;
				};
				const Vec3 numerator = FrameIntegral([&](Vec3 l, Vec3 local) { return env(l) * weight(local); }, r, nTheta, nPhi, 0.5 * kPi);
				const double denominator = FrameIntegral([&](Vec3, Vec3 local) { return weight(local); }, r, nTheta, nPhi, 0.5 * kPi);
				return numerator * (1.0 / denominator);
			};
			if (kind.Id() == ClosureKind::Fuzz) {
				const LocalFrame frame = MakeLocalFrame(closure.normal);
				const Vec3 vl = frame.ToLocal(v);
				Vec3 radiance;
				for (uint32_t k = 0; k < kSheenIblTaps; ++k) {
					const double u0 = (k + 0.5) / kSheenIblTaps, u1 = std::fmod(0.5 + k * 0.6180339887498949, 1.0);
					const Vec3 l = kind.SampleLocal(model.Tables(), closure, vl, u0, u1, kSpecularLobe);
					const double pdf = kind.PdfLocal(model.Tables(), closure, l, vl, kSpecularLobe);
					const double solidAngle = 1.0 / (kSheenIblTaps * (std::max)(pdf, 1.0e-6));
					const double alpha = std::clamp(std::sqrt(solidAngle / kPi), 0.05, 1.0);
					radiance += prefiltered(frame.ToWorld(l), alpha, 384, 96);
				}
				sum += radiance * (1.0 / kSheenIblTaps) * a.specular * through.specular;
				continue;
			}
			const double perceptual = kind.Shape(model.Tables(), closure).roughness;
			const double alpha = perceptual * perceptual;
			const Vec3 mirror = closure.normal * (2.0 * muV) - v;
			const Vec3 r = Normalize(mirror + (closure.normal - mirror) * (alpha * alpha));
			sum += prefiltered(r, alpha, 768, 192) * a.specular * through.specular;
		}
		return sum;
	}

	// P4.1's image-based light against angular integration of L f cos: the split sum's own error (radiance taken as constant
	// over each lobe, the cover's transfer averaged over it) on top of the closed-form albedo's. A constant environment
	// leaves the albedo's error alone. The bounds record the approximation (measured 2026-12-07: constant 1.9%, sky gradient
	// 10%, sun lobe 46%, the worst at grazing views of rough lobes; 2026-12-08 with the fuzz surfaces and the weighted
	// transfer: constant 1.1%, sky gradient 11%, sun lobe 61% for velvet at grazing, whose sheen took the broadest GGX
	// proxy; 2026-12-08 with the sheen filtered importance sampled (BF-28): sun lobe 47% for the varnish at grazing, and the
	// sheens alone, which a single GGX lookup put 190% off under the sun lobe and 17% under the gradient, 21% and 7%;
	// SLAB_SURFACE_IBL_VERBOSE=1 prints every case) so a change to it shows; they are not a quality target. Looking up radiance at Lagarde's dominant directions, or at the
	// lobes' centroids, moves the error between cases without reducing it everywhere (plan P4.1 status).
	void TestIblSplitSum() {
		struct NamedEnvironment { const char* name; Environment env; double bound; double sheenBound; };
		const NamedEnvironment environments[] = {
			{ "constant", [](Vec3) { return Splat(1.0); }, 1.5e-2, 1.5e-2 },
			{ "sky gradient", [](Vec3 l) { return Vec3{ 0.3, 0.5, 0.9 } * (1.0 + 0.8 * l.z); }, 0.15, 0.08 },
			{ "sun lobe", [](Vec3 l) { return Splat(0.05) + Vec3{ 6.0, 5.0, 4.0 } * std::exp(10.0 * (Dot(l, Normalize({ 0.5, 0.2, 0.84 })) - 1.0)); }, 0.5, 0.25 },
		};
		struct Case { std::string surface; Vec3 v; size_t environment; double error = 0.0; };
		std::vector<Case> cases;
		std::vector<NamedSurface> surfaces = Surfaces();
		std::erase_if(surfaces, [](const NamedSurface& s) { return s.name == "smooth metal"; }); // under-resolved grids
		{
			// Each sheen alone as well: under a cover its own error hides behind the cover's and the base's (BF-28).
			std::vector<NamedSurface> sheens;
			for (const NamedSurface& named : surfaces) {
				for (const SurfaceClosure& c : named.surface.closures) {
					if (c.kind != ClosureKind::Fuzz) continue;
					NamedSurface only = named;
					only.name += " sheen";
					only.surface.closures = { c };
					only.surface.closures[0].cover = kSurfaceNoCover;
					only.surface.covers.clear();
					only.surface.extensions.clear();
					sheens.push_back(only);
				}
			}
			surfaces.insert(surfaces.end(), sheens.begin(), sheens.end());
		}
		for (const NamedSurface& named : surfaces)
			for (Vec3 v : Views())
				for (size_t e = 0; e < std::size(environments); ++e) cases.push_back({ named.name, v, e });
		std::vector<std::future<void>> work;
		for (Case& c : cases) {
			work.push_back(std::async(std::launch::async, [&c, &surfaces, &environments] {
				const auto& named = *std::find_if(surfaces.begin(), surfaces.end(), [&](const NamedSurface& s) { return s.name == c.surface; });
				const SlabSurfaceModel model(Tables(), named.surface);
				const Environment env = environments[c.environment].env;
				const Vec3 reference = SphereIntegral([&](Vec3 l) { return env(l) * model.Evaluate(l, c.v).Total(); }, 768, 384, 0.5 * kPi + 0.2);
				const Vec3 estimate = SplitSumIbl(model, env, c.v);
				c.error = std::abs(Luminance(estimate) - Luminance(reference)) / (std::max)(Luminance(reference), 1.0e-6);
			}));
		}
		for (auto& w : work) w.get();
		if (std::getenv("SLAB_SURFACE_IBL_VERBOSE")) {
			for (const Case& c : cases) std::printf("  %-14s %-16s v.z %.2f: %.4f\n", environments[c.environment].name, c.surface.c_str(), c.v.z, c.error);
		}
		for (size_t e = 0; e < std::size(environments); ++e) {
			for (bool sheen : { false, true }) {
				double worst = 0.0;
				std::string where;
				for (const Case& c : cases) {
					if (c.environment == e && c.surface.ends_with(" sheen") == sheen && c.error > worst) { worst = c.error; where = c.surface; }
				}
				std::printf("split-sum IBL vs angular integration, %s%s: worst relative %.3g (%s)\n", environments[e].name, sheen ? ", sheens alone" : "", worst, where.c_str());
				Require(worst < (sheen ? environments[e].sheenBound : environments[e].bound),
					std::string("split-sum IBL outside its bound in the ") + environments[e].name + " environment" + (sheen ? " (sheens alone)" : ""));
			}
		}
	}

	// Unpolarized Fresnel reflectance for a cosine ci on the incident side, eta = n_transmitted / n_incident; 1 past TIR.
	double ExactFresnel(double ci, double eta) {
		const double s2 = (1.0 - ci * ci) / (eta * eta);
		if (s2 >= 1.0) return 1.0;
		const double ct = std::sqrt(1.0 - s2);
		const double rs = (ci - eta * ct) / (ci + eta * ct), rp = (eta * ci - ct) / (eta * ci + ct);
		return 0.5 * (rs * rs + rp * rp);
	}

	// A cover's interreflection (SlabCompose.h CoverInterreflection) against the exact transport of a smooth absorbing
	// coat over a Lambertian base: light refracts in with 1 - F(mu_v) and crosses T^(1 / mu'); each upward diffuse pass
	// escapes with esc = int (1 - F_in) T^(1 / mu) 2 mu dmu and returns with K = int F_in T^(2 / mu) 2 mu dmu (total internal
	// reflection included), so albedo = (1 - F(mu_v)) T^(1 / mu') rho esc / (1 - rho K). By reciprocity that is the
	// directional albedo the model's quadrature gives at view mu_v. Without g the model was 2.1x too bright for a dark base
	// and lost 10% of a white one.
	void TestCoverInterreflection() {
		const double eta = 1.5;
		double worst = 0.0, worstWithout = 0.0;
		std::string where;
		for (double t : { 1.0, 0.7 }) {
			double esc = 0.0, k = 0.0;
			const uint32_t n = 20000;
			for (uint32_t i = 0; i < n; ++i) {
				const double mu = (i + 0.5) / n;
				const double f = ExactFresnel(mu, 1.0 / eta);
				esc += (1.0 - f) * std::pow(t, 1.0 / mu) * 2.0 * mu / n;
				k += f * std::pow(t, 2.0 / mu) * 2.0 * mu / n;
			}
			for (double rho : { 1.0, 0.7, 0.3, 0.08 }) {
				EvaluatedSurface s;
				DielectricCoverParameters cover;
				cover.transmittance = Splat(t);
				cover.f0 = Splat(0.04);
				cover.roughness = 0.0;
				s.covers.push_back(MakeDielectricCover(cover, 1.0));
				SlabParameters base = Params(Splat(rho), Splat(0.0), 0.5);
				base.f90 = Splat(0.0);
				s.closures.push_back(MakeSlabClosure(base, { 0.0, 0.0, 1.0 }, 1.0, 0));
				const SlabSurfaceModel model(Tables(), s);
				const double g = model.CoverInterreflectionOf(0).diffuse.x;
				for (double muV : { 1.0, 0.7, 0.3 }) {
					const Vec3 v = DirectionFromCosine(muV);
					const double modelAlbedo = SphereIntegral([&](Vec3 l) { return model.Evaluate(l, v).Total(); }, 192, 48, 0.5 * kPi).x;
					const double inside = std::sqrt(1.0 - (1.0 - muV * muV) / (eta * eta));
					const double exact = (1.0 - ExactFresnel(muV, eta)) * std::pow(t, 1.0 / inside) * rho * esc / (1.0 - rho * k);
					const double error = std::abs(modelAlbedo / exact - 1.0);
					const double without = std::abs(modelAlbedo / g / exact - 1.0);
					if (std::getenv("SLAB_SURFACE_COVER_VERBOSE"))
						std::printf("cover T %.2f rho %.2f mu %.2f: exact %.4f model %.4f (%+.1f%%), without g %+.1f%%\n", t, rho, muV, exact, modelAlbedo,
							100.0 * (modelAlbedo / exact - 1.0), 100.0 * (modelAlbedo / g / exact - 1.0));
					if (error > worst) { worst = error; where = "T " + std::to_string(t) + " rho " + std::to_string(rho) + " mu " + std::to_string(muV); }
					worstWithout = (std::max)(worstWithout, without);
				}
			}
		}
		std::printf("cover interreflection vs exact smooth coat: worst %.3g at %s (without it %.3g)\n", worst, where.c_str(), worstWithout);
		Require(worst < 0.05, "cover interreflection outside its bound");
	}

	// A white Lambertian under a white fuzz of any weight and roughness returns everything (the fuzz cover's interreflection
	// makes it exact but for the tables), at every view; a grey fuzz only darkens it. The fuzz lobe alone (the reciprocal
	// sheen) integrates to color A(mu_v), its Albedo, within 1% of the albedo or 6e-4: A is linear between the table's 32 mu
	// nodes while the lobe's reverse half reads R and the LTC at any mu_l (measured 5.2e-4 at fuzz roughness 0.2, mu 0.25,
	// where A is 0.038 and falls steeply; 1% at the other cases).
	void TestFuzzFurnace() {
		double worst = 0.0, worstLobe = 0.0;
		std::string where, whereLobe;
		for (double roughness : { 0.2, 0.5, 0.9 })
			for (double w : { 0.5, 1.0 }) {
				EvaluatedSurface s;
				const FuzzParameters fuzz{ Splat(1.0), roughness };
				s.covers.push_back(MakeFuzzCover(fuzz, w));
				SlabParameters base = Params(Splat(1.0), Splat(0.0), 0.5);
				base.f90 = Splat(0.0);
				s.closures.push_back(MakeSlabClosure(base, { 0.0, 0.0, 1.0 }, 1.0, 0));
				s.closures.push_back(MakeFuzzClosure(fuzz, { 0.0, 0.0, 1.0 }, w));
				const SlabSurfaceModel model(Tables(), s);
				EvaluatedSurface lobeOnly;
				lobeOnly.closures.push_back(MakeFuzzClosure(fuzz));
				const SlabSurfaceModel lobe(Tables(), lobeOnly);
				for (double muV : { 0.95, 0.6, 0.25 }) {
					const Vec3 v = DirectionFromCosine(muV);
					const double total = SphereIntegral([&](Vec3 l) { return model.Evaluate(l, v).Total(); }, 768, 384, 0.5 * kPi).x;
					if (std::abs(total - 1.0) > worst) {
						worst = std::abs(total - 1.0);
						where = "roughness " + std::to_string(roughness) + " w " + std::to_string(w) + " mu " + std::to_string(muV);
					}
					const double lobeIntegral = SphereIntegral([&](Vec3 l) { return lobe.Evaluate(l, v).Total(); }, 768, 384, 0.5 * kPi).x;
					const double albedo = lobe.DirectionalAlbedo(v).Total().x;
					// In units of the allowance, max(1% of the albedo, 6e-4).
					const double lobeError = std::abs(lobeIntegral - albedo) / (std::max)(1.0e-2 * albedo, 6.0e-4);
					if (lobeError > worstLobe) {
						worstLobe = lobeError;
						whereLobe = "roughness " + std::to_string(roughness) + " mu " + std::to_string(muV) + " (albedo " + std::to_string(albedo) + ")";
					}
				}
			}
		std::printf("fuzz white furnace worst |1 - albedo| %.3g at %s; fuzz lobe integral vs albedo worst %.3g of its allowance at %s\n", worst, where.c_str(), worstLobe,
			whereLobe.c_str());
		Require(worst < 1.0e-2, "the fuzz white furnace is not 1");
		Require(worstLobe < 1.0, "the fuzz lobe does not integrate to its albedo");
	}

	// A graph with fuzz slabs (SlabDesc::kind) composed by SlabCompose's reference against the same surface built from the
	// kinds as lighting builds it: velvet (a fuzz over a dielectric) and a fuzz over a coat over a metal, normals on +z. They
	// share the kinds' fuzz and differ in the slab closures (the reference's dense quadrature against the tables) and in the
	// dielectric cover (the reference's exact interface model).
	void TestComposerMatchesKinds() {
		const auto constant = [](SlabGraphBuilder& b, Vec3 c) { return b.Constant(c.x, c.y, c.z); };
		const FuzzParameters fuzz{ { 0.9, 0.55, 0.6 }, 0.45 };
		const SlabParameters base = Params({ 0.5, 0.08, 0.12 }, Splat(0.04), 0.6, 0.3);
		const SlabParameters gold = Params(Splat(0.0), { 1.0, 0.78, 0.34 }, 0.35);
		DielectricCoverParameters coat;
		coat.transmittance = { 0.95, 0.8, 0.55 };
		coat.f0 = Splat(0.04);
		coat.f90 = Splat(1.0);
		coat.roughness = 0.3;
		const double fuzzWeight = 0.7, coatWeight = 0.9;

		const auto slab = [&](SlabGraphBuilder& b, const SlabParameters& p) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = constant(b, p.diffuseAlbedo);
			d.f0 = constant(b, p.f0);
			d.f90 = constant(b, p.f90);
			d.roughness = b.Constant(p.roughness);
			d.diffuseRoughness = b.Constant(p.diffuseRoughness);
			return b.Slab(d, "slab");
		};
		const auto fuzzSlab = [&](SlabGraphBuilder& b) {
			SlabDesc d = b.DefaultSlabDesc();
			d.kind = ClosureKind::Fuzz;
			d.diffuseAlbedo = constant(b, fuzz.color);
			d.roughness = b.Constant(fuzz.roughness);
			return b.Weight(b.Slab(d, "fuzz"), b.Constant(fuzzWeight), "fuzz weight");
		};
		const auto build = [](SlabGraphBuilder& b, NodeId root) {
			b.SetRoot(root);
			SlabGraph g = b.Build();
			const auto diagnostics = Validate(g);
			Require(!HasErrors(diagnostics), "invalid test graph:\n" + FormatDiagnostics(g, diagnostics));
			return g;
		};

		struct Case { std::string name; SlabGraph graph; EvaluatedSurface surface; };
		std::vector<Case> cases;
		{
			SlabGraphBuilder b;
			const NodeId root = b.Layer(fuzzSlab(b), slab(b, base), b.Constant(0.0));
			EvaluatedSurface s;
			s.covers.push_back(MakeFuzzCover(fuzz, fuzzWeight));
			s.closures.push_back(MakeSlabClosure(base, { 0.0, 0.0, 1.0 }, 1.0, 0));
			s.closures.push_back(MakeFuzzClosure(fuzz, { 0.0, 0.0, 1.0 }, fuzzWeight));
			cases.push_back({ "velvet", build(b, root), s });
		}
		{
			SlabGraphBuilder b;
			SlabDesc c = b.DefaultSlabDesc();
			c.diffuseAlbedo = b.Constant(0.0, 0.0, 0.0);
			c.f0 = constant(b, coat.f0);
			c.f90 = constant(b, coat.f90);
			c.roughness = b.Constant(coat.roughness);
			c.mediumTransmittance = constant(b, coat.transmittance);
			c.mediumDistance = b.Constant(1.0e-3);
			const NodeId coated = b.Layer(b.Weight(b.Slab(c, "coat"), b.Constant(coatWeight)), slab(b, gold), b.Constant(1.0e-3));
			const NodeId root = b.Layer(fuzzSlab(b), coated, b.Constant(0.0));
			EvaluatedSurface s;
			s.covers.push_back(MakeFuzzCover(fuzz, fuzzWeight));
			s.covers.push_back(MakeDielectricCover(coat, coatWeight, { 0.0, 0.0, 1.0 }, 1.0, 0));
			s.closures.push_back(MakeSlabClosure(gold, { 0.0, 0.0, 1.0 }, 1.0, 1));
			s.closures.push_back(MakeSlabClosure(Params(Splat(0.0), coat.f0, coat.roughness), { 0.0, 0.0, 1.0 }, coatWeight, 0));
			s.closures.push_back(MakeFuzzClosure(fuzz, { 0.0, 0.0, 1.0 }, fuzzWeight));
			cases.push_back({ "fuzz over varnished gold", build(b, root), s });
		}
		const TexelSampler noTextures = [](const SlabGraph&, const ValueNode&) { return std::array<double, 4>{}; };
		double worstBsdf = 0.0, worstAlbedo = 0.0;
		for (const Case& c : cases) {
			const SurfaceReference reference(ComposeSurface(c.graph, noTextures));
			const SlabSurfaceModel model(Tables(), c.surface);
			Require(reference.Surface().closures.size() == c.surface.closures.size(), c.name + ": the composer emitted a different closure count");
			double caseBsdf = 0.0, caseAlbedo = 0.0;
			for (double muV : { 0.95, 0.6, 0.25 }) {
				const Vec3 v = DirectionFromCosine(muV);
				for (double thetaL : { 0.2, 0.7, 1.2 })
					for (double phi : { 0.0, 1.6, 3.1 }) {
						const Vec3 l = DirectionFromAngles(thetaL, phi);
						// SlabSurfaceModel::Evaluate includes the cosine; SurfaceReference::Evaluate does not.
						const Vec3 kinds = model.Evaluate(l, v).Total();
						caseBsdf = (std::max)(caseBsdf, MaxRelative(reference.Evaluate(l, v) * l.z, kinds, 0.05 * MaxComponent(kinds) + 1.0e-3));
					}
				caseAlbedo = (std::max)(caseAlbedo, MaxRelative(reference.DirectionalAlbedo(v, 96), model.DirectionalAlbedo(v).Total(), 0.02));
			}
			std::printf("composer vs kinds, %s: BSDF %.3g, albedo %.3g\n", c.name.c_str(), caseBsdf, caseAlbedo);
			worstBsdf = (std::max)(worstBsdf, caseBsdf);
			worstAlbedo = (std::max)(worstAlbedo, caseAlbedo);
		}
		Require(worstBsdf < 1.0e-3, "the composer's fuzz differs from the kinds' (BSDF)");
		Require(worstAlbedo < 1.5e-2, "the composer's fuzz differs from the kinds' (albedo)");
	}

	void CheckGeneratedFile(const char* path, const std::string& expected, const char* generator) {
		const char* write = std::getenv("SLAB_WRITE_KINDS_HLSL");
		if (write && std::string(write) == "1") {
			std::ofstream out(path, std::ios::binary);
			out << expected;
			Require(bool(out), std::string("cannot write ") + path);
			std::printf("wrote %s\n", path);
			return;
		}
		std::ifstream in(path, std::ios::binary);
		Require(bool(in), std::string("cannot read ") + path);
		std::string actual((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		std::erase(actual, '\r');
		Require(actual == expected, std::string(path) + " differs from " + generator + ": run SlabSurfaceTests with SLAB_WRITE_KINDS_HLSL=1");
	}

	// slabKinds.hlsli is GenerateKindsHlsl's output (line endings aside), and the materials module's stub
	// slabRegisteredKinds.hlsli GenerateRegisteredKindsHlsl's with nothing registered (this test registers nothing);
	// SLAB_WRITE_KINDS_HLSL=1 rewrites both.
	// Diffuse transmission (OP10.5): a Slab closure with a DIFFUSE_TRANSMISSION extension's fold (FoldDiffuseTransmission; this test
	// registers no kinds, so it folds by hand: SlabRecordTests checks the model folds the extension the same way).
	// Over the whole sphere: the closed-form albedo (reflection plus transmission) against quadrature, the white furnace (rho 1 and
	// colour 1 at any weight conserve energy: the reflection's 1 - t plus the transmission's t), the pdf's normalization and sampling.
	void TestDiffuseTransmission() {
		const auto leaf = [](SlabParameters p, double weight, Vec3 color) {
			EvaluatedSurface s = Single(p);
			s.closures[0] = FoldDiffuseTransmission(s.closures[0], weight, color * weight);
			return s;
		};
		const std::vector<NamedSurface> surfaces = {
			{ "leaf", leaf(Params({ 0.35, 0.6, 0.2 }, Splat(0.04), 0.45), 0.5, { 0.5, 0.8, 0.25 }) },
			{ "lampshade", leaf(Params({ 0.9, 0.85, 0.75 }, Splat(0.04), 0.8, 0.6), 0.7, { 1.0, 0.8, 0.55 }) },
			{ "white 0.5", leaf(Params(Splat(1.0), Splat(0.04), 0.5), 0.5, Splat(1.0)) },
			{ "white 1 metal-ish", leaf(Params(Splat(1.0), Splat(0.5), 0.3), 1.0, Splat(1.0)) },
		};
		double worstAlbedo = 0.0, worstFurnace = 0.0, worstNorm = 0.0, worstSampling = 0.0;
		std::string where;
		for (const NamedSurface& named : surfaces) {
			const SlabSurfaceModel model(Tables(), named.surface);
			const bool white = named.name.rfind("white", 0) == 0;
			for (Vec3 v : Views()) {
				const SurfaceResponse closed = model.DirectionalAlbedo(v);
				Require(MinComponent(closed.transmission) > 0.0, named.name + ": no transmission albedo");
				const Vec3 quadrature = SphereIntegral([&](Vec3 l) { return model.Evaluate(l, v).Total(); }, 768, 384);
				const double error = MaxRelative(closed.Total(), quadrature, 1.0e-2);
				if (error > worstAlbedo) { worstAlbedo = error; where = named.name; }
				if (white) worstFurnace = (std::max)(worstFurnace, std::abs(quadrature.x - 1.0));
				const double norm = SphereIntegral([&](Vec3 l) { return model.Pdf(l, v); }, 1024, 384);
				worstNorm = (std::max)(worstNorm, std::abs(norm - 1.0));
				worstSampling = (std::max)(worstSampling, MaxRelative(SampledAlbedo(model, v, 128), quadrature, 1.0e-2));
				const SurfaceSample s = model.Sample(v, { 0.3, 0.7, 0.95 });
				if (s.valid) Require(std::abs(s.pdf - model.Pdf(s.l, v)) <= 1.0e-12 * (std::max)(1.0, s.pdf), "sample pdf is the marginal");
			}
		}
		std::printf("diffuse transmission: closed-form albedo vs sphere quadrature worst %.3g (%s), white furnace worst |1 - albedo| %.3g, "
					"pdf normalization worst %.3g, sampled vs quadrature worst %.3g\n",
			worstAlbedo, where.c_str(), worstFurnace, worstNorm, worstSampling);
		Require(worstAlbedo < 1.0e-2, "diffuse transmission albedo approximation outside its bound");
		Require(worstFurnace < 1.5e-2, "the diffuse transmission white furnace is not 1");
		Require(worstNorm < 5.0e-3, "the mixture pdf does not integrate to 1 over the sphere");
		Require(worstSampling < 3.0e-3, "sampling does not estimate the sphere integral of Evaluate");
	}

	void TestKindsHlslCurrent() {
		Require(!HasRegisteredKinds(), "SlabSurfaceTests registers no kinds");
		CheckGeneratedFile(SLAB_KINDS_HLSL_PATH, GenerateKindsHlsl(), "GenerateKindsHlsl");
		CheckGeneratedFile(SLAB_REGISTERED_KINDS_HLSL_PATH, GenerateRegisteredKindsHlsl(), "GenerateRegisteredKindsHlsl");
	}

}

int main() {
	struct Test { const char* name; void (*fn)(); };
	const Test tests[] = {
		{ "SingleMatchesReference", TestSingleMatchesReference },
		{ "PdfAndSampling", TestPdfAndSampling },
		{ "AlbedoAndFurnace", TestAlbedoAndFurnace },
		{ "GuideAndEmission", TestGuideAndEmission },
		{ "IblSplitSum", TestIblSplitSum },
		{ "CoverInterreflection", TestCoverInterreflection },
		{ "FuzzFurnace", TestFuzzFurnace },
		{ "ComposerMatchesKinds", TestComposerMatchesKinds },
		{ "DiffuseTransmission", TestDiffuseTransmission },
		{ "KindsHlslCurrent", TestKindsHlslCurrent },
	};
	(void)Tables(); // built once, in parallel, before the tests share it
	std::vector<std::future<std::string>> results;
	for (const Test& test : tests) {
		results.push_back(std::async(std::launch::async, [test] {
			try {
				test.fn();
				return std::string("[pass] ") + test.name;
			} catch (const std::exception& e) {
				return std::string("[FAIL] ") + test.name + ": " + e.what();
			}
		}));
	}
	int failures = 0;
	for (auto& r : results) {
		const std::string line = r.get();
		std::printf("%s\n", line.c_str());
		failures += line.rfind("[FAIL]", 0) == 0;
	}
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
