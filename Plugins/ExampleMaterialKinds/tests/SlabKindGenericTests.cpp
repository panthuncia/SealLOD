// SlabKindGenericTests (P5b.5; BasicRenderer's docs/material/Materials_Module_Plan.md stage 11): the checks every slab kind
// must pass, run over every kind in SlabCore's registry, built-in and registered alike. This test registers the example kinds
// defined outside the materials module (EXTERNAL_DIFFUSE, EXTERNAL_TWO_TONE and EXAMPLE_BRUSH, ExampleMaterialKinds/ExampleKinds.h)
// first, so they run beside the built-ins, and the materials module's opt-in THIN_MEDIUM (ORGMaterials/Slab/SlabThinMedium.h, D139); a
// module that registers its own kinds runs the same checks by linking this file's checks with its registration. EXAMPLE_BRUSH's
// world direction is also checked against a tilted closure frame.
//
// Closure kinds, at each of the kind's ExampleClosures and a spread of views:
//   albedo       Albedo(mu_v) against a stratified estimate through the kind's own sampler and pdf, per lobe; total <= 1
//   sampling     a histogram of SampleLocal's directions (mu, phi bins) against PdfLocal integrated over each bin
//   pdf          a sampled direction above the horizon has PdfLocal > 0; EvaluateLocal is zero below either horizon
//   average      AverageAlbedo against 2 int Albedo(mu) mu dmu (Gauss-Legendre)
//   layering     the closure under each cover kind's examples (SlabSurfaceModel): the layered BSDF's albedo, its integral by
//                stratified sampling of the surface's own lobe mixture, finite and <= 1 (the furnace); the closed-form
//                DirectionalAlbedo within its approximation bound of that integral (the closed form averages the
//                covers' transfer over nine directions per lobe, which a cover that reflects most at grazing, the Fuzz, is
//                not resolved by: 1.017 at a white base whose layered BSDF integrates to 0.999)
//   reciprocity  f(l, v) against f(v, l), alone and under every cover example
//   fit          ToSlab and a merge of two Mix siblings of the kind (SlabFit.h), as excess over the kind's albedo at mu 1, on
//                average and over views; the absolute ToSlab error is printed per kind
//   from base    a registered kind's FromBase of a Slab closure has the kind's id and keeps the normal, weight and cover
// Cover kinds: Transmission in [0, 1] over mu; MeanRoundTrip no more than (2 int tau mu dmu)^2, one exact cosine-weighted
// crossing each way (the Fuzz cover's equals it; the Dielectric cover's takes T(1)^2 for a crossing, the mean slant path,
// without refraction, so it is darker); Interreflection finite and non-negative. Every closure kind's cover role (MakeCover at
// each example, medium and opaque) gives a cover of a known kind that passes the cover checks. Extension kinds: a Distribution
// extension's Modulation finite, non-negative, zero below the horizon and of mean 1 under the GGX D it modulates; Encode of
// the parameters' defaults fills only Units() x 4 words and leaves the strength bits clear, and PayloadOf reads it back finite.
//
// Besides the example kind, this test registers two test-only kinds (ids 30 and 31; TestKinds.h, shared with BasicRenderer's
// GPU tests): TEST_RIPPLE, a two-unit Distribution extension (S = 1 + a cos(k phi_h), mean 1 under any isotropic D), and
// TEST_VEIL, a closure kind with a 32-byte record and its own cover role (a grey veil transmitting T one way), so the
// registered paths of both are checked here. A third, TEST_TRANSLUCENT (id 25, this file only: no HLSL), transmits (OP10.4): a
// Lambertian reflection and a Lambertian transmission, half the Slab base's diffuse albedo each. It exercises the transmission
// lobe of the closure contract (sphere-wide EvaluateLocal, SampleLocal and PdfLocal, the albedo's transmission) and of
// SlabSurfaceModel (its third lobe per closure), which the checks below take for a kind whose Transmits() is true: the albedo
// and the histogram of its transmission lobe below the horizon, and nothing but transmission below the light's horizon.

#include <ExampleMaterialKinds/ExampleKinds.h>
#include <ORGMaterials/Slab/SlabFit.h>
#include <ORGMaterials/Slab/SlabKinds.h>
#include <ORGMaterials/Slab/SlabNormalForm.h>
#include <ORGMaterials/Slab/SlabSurface.h>
#include <ORGMaterials/Slab/SlabTables.h>
#include <ORGMaterials/Slab/SlabThinMedium.h>

#include "TestKinds.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace org::materials::slab;
using test_kinds::kTestRipple;
using test_kinds::kTestVeil;
using test_kinds::kTestVeilCover;

namespace {

	int g_failures = 0;

	void Check(bool condition, const std::string& what) {
		if (!condition) {
			if (g_failures++ < 40) std::printf("FAIL %s\n", what.c_str());
		}
	}

	bool Finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
	double MaxAbs(Vec3 v) { return (std::max)({ std::abs(v.x), std::abs(v.y), std::abs(v.z) }); }

	Vec3 Direction(double mu, double phi) {
		const double s = std::sqrt((std::max)(0.0, 1.0 - mu * mu));
		return { s * std::cos(phi), s * std::sin(phi), mu };
	}

	// TEST_TRANSLUCENT (OP10.4): R = T = half the base's diffuse albedo, both Lambertian, the reflection above the horizon and
	// the transmission below it.
	class TestTranslucentClosure final : public ClosureKindModel {
	public:
		ClosureKind Id() const override { return static_cast<ClosureKind>(25); }
		std::string_view Name() const override { return "TEST_TRANSLUCENT"; }
		std::string_view HlslType() const override { return "SlabClosureTestTranslucent"; }
		std::string_view HlslInclude() const override { return "TestKinds/testTranslucent.hlsli"; }
		static Vec3 Half(const SurfaceClosure& c) {
			return Vec3{ std::clamp(c.payload[0], 0.0, 1.0), std::clamp(c.payload[1], 0.0, 1.0), std::clamp(c.payload[2], 0.0, 1.0) } * 0.5;
		}
		bool Transmits() const override { return true; }
		SurfaceResponse EvaluateLocal(const SlabTables&, const SurfaceClosure& c, Vec3 l, Vec3 v) const override {
			SurfaceResponse r;
			if (v.z <= 0.0 || l.z == 0.0) return r;
			if (l.z > 0.0) {
				r.diffuse = Half(c) * kInvPi;
			} else {
				r.transmission = Half(c) * kInvPi;
			}
			return r;
		}
		SurfaceResponse Albedo(const SlabTables&, const SurfaceClosure& c, double muV) const override {
			SurfaceResponse r;
			if (muV <= 0.0) return r;
			r.diffuse = Half(c);
			r.transmission = Half(c);
			return r;
		}
		SurfaceResponse AverageAlbedo(const SlabTables& t, const SurfaceClosure& c) const override { return Albedo(t, c, 1.0); }
		bool LobeEligible(const SurfaceClosure& c, uint32_t lobe) const override {
			return (lobe == kDiffuseLobe || lobe == kTransmissionLobe) && MaxComponent(Half(c)) > 0.0;
		}
		Vec3 SampleLocal(const SlabTables&, const SurfaceClosure&, Vec3, double u0, double u1, uint32_t lobe) const override {
			const Vec3 l = SampleCosine(u0, u1);
			return lobe == kTransmissionLobe ? Vec3{ l.x, l.y, -l.z } : l;
		}
		double PdfLocal(const SlabTables&, const SurfaceClosure&, Vec3 l, Vec3, uint32_t lobe) const override {
			if (lobe == kTransmissionLobe) return l.z < 0.0 ? -l.z * kInvPi : 0.0;
			return lobe == kDiffuseLobe && l.z > 0.0 ? l.z * kInvPi : 0.0;
		}
		ClosureShape Shape(const SlabTables& t, const SurfaceClosure& c) const override { return KindOf(ClosureKind::Slab).Shape(t, c); }
		double GuideInverseEss(const SlabTables&, const SurfaceClosure&, double) const override { return 1.0; }
		SurfaceClosure FromBase(const SurfaceClosure& base, const KindWords&) const override {
			SurfaceClosure c = base;
			c.kind = Id();
			return c;
		}
		std::vector<SurfaceClosure> ExampleClosures() const override {
			SlabParameters p;
			p.diffuseAlbedo = { 0.9, 0.6, 0.3 };
			SurfaceClosure c = MakeSlabClosure(p);
			c.kind = Id();
			return { c };
		}
	};
	const TestTranslucentClosure kTestTranslucent;

	// Gauss-Legendre nodes and weights on [0, 1].
	void GaussLegendre(int n, std::vector<double>& x, std::vector<double>& w) {
		x.assign(n, 0.0);
		w.assign(n, 0.0);
		for (int i = 0; i < n; ++i) {
			double z = std::cos(kPi * (i + 0.75) / (n + 0.5)), dp = 1.0;
			for (int it = 0; it < 100; ++it) {
				double p0 = 1.0, p1 = z;
				for (int k = 2; k <= n; ++k) {
					const double p2 = ((2.0 * k - 1.0) * z * p1 - (k - 1.0) * p0) / k;
					p0 = p1;
					p1 = p2;
				}
				dp = n * (z * p1 - p0) / (z * z - 1.0);
				const double dz = p1 / dp;
				z -= dz;
				if (std::abs(dz) < 1.0e-15) break;
			}
			x[i] = 0.5 * (1.0 - z);
			w[i] = 1.0 / ((1.0 - z * z) * dp * dp);
		}
	}

	struct Worst {
		const char* name;
		double tolerance;
		double worst = 0.0;
		std::string where;
		void Add(double error, const std::string& at) {
			if (!(error <= worst) || !std::isfinite(error)) {
				worst = std::isfinite(error) ? error : 1.0e30;
				where = at;
			}
			Check(std::isfinite(error) && error <= tolerance, std::string(name) + " " + at + ": " + std::to_string(error) + " > " + std::to_string(tolerance));
		}
	};

	// Tolerances, from the measured worst (2026-12-08) with margin: albedo is a stratified 128^2 estimate against the kinds' closed
	// forms (the Slab kind's from 64-step tables); the histogram error is in probability per bin against 4 sigma of 2^20 samples;
	// the average against 64-point quadrature of the closed-form albedo.
	Worst g_albedo{ "albedo", 1.0e-2 };
	// THIN_MEDIUM's closed forms are not exact integrals of its lobes (SlabThinMedium.h): computed 0.0128 at worst, its tinted example
	// at mu_v 0.08.
	Worst g_mediumAlbedo{ "thin medium albedo", 1.4e-2 };
	Worst g_histogram{ "histogram", 1.0 }; // in units of the bin's allowance
	Worst g_average{ "average albedo", 6.0e-3 };
	Worst g_furnace{ "layered furnace", 1.0e-3 };
	// The closed form against the integral (absolute): measured 0.040 at worst (2026-12-15: the Slab metal example under the Fuzz
	// cover example at mu_v 1; a white base under it 0.018). SlabSurfaceTests bounds the same approximation on its own surfaces.
	// The renderer's lighting does not use this closed form (the form path's guide and split sum have their own transfer).
	Worst g_layeredAlbedo{ "layered albedo approximation", 5.0e-2 };

	// The integral of a surface's f cos over the hemisphere at v: each lobe of its mixture gets an n x n stratified grid of its
	// own sampler, weighted by its probability (one-sample MIS with the balance heuristic, the lobe chosen deterministically).
	Vec3 IntegratedAlbedo(const SlabSurfaceModel& model, Vec3 v, uint32_t n = 256) {
		const std::vector<double> p = model.LobeProbabilities(v);
		double start = 0.0;
		Vec3 sum;
		for (size_t k = 0; k < p.size(); ++k) {
			if (p[k] > 0.0) {
				Vec3 lobe;
				for (uint32_t a = 0; a < n; ++a) {
					for (uint32_t b = 0; b < n; ++b) {
						const SurfaceSample s = model.Sample(v, { (a + 0.5) / n, (b + 0.5) / n, start + 0.5 * p[k] });
						if (s.valid && s.lobe == k) lobe += s.value;
					}
				}
				sum += lobe * (p[k] / (double(n) * n));
			}
			start += p[k];
		}
		return sum;
	}
	Worst g_meanRoundTrip{ "mean round trip", 1.0e-3 }; // its excess over the exact crossings, squared
	// The fit, per kind (OP9.1; Materials_Fit.md §3), as excess over the kind's own albedo (energy). ToSlab matches the specular
	// at normal incidence and on average, and the diffuse at normal incidence or on average, whichever is lower: never above the
	// kind at mu 1 or on average (measured 1.6e-5 at mu 1, the fuzz's solve; 1e-15 on average). A merge of two Mix siblings
	// keeps the weighted mean of their average albedos (1.8e-15). Away from the normal both may pass the kind's albedo where the
	// lobe shape moves: measured 0.113 at mu 0.1 for EXTERNAL_TWO_TONE (its diffuse falls to grazing, the Slab's does not); the
	// fit's own pairs reach 0.109 (fuzz + fuzz).
	Worst g_toSlabNormal{ "ToSlab excess at mu 1", 1.0e-4 };
	Worst g_toSlabDirectional{ "ToSlab albedo excess", 0.12 };
	Worst g_toSlabAverage{ "ToSlab average excess", 1.0e-9 };
	Worst g_mergeAverage{ "merge average excess", 1.0e-9 };
	Worst g_mergeDirectional{ "merge albedo excess", 0.12 };

	// Reciprocity: max over channels of |f(l, v) - f(v, l)| / (max f + 0.02), over 16 lights on a
	// Fibonacci spiral at three views, as MaterialsSurfaceGpuTests' sampling part measures the lighting; each closure alone and
	// under every cover example. Every kind and cover is reciprocal, the Slab BSDF's GGX multiple-scattering compensation
	// included since OP9.3b (Kulla and Conty's lobe, (1 - E(mu_l)) (1 - E(mu_v)) symmetric; Turquin's 1 / E(mu_v) factor had
	// left 0.19 on the metal example), so every kind is held to 1e-3.
	Worst g_reciprocity{ "reciprocity", 1.0e-3 };

	template <class Evaluate>
	double Asymmetry(Evaluate&& f) {
		double worst = 0.0;
		for (double z : { 0.9, 0.5, 0.15 }) {
			const double s = std::sqrt(1.0 - z * z);
			const Vec3 v{ 0.6 * s, 0.8 * s, z };
			for (uint32_t k = 0; k < 16; ++k) {
				const double lz = 0.05 + 0.95 * (k + 0.5) / 16, phi = 2.39996323 * k, r = std::sqrt((std::max)(1.0 - lz * lz, 0.0));
				const Vec3 l{ r * std::cos(phi), r * std::sin(phi), lz };
				const Vec3 a = f(l, v), b = f(v, l);
				const double scale = (std::max)(MaxComponent(a), MaxComponent(b)) + 0.02;
				worst = (std::max)(worst, MaxAbs(a - b) / scale);
			}
		}
		return worst;
	}

	// The fit's view of a kind: parameters (a registered kind's record from EncodeRecord) over a few bases.
	std::vector<SlabParameters> FitCases(const ClosureKindModel& kind) {
		std::vector<SlabParameters> out;
		if (kind.Id() == ClosureKind::Fuzz) {
			for (const auto& [color, roughness] : { std::pair{ Vec3{ 0.8, 0.3, 0.3 }, 0.4 }, std::pair{ Vec3{ 1.0, 1.0, 1.0 }, 0.8 }, std::pair{ Vec3{ 0.2, 0.5, 0.9 }, 0.2 } }) {
				SlabParameters p;
				p.kind = ClosureKind::Fuzz;
				p.diffuseAlbedo = color;
				p.roughness = roughness;
				p.f0 = Splat(0.0);
				p.f90 = Splat(0.0);
				out.push_back(p);
			}
			return out;
		}
		SlabParameters dielectric;
		dielectric.diffuseAlbedo = { 0.6, 0.5, 0.4 };
		dielectric.roughness = 0.4;
		SlabParameters metal;
		metal.diffuseAlbedo = Splat(0.0);
		metal.f0 = { 0.9, 0.6, 0.3 };
		metal.roughness = 0.25;
		SlabParameters rough;
		rough.diffuseAlbedo = { 0.3, 0.6, 0.8 };
		rough.f0 = Splat(0.05);
		rough.roughness = 0.85;
		rough.diffuseRoughness = 0.5;
		for (SlabParameters p : { dielectric, metal, rough }) {
			p.kind = kind.Id();
			if (IsRegisteredKindId(uint32_t(kind.Id()))) {
				p.kindRecord = kind.EncodeRecord(std::vector<double>{ 0.3, 1.0, 0.5, 0.25 });
			}
			out.push_back(p);
		}
		return out;
	}

	Vec3 AlbedoOf(const SlabTables& t, const SlabParameters& p, double mu) {
		const SurfaceClosure c = MakeKindClosure(p);
		return KindOf(c).Albedo(t, c, mu).Total();
	}

	Vec3 AverageOf(const SlabTables& t, const SlabParameters& p) {
		const SurfaceClosure c = MakeKindClosure(p);
		return KindOf(c).AverageAlbedo(t, c).Total();
	}

	// ToSlab's albedo error against the kind's own, and the energy of a merge of two Mix siblings of the kind.
	void CheckFit(const SlabTables& t, const ClosureKindModel& kind) {
		const std::vector<SlabParameters> cases = FitCases(kind);
		const std::string name(kind.Name());
		double toSlab = 0.0, merge = 0.0;
		for (size_t i = 0; i < cases.size(); ++i) {
			NormalFormClosure c;
			c.parameters = cases[i];
			const NormalFormClosure s = ToSlab(t, c);
			Check(s.parameters.kind == ClosureKind::Slab, name + ": ToSlab gives a Slab closure");
			const std::string at = name + " case " + std::to_string(i);
			g_toSlabNormal.Add((std::max)(0.0, MaxComponent(AlbedoOf(t, s.parameters, 1.0) - AlbedoOf(t, c.parameters, 1.0))), at);
			for (double mu : { 0.1, 0.3, 0.6 }) {
				const Vec3 d = AlbedoOf(t, s.parameters, mu) - AlbedoOf(t, c.parameters, mu);
				toSlab = (std::max)(toSlab, MaxAbs(d));
				g_toSlabDirectional.Add((std::max)(0.0, MaxComponent(d)), at + " mu " + std::to_string(mu));
			}
			g_toSlabAverage.Add((std::max)(0.0, MaxComponent(AverageOf(t, s.parameters) - AverageOf(t, c.parameters))), at);
			for (size_t j = i + 1; j < cases.size(); ++j) {
				for (const double wa : { 0.5, 0.2 }) {
					NormalFormClosure a = c, b;
					b.parameters = cases[j];
					a.weight = wa;
					b.weight = 1.0 - wa;
					const NormalFormClosure m = MergeClosures(t, a, b);
					const std::string pair = name + " cases " + std::to_string(i) + "," + std::to_string(j) + " w " + std::to_string(wa);
					const Vec3 mean = AverageOf(t, a.parameters) * a.weight + AverageOf(t, b.parameters) * b.weight;
					g_mergeAverage.Add((std::max)(0.0, MaxComponent(AverageOf(t, m.parameters) - mean)), pair);
					for (double mu : { 0.1, 0.3, 0.6, 1.0 }) {
						const Vec3 directional = AlbedoOf(t, a.parameters, mu) * a.weight + AlbedoOf(t, b.parameters, mu) * b.weight;
						const double e = (std::max)(0.0, MaxComponent(AlbedoOf(t, m.parameters, mu) - directional));
						merge = (std::max)(merge, e);
						g_mergeDirectional.Add(e, pair + " mu " + std::to_string(mu));
					}
				}
			}
		}
		std::printf("  ToSlab albedo error %.3g, merge albedo excess %.3g\n", toSlab, merge);
	}

	void CheckClosureKind(const SlabTables& t, const ClosureKindModel& kind) {
		const std::vector<SurfaceClosure> examples = kind.ExampleClosures();
		Check(!examples.empty(), std::string(kind.Name()) + ": no example closures");
		std::vector<double> gx, gw;
		GaussLegendre(64, gx, gw);
		double kindAlbedo = 0.0, kindAverage = 0.0;
		for (size_t e = 0; e < examples.size(); ++e) {
			const SurfaceClosure& c = examples[e];
			const std::string name = std::string(kind.Name()) + " example " + std::to_string(e);
			Check(c.kind == kind.Id(), name + ": example of another kind");
			// Albedo against the kind's own sampler, per lobe.
			for (double muV : { 0.08, 0.3, 0.6, 0.9, 1.0 }) {
				const Vec3 v = Direction(muV, 0.7);
				const SurfaceResponse closed = kind.Albedo(t, c, muV);
				Vec3 estimate[kLobesPerClosure];
				const uint32_t n = 128;
				for (uint32_t lobe = 0; lobe < kLobesPerClosure; ++lobe) {
					if (!kind.LobeEligible(c, lobe)) continue;
					for (uint32_t a = 0; a < n; ++a) {
						for (uint32_t b = 0; b < n; ++b) {
							const Vec3 l = kind.SampleLocal(t, c, v, (a + 0.5) / n, (b + 0.5) / n, lobe);
							const double pdf = kind.PdfLocal(t, c, l, v, lobe);
							// The transmission lobe's directions are below the horizon (OP10.4).
							const double mu = lobe == kTransmissionLobe ? -l.z : l.z;
							if (mu > 0.0) Check(pdf > 0.0, name + ": a sampled direction on its lobe's side has pdf 0");
							if (mu <= 0.0 || !(pdf > 0.0)) continue;
							const SurfaceResponse f = kind.EvaluateLocal(t, c, l, v);
							estimate[lobe] += (lobe == kSpecularLobe ? f.specular : lobe == kDiffuseLobe ? f.diffuse : f.transmission) * (mu / pdf);
						}
					}
					estimate[lobe] = estimate[lobe] * (1.0 / (double(n) * n));
				}
				const std::string at = name + " mu_v " + std::to_string(muV);
				const double albedoError = (std::max)({ MaxAbs(estimate[kSpecularLobe] - closed.specular), MaxAbs(estimate[kDiffuseLobe] - closed.diffuse),
					MaxAbs(estimate[kTransmissionLobe] - closed.transmission) });
				Check(kind.Transmits() || (MaxAbs(closed.transmission) == 0.0 && !kind.LobeEligible(c, kTransmissionLobe)),
					at + ": a kind that does not transmit has a transmission albedo or lobe");
				kindAlbedo = (std::max)(kindAlbedo, albedoError);
				(kind.Id() == ThinMediumKind().Id() ? g_mediumAlbedo : g_albedo).Add(albedoError, at);
				Check(MaxComponent(closed.Total()) <= 1.0 + 1.0e-3 && MinComponent(closed.diffuse) >= 0.0 && MinComponent(closed.specular) >= 0.0,
					at + ": albedo outside [0, 1]");
				// Zero below either horizon; a transmitting kind's transmission alone below the light's.
				const SurfaceResponse below = kind.EvaluateLocal(t, c, Direction(-0.4, 1.0), v);
				Check(MaxAbs(kind.Transmits() ? below.diffuse + below.specular : below.Total()) == 0.0, at + ": a reflection below the light's horizon");
				Check(MaxAbs(kind.EvaluateLocal(t, c, Direction(0.4, 1.0), v).transmission) == 0.0, at + ": a transmission above the light's horizon");
				Check(MaxAbs(kind.EvaluateLocal(t, c, Direction(0.5, 2.0), Direction(-0.3, 0.7)).Total()) == 0.0, at + ": a response below the view's horizon");
				Check(kind.GuideInverseEss(t, c, muV) >= 1.0 - 1.0e-9 && std::isfinite(kind.GuideInverseEss(t, c, muV)), at + ": 1 / Ess below 1");
			}
			// Sampling histogram against the pdf, per eligible lobe, at two views.
			for (double muV : { 0.35, 0.85 }) {
				const Vec3 v = Direction(muV, 0.4);
				for (uint32_t lobe = 0; lobe < kLobesPerClosure; ++lobe) {
					if (!kind.LobeEligible(c, lobe)) continue;
					constexpr int kMuBins = 8, kPhiBins = 8;
					constexpr uint32_t kSamples = 1u << 20;
					std::vector<double> counts(kMuBins * kPhiBins, 0.0);
					std::mt19937_64 rng(1234 + e * 7 + lobe);
					std::uniform_real_distribution<double> uniform(0.0, 1.0);
					uint32_t inside = 0;
					for (uint32_t i = 0; i < kSamples; ++i) {
						const Vec3 l = kind.SampleLocal(t, c, v, uniform(rng), uniform(rng), lobe);
						const double side = lobe == kTransmissionLobe ? -1.0 : 1.0; // the transmission lobe's bins are below
						if (side * l.z <= 0.0) continue;
						++inside;
						const int mb = (std::min)(kMuBins - 1, int(side * l.z * kMuBins));
						double phi = std::atan2(l.y, l.x);
						if (phi < 0.0) phi += 2.0 * kPi;
						const int pb = (std::min)(kPhiBins - 1, int(phi / (2.0 * kPi) * kPhiBins));
						counts[mb * kPhiBins + pb] += 1.0;
					}
					double worst = 0.0;
					for (int mb = 0; mb < kMuBins; ++mb) {
						for (int pb = 0; pb < kPhiBins; ++pb) {
							// The pdf over the bin: midpoint rule on a 24 x 24 grid (d omega = d mu d phi).
							constexpr int kSub = 24;
							double p = 0.0;
							for (int i = 0; i < kSub; ++i) {
								for (int j = 0; j < kSub; ++j) {
									const double mu = (mb + (i + 0.5) / kSub) / kMuBins;
									const double phi = (pb + (j + 0.5) / kSub) / kPhiBins * 2.0 * kPi;
									p += kind.PdfLocal(t, c, Direction(lobe == kTransmissionLobe ? -mu : mu, phi), v, lobe);
								}
							}
							p *= (1.0 / kMuBins) * (2.0 * kPi / kPhiBins) / (kSub * kSub);
							const double observed = counts[mb * kPhiBins + pb] / kSamples;
							// 4 sigma of the count, plus 2% of the bin for the midpoint rule over sharp lobes.
							const double allowance = 4.0 * std::sqrt((std::max)(p, 1.0e-7) / kSamples) + 0.02 * p + 2.0e-5;
							worst = (std::max)(worst, std::abs(observed - p) / allowance);
						}
					}
					(void)inside;
					g_histogram.Add(worst, name + " lobe " + std::to_string(lobe) + " mu_v " + std::to_string(muV));
				}
			}
			// The average albedo against quadrature of the closed form.
			{
				Vec3 quad;
				for (size_t i = 0; i < gx.size(); ++i) quad += kind.Albedo(t, c, gx[i]).Total() * (2.0 * gx[i] * gw[i]);
				kindAverage = (std::max)(kindAverage, MaxAbs(quad - kind.AverageAlbedo(t, c).Total()));
				g_average.Add(MaxAbs(quad - kind.AverageAlbedo(t, c).Total()), name);
			}
			// Under every cover kind's examples: the layered surface stays within the furnace.
			for (const CoverKindModel* coverKind : CoverKinds()) {
				for (const SurfaceCover& cover : coverKind->ExampleCovers()) {
					EvaluatedSurface s;
					SurfaceClosure under = c;
					under.cover = 0;
					s.closures.push_back(under);
					s.covers.push_back(cover);
					const SlabSurfaceModel model(t, s);
					for (double muV : { 0.1, 0.5, 1.0 }) {
						const Vec3 v = Direction(muV, 0.3);
						const Vec3 a = IntegratedAlbedo(model, v);
						const Vec3 closed = model.DirectionalAlbedo(v).Total();
						const std::string at = name + " under " + std::string(coverKind->Name()) + " mu_v " + std::to_string(muV);
						Check(Finite(a) && MinComponent(a) >= 0.0 && Finite(closed) && MinComponent(closed) >= 0.0,
							at + ": layered albedo not finite and non-negative");
						g_furnace.Add((std::max)(0.0, MaxComponent(a) - 1.0), at);
						g_layeredAlbedo.Add(MaxAbs(closed - a), at);
					}
				}
			}
			// Reciprocity of the closure alone and under each cover kind's examples (SlabSurfaceModel's Evaluate is f cos).
			Worst& reciprocity = g_reciprocity;
			reciprocity.Add(Asymmetry([&](Vec3 l, Vec3 v) { return kind.EvaluateLocal(t, c, l, v).Total(); }), name);
			// Under transmission (OP10.5) f_t(l, v) = f_t(-v, -l): with the light mirrored below, swapping the two is that exchange
			// turned half a turn about the normal, which an isotropic kind does not see.
			if (kind.Transmits())
				reciprocity.Add(Asymmetry([&](Vec3 l, Vec3 v) { return kind.EvaluateLocal(t, c, { l.x, l.y, -l.z }, v).Total(); }),
					name + " transmission");
			for (const CoverKindModel* coverKind : CoverKinds()) {
				for (const SurfaceCover& cover : coverKind->ExampleCovers()) {
					EvaluatedSurface s;
					SurfaceClosure under = c;
					under.cover = 0;
					s.closures.push_back(under);
					s.covers.push_back(cover);
					const SlabSurfaceModel model(t, s);
					reciprocity.Add(Asymmetry([&](Vec3 l, Vec3 v) { return model.Evaluate(l, v).Total() * (1.0 / l.z); }),
						name + " under " + std::string(coverKind->Name()));
				}
			}
			// A registered kind is built from a Slab closure (closure 0 of an extension pixel).
			if (IsRegisteredKindId(uint32_t(kind.Id()))) {
				SlabParameters p;
				p.diffuseAlbedo = { 0.5, 0.4, 0.3 };
				const SurfaceClosure base = MakeSlabClosure(p, Normalize({ 0.1, -0.2, 1.0 }), 0.75, 1);
				const SurfaceClosure from = kind.FromBase(base, kind.EncodeRecord(std::vector<double>{ 0.3, 1.0, 0.5, 0.25 }));
				Check(from.kind == kind.Id() && from.cover == base.cover && from.weight == base.weight && MaxAbs(from.normal - base.normal) == 0.0,
					std::string(kind.Name()) + ": FromBase does not keep the base's id, normal, weight and cover");
			}
		}
		std::printf("  albedo error %.3g, average albedo error %.3g\n", kindAlbedo, kindAverage);
	}

	void CheckCovers(const SlabTables& t, const CoverKindModel& kind, const std::vector<SurfaceCover>& examples, const std::string& what) {
		std::vector<double> gx, gw;
		GaussLegendre(64, gx, gw);
		for (size_t e = 0; e < examples.size(); ++e) {
			const SurfaceCover& c = examples[e];
			const std::string name = std::string(kind.Name()) + " " + what + " " + std::to_string(e);
			Check(c.kind == kind.Id(), name + ": example of another kind");
			Vec3 crossing;
			for (size_t i = 0; i < gx.size(); ++i) {
				const Vec3 tau = kind.Transmission(t, c, gx[i]);
				Check(Finite(tau) && MinComponent(tau) >= 0.0 && MaxComponent(tau) <= 1.0, name + ": transmission outside [0, 1]");
				crossing += tau * (2.0 * gx[i] * gw[i]);
			}
			const Vec3 roundTrip = kind.MeanRoundTrip(t, c);
			Check(Finite(roundTrip) && MinComponent(roundTrip) >= 0.0 && MaxComponent(roundTrip) <= 1.0, name + ": mean round trip outside [0, 1]");
			const Vec3 excess = roundTrip - crossing * crossing;
			g_meanRoundTrip.Add((std::max)(0.0, MaxComponent(excess)), name);
			std::printf("  %s: mean round trip %.4f, exact crossings squared %.4f\n", name.c_str(), MaxComponent(roundTrip), MaxComponent(crossing * crossing));
			for (Vec3 belowDiffuse : { Vec3{ 0.0, 0.0, 0.0 }, Vec3{ 0.5, 0.3, 0.1 }, Vec3{ 1.0, 1.0, 1.0 } }) {
				for (Vec3 belowSpecular : { Vec3{ 0.0, 0.0, 0.0 }, Vec3{ 0.04, 0.04, 0.04 }, Vec3{ 0.9, 0.9, 0.9 } }) {
					const double spread = belowSpecular.x > 0.5 ? 0.7 : 0.0; // SlabCompose.h LobeSpread
					const CoverScale g = kind.Interreflection(t, c, belowDiffuse, belowSpecular, belowSpecular * spread);
					Check(Finite(g.diffuse) && Finite(g.specular) && Finite(g.emission) && MinComponent(g.diffuse) >= 0.0 && MinComponent(g.specular) >= 0.0
							&& MinComponent(g.emission) >= 0.0,
						name + ": interreflection not finite and non-negative");
				}
			}
			const double roughness = kind.Roughness(t, c);
			Check(std::isfinite(roughness) && roughness >= 0.0 && roughness <= 1.0, name + ": roughness outside [0, 1]");
		}
	}

	void CheckCoverKind(const SlabTables& t, const CoverKindModel& kind) {
		const std::vector<SurfaceCover> examples = kind.ExampleCovers();
		Check(!examples.empty(), std::string(kind.Name()) + ": no example covers");
		CheckCovers(t, kind, examples, "example");
	}

	// A closure kind's cover role: the cover each example makes in a top, as a medium (T(1) 0.8) and as an opaque closure.
	void CheckCoverRole(const SlabTables& t, const ClosureKindModel& kind) {
		size_t made = 0;
		for (const SurfaceClosure& c : kind.ExampleClosures()) {
			// A kind with its own role makes its cover from its closure; any other kind's is the Slab rule on its base Slab closure
			// (MakeClosureCover).
			const bool own = kind.Id() == ClosureKind::Fuzz || kind.CoverModel() != nullptr;
			SurfaceClosure closure = own || kind.Id() == ClosureKind::Slab ? c : MakeSlabClosure(SlabParameters{}, c.normal);
			const ClosureKindModel& role = own ? kind : KindOf(ClosureKind::Slab);
			for (double transmittance : { 0.8, 0.0 }) {
				closure.transmittance = Splat(kind.Id() == ClosureKind::Fuzz ? 1.0 : transmittance);
				const SurfaceCover cover = role.MakeCover(closure, 1.0, 0.75, kSurfaceNoCover);
				Check(cover.coverage == 1.0 && cover.weight == 0.75 && cover.parent == kSurfaceNoCover,
					std::string(kind.Name()) + ": MakeCover does not keep the coverage, weight and parent");
				const CoverKindModel* coverKind = nullptr;
				try {
					coverKind = &KindOf(cover.kind);
				} catch (const std::exception&) {
					coverKind = nullptr;
				}
				Check(coverKind != nullptr, std::string(kind.Name()) + ": its cover role makes a cover of an unknown kind");
				if (coverKind == nullptr) continue;
				Check(kind.CoverModel() == nullptr || coverKind == kind.CoverModel(), std::string(kind.Name()) + ": its cover is not its CoverModel's kind");
				CheckCovers(t, *coverKind, { cover }, std::string("role of ") + std::string(kind.Name()));
				++made;
			}
		}
		std::printf("  cover role: %zu covers checked\n", made);
	}

	void CheckExtensionKind(const ExtensionKindModel& kind) {
		const std::vector<SurfaceExtension> examples = kind.ExampleExtensions();
		Check(!examples.empty(), std::string(kind.Name()) + ": no example extensions");
		Check(kind.Units() == 1 || kind.Units() == 2, std::string(kind.Name()) + ": Units() is not 1 or 2");
		// Encode of the parameters' defaults: only the declared words, the strength bits clear, PayloadOf finite.
		std::vector<double> defaults;
		for (const KindRecordInput& input : kind.ParameterInputs()) {
			for (uint32_t c = 0; c < input.components; ++c) defaults.push_back(input.defaultValue[c]);
		}
		// Up to kExtensionParameterFloats (OP10.4: INTERIOR packs eight into one unit).
		Check(defaults.size() <= kExtensionParameterFloats, std::string(kind.Name()) + ": more parameters than an extension carries");
		const KindWords words = kind.Encode(defaults);
		for (uint32_t k = 4 * kind.Units(); k < words.size(); ++k) Check(words[k] == 0u, std::string(kind.Name()) + ": Encode writes past its units");
		Check((words[kind.Id() == ExtensionKind::Glint ? 1 : 0] >> 26) == 0u, std::string(kind.Name()) + ": Encode writes the strength bits");
		for (double v : kind.PayloadOf(words)) Check(std::isfinite(v), std::string(kind.Name()) + ": PayloadOf is not finite");
		std::vector<double> gx, gw;
		GaussLegendre(48, gx, gw);
		const LocalFrame up = MakeLocalFrame({ 0.0, 0.0, 1.0 }); // the examples are in the local frame of a +z normal
		for (size_t e = 0; e < examples.size(); ++e) {
			const SurfaceExtension& d = examples[e];
			const std::string name = std::string(kind.Name()) + " example " + std::to_string(e);
			Check(d.kind == kind.Id(), name + ": example of another kind");
			// Fresnel and Frame (OP9.5b): factors finite and non-negative, the frame orthonormal about the normal, and Bake at
			// strength 0 the closure's parameters unchanged and at strength 1 in range.
			if (kind.Interface() == ExtensionInterface::Fresnel || kind.Interface() == ExtensionInterface::Frame) {
				SlabParameters p;
				p.diffuseAlbedo = { 0.5, 0.4, 0.3 };
				p.f0 = { 0.9, 0.6, 0.5 };
				p.f90 = Splat(1.0);
				p.roughness = 0.4;
				const SlabParameters same = kind.Bake(d, 0.0, p);
				Check(Length(same.f0 - p.f0) < 1.0e-9 && Length(same.f90 - p.f90) < 1.0e-9 && std::abs(same.roughness - p.roughness) < 1.0e-9,
					name + ": Bake at strength 0 changes the closure");
				const SlabParameters baked = kind.Bake(d, 1.0, p);
				for (int c = 0; c < 3; ++c) {
					Check(std::isfinite(baked.f0[c]) && baked.f0[c] >= 0.0 && baked.f0[c] <= 1.0, name + ": baked F0 out of range");
				}
				Check(std::isfinite(baked.roughness) && baked.roughness >= 0.0 && baked.roughness <= 1.0, name + ": baked roughness out of range");
			}
			if (kind.Interface() == ExtensionInterface::Fresnel) {
				for (const Vec3 f0 : { Splat(0.04), Vec3{ 0.95, 0.64, 0.54 } }) {
					for (int i = 0; i <= 32; ++i) {
						const Vec3 f = kind.FresnelFactor(d, f0, Splat(1.0), i / 32.0);
						for (int c = 0; c < 3; ++c) Check(std::isfinite(f[c]) && f[c] >= 0.0, name + ": Fresnel factor not finite and non-negative");
					}
				}
				continue;
			}
			if (kind.Interface() == ExtensionInterface::Frame) {
				for (const Vec3 n : { Vec3{ 0.0, 0.0, 1.0 }, Normalize(Vec3{ 0.3, -0.4, 0.866 }), Normalize(Vec3{ -0.7, 0.1, -0.2 }) }) {
					const LocalFrame f = kind.TangentFrame(d, MakeLocalFrame(n));
					Check(Length(f.n - n) < 1.0e-12 && std::abs(Dot(f.t, n)) < 1.0e-9 && std::abs(Length(f.t) - 1.0) < 1.0e-9 && Length(f.b - Cross(n, f.t)) < 1.0e-9,
						name + ": TangentFrame is not orthonormal about the normal");
				}
				for (double alpha : { 0.05, 0.3, 0.8 }) {
					for (int i = 0; i < 64; ++i) {
						const double m = kind.FrameModulation(d, alpha, Direction(std::cos(0.5 * kPi * (i + 0.5) / 64.0), 0.37 * i),
							Direction(std::cos(0.5 * kPi * (63.5 - i) / 64.0), 1.1 + 0.53 * i));
						Check(std::isfinite(m) && m >= 0.0, name + ": frame modulation not finite and non-negative");
					}
				}
				continue;
			}
			// Interior (OP10.4): the medium finite, non-negative, g in [-1, 1]; Encode of its parameters back through PayloadOf
			// within the 16-bit codes' 0.2%; and lighting never reads it (no Distribution, Fresnel or Frame role).
			if (kind.Interface() == ExtensionInterface::Interior) {
				const SurfaceInterior m = kind.Interior(d);
				for (int c = 0; c < 3; ++c) {
					Check(std::isfinite(m.sigmaA[c]) && m.sigmaA[c] >= 0.0 && std::isfinite(m.sigmaS[c]) && m.sigmaS[c] >= 0.0,
						name + ": interior coefficients not finite and non-negative");
				}
				Check(std::isfinite(m.g) && m.g >= -1.0 && m.g <= 1.0, name + ": interior anisotropy outside [-1, 1]");
				std::vector<double> parameters = { m.sigmaA[0], m.sigmaA[1], m.sigmaA[2], m.sigmaS[0], m.sigmaS[1], m.sigmaS[2], m.g,
					m.thinWalled ? 1.0 : 0.0 };
				// A subsurface (OP10.6) takes OpenPBR's parameters, not the coefficients: its weight, A, the mean free path and g.
				if (m.subsurfaceWeight > 0.0) {
					parameters = { m.subsurfaceWeight, m.subsurfaceAlbedo[0], m.subsurfaceAlbedo[1], m.subsurfaceAlbedo[2],
						1.0 / (m.sigmaA[0] + m.sigmaS[0]), 1.0 / (m.sigmaA[1] + m.sigmaS[1]), 1.0 / (m.sigmaA[2] + m.sigmaS[2]), m.g };
				}
				parameters.resize(defaults.size(), 0.0);
				SurfaceExtension back = d;
				back.payload = kind.PayloadOf(kind.Encode(parameters));
				const SurfaceInterior r = kind.Interior(back);
				if (m.subsurfaceWeight > 0.0) {
					// Near albedo 1, sigma_a is a small difference of the coded sigma_t and sigma_s: what round-trips is A and sigma_t.
					for (int c = 0; c < 3; ++c) {
						const double t = m.sigmaA[c] + m.sigmaS[c], rt = r.sigmaA[c] + r.sigmaS[c];
						Check(std::abs(rt - t) <= 4.0e-3 * t && std::abs(r.subsurfaceAlbedo[c] - m.subsurfaceAlbedo[c]) <= 5.0e-3,
							name + ": subsurface extinction or albedo does not round-trip");
					}
					Check(std::abs(r.subsurfaceWeight - m.subsurfaceWeight) <= 1.0 / 511.0 && std::abs(r.g - m.g) <= 1.0 / 32767.0 && !r.thinWalled,
						name + ": subsurface weight, anisotropy or thin-walled does not round-trip");
					continue;
				}
				for (int c = 0; c < 3; ++c) {
					Check(std::abs(r.sigmaA[c] - m.sigmaA[c]) <= 2.0e-3 * m.sigmaA[c] + 1.0e-30 && std::abs(r.sigmaS[c] - m.sigmaS[c]) <= 2.0e-3 * m.sigmaS[c] + 1.0e-30,
						name + ": interior coefficients do not round-trip within 0.2%");
				}
				Check(std::abs(r.g - m.g) <= 1.0 / 32767.0 && r.thinWalled == m.thinWalled, name + ": interior anisotropy or thin-walled does not round-trip");
				continue;
			}
			if (kind.Interface() != ExtensionInterface::Distribution) continue;
			for (double alpha : { 0.05, 0.3, 0.8 }) {
				for (int i = 0; i < 64; ++i) {
					const Vec3 h = Direction(std::cos(0.5 * kPi * (i + 0.5) / 64.0), 0.37 * i);
					const double m = kind.Modulation(d, alpha, h, up);
					Check(std::isfinite(m) && m >= 0.0, name + ": modulation not finite and non-negative");
				}
				Check(kind.Modulation(d, alpha, Direction(-0.3, 1.0), up) == 0.0, name + ": modulation below the horizon");
			}
			// Mean 1 under the GGX D it modulates (projected: D(h) h.z integrates to 1), at a rough alpha for the registered kinds
			// (a glint's mean holds over its footprint's lattice, SlabGlintTests, not at one lattice point).
			if (IsRegisteredKindId(uint32_t(kind.Id()))) {
				const double alpha = 0.5, a2 = alpha * alpha;
				double mean = 0.0;
				constexpr int kPhi = 256;
				for (size_t i = 0; i < gx.size(); ++i) {
					const double mu = gx[i];
					const double d2 = mu * mu * (a2 - 1.0) + 1.0;
					const double D = a2 / (kPi * d2 * d2);
					for (int j = 0; j < kPhi; ++j) {
						mean += D * mu * kind.Modulation(d, alpha, Direction(mu, 2.0 * kPi * (j + 0.5) / kPhi), up) * gw[i] * (2.0 * kPi / kPhi);
					}
				}
				Check(std::abs(mean - 1.0) < 1.0e-3, name + ": modulation mean " + std::to_string(mean) + ", not 1");
			}
		}
	}

} // namespace

int main() {
	try {
		example_kinds::RegisterExampleKinds({});
		RegisterClosureKind(kTestVeil, kind_modules::kTests);
		RegisterClosureKind(kTestTranslucent, kind_modules::kTests);
		RegisterExtensionKind(kTestRipple, kind_modules::kTests);
		RegisterExtensionKind(ThinFilmExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(AnisotropyExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(F82Extension(), kind_modules::kMaterials);
		RegisterExtensionKind(InteriorExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(DiffuseTransmissionExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(SubsurfaceExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(SpecularTransmissionExtension(), kind_modules::kMaterials);
		RegisterClosureKind(ThinMediumKind(), kind_modules::kMaterials); // D139: the materials module's thin scattering medium (id 19) and its cover role
		CloseKindRegistration();
		Check(KindRegistrationClosed(), "registration closes");
		bool threw = false;
		try {
			RegisterClosureKind(example_kinds::ExternalDiffuseKind(), kind_modules::kExamples);
		}
		catch (const std::logic_error&) {
			threw = true;
		}
		Check(threw, "registering after CloseKindRegistration throws");
		Check(&KindOf(example_kinds::kExternalDiffuseId) == &example_kinds::ExternalDiffuseKind(), "KindOf finds the registered kind");
		Check(FindClosureKind("EXTERNAL_DIFFUSE") == &example_kinds::ExternalDiffuseKind(), "FindClosureKind finds it by name");
		Check(GenerateRegisteredKindsHlsl().find("case SLAB_CLOSURE_KIND_EXTERNAL_DIFFUSE:") != std::string::npos,
			"the registered dispatch has the registered kind");
		Check(FindClosureKind("EXTERNAL_TWO_TONE") == &example_kinds::ExternalTwoToneKind() && example_kinds::ExternalTwoToneKind().RecordWords() == 8,
			"EXTERNAL_TWO_TONE is registered with a 32-byte record");
		Check(FindExtensionKind("EXAMPLE_BRUSH") == &example_kinds::ExampleBrushExtension(), "EXAMPLE_BRUSH is registered");

		const SlabTables& tables = BakedSlabTables(); // the tables the renderer uploads
		Check(&KindOf(static_cast<CoverKind>(31)) == &kTestVeilCover, "registering a closure kind registers its cover role");
		size_t closures = 0, covers = 0, extensions = 0;
		for (const ClosureKindModel* kind : ClosureKinds()) {
			std::printf("closure kind %s (%u)\n", std::string(kind->Name()).c_str(), uint32_t(kind->Id()));
			CheckClosureKind(tables, *kind);
			CheckCoverRole(tables, *kind);
			CheckFit(tables, *kind);
			++closures;
		}
		for (const CoverKindModel* kind : CoverKinds()) {
			std::printf("cover kind %s (%u)\n", std::string(kind->Name()).c_str(), uint32_t(kind->Id()));
			CheckCoverKind(tables, *kind);
			++covers;
		}
		for (const ExtensionKindModel* kind : ExtensionKinds()) {
			std::printf("extension kind %s (%u, %u units)\n", std::string(kind->Name()).c_str(), uint32_t(kind->Id()), kind->Units());
			CheckExtensionKind(*kind);
			++extensions;
		}
		Check(closures == 7, "the built-in closure kinds, the example kinds, TEST_VEIL, TEST_TRANSLUCENT and THIN_MEDIUM");
		Check(extensions == 10, "the glint, EXAMPLE_BRUSH, TEST_RIPPLE, THIN_FILM, ANISOTROPY, F82, INTERIOR, DIFFUSE_TRANSMISSION, SUBSURFACE and SPECULAR_TRANSMISSION");
		{
			// THIN_FILM against the glTF sample renderer's evalIridescence (an independent float64 transcription), at fixture values:
			// (ior, thickness nm, f0, cos theta) -> I.
			struct Point {
				double ior, thickness;
				Vec3 f0;
				double cosTheta;
				Vec3 expected;
			};
			const Point points[] = {
				{ 1.3, 400.0, Splat(0.04), 1.0, { 0.00745647296099, 0.0383517166892, 0.0160382121006 } },
				{ 1.3, 400.0, Splat(0.04), 0.5, { 0.0608343759304, 0.0228908180646, 0.0505085285677 } },
				{ 1.8, 250.0, { 0.95, 0.64, 0.54 }, 0.8, { 0.859818910149, 0.286118266816, 0.517251428563 } },
				{ 1.1, 900.0, Splat(0.04), 0.2, { 0.0226555934838, 0.293103210905, 0.529715969066 } },
			};
			double worst = 0.0;
			for (const Point& q : points) worst = (std::max)(worst, Length(ThinFilmFresnel(q.ior, q.thickness, q.f0, q.cosTheta) - q.expected));
			Check(worst < 1.0e-9, "THIN_FILM against the sample renderer: " + std::to_string(worst));
			// At factor 0 (KHR's weight) the factor is 1: the base's Fresnel.
			const ExtensionKindModel& film = ThinFilmExtension();
			const SurfaceExtension off = MakeThinFilmExtension(0.0, 400.0, 1.3);
			const Vec3 one = film.FresnelFactor(off, Splat(0.04), Splat(1.0), 0.6);
			Check(one.x == 1.0 && one.y == 1.0 && one.z == 1.0, "THIN_FILM at factor 0 is the base's Fresnel");
			// ANISOTROPY: strength 0 is the isotropic lobe; a half vector along the tangent sees the stretched (rougher) lobe's
			// wider D, one along the bitangent the narrower one.
			const ExtensionKindModel& aniso = AnisotropyExtension();
			const Vec3 n = Normalize(Vec3{ 0.3, -0.4, 0.866 });
			const SurfaceExtension flat = MakeAnisotropyExtension(0.0, { 1.0, 0.2, 0.0 });
			const SurfaceExtension e = MakeAnisotropyExtension(0.8, { 1.0, 0.2, 0.0 });
			const LocalFrame frame = aniso.TangentFrame(e, MakeLocalFrame(n));
			const Vec3 v = Normalize(Vec3{ 0.0, 0.0, 1.0 });
			const auto reflect = [&](Vec3 h) { return h * (2.0 * Dot(v, h)) - v; };
			const Vec3 alongH = Normalize(Vec3{ 0.5, 0.0, 0.866 }), acrossH = Normalize(Vec3{ 0.0, 0.5, 0.866 });
			const double along = aniso.FrameModulation(e, 0.09, reflect(alongH), v);
			const double across = aniso.FrameModulation(e, 0.09, reflect(acrossH), v);
			Check(aniso.FrameModulation(flat, 0.09, reflect(alongH), v) == 1.0, "ANISOTROPY at strength 0 is the isotropic lobe");
			Check(along > 1.0 && across < 1.0, "ANISOTROPY: along the tangent " + std::to_string(along) + ", across " + std::to_string(across));
			std::printf("  THIN_FILM against the sample renderer: worst %.3g; ANISOTROPY along %.4f across %.4f; tangent (%.3f %.3f %.3f)\n", worst, along,
				across, frame.t.x, frame.t.y, frame.t.z);
		}
		{
			// EXAMPLE_BRUSH measures phi_h from its world direction's projection into the closure's tangent plane: under a tilted
			// normal, S is 1 + a along that projection, 1 - a across it, and 1 when the direction is the normal.
			const Vec3 n = Normalize(Vec3{ 0.3, -0.4, 0.866 });
			const LocalFrame frame = MakeLocalFrame(n);
			const ExtensionKindModel& brush = example_kinds::ExampleBrushExtension();
			const SurfaceExtension e = example_kinds::MakeExampleBrushExtension(0.7, { 1.0, 0.2, 0.0 });
			const Vec3 d = frame.ToLocal({ e.payload[1], e.payload[2], e.payload[3] });
			const Vec3 t = Normalize(Vec3{ d.x, d.y, 0.0 }), b = { -t.y, t.x, 0.0 };
			const double along = brush.Modulation(e, 0.3, Normalize(t * 0.6 + Vec3{ 0.0, 0.0, 0.8 }), frame);
			const double across = brush.Modulation(e, 0.3, Normalize(b * 0.6 + Vec3{ 0.0, 0.0, 0.8 }), frame);
			const SurfaceExtension normal = example_kinds::MakeExampleBrushExtension(0.7, n);
			const double parallel = brush.Modulation(normal, 0.3, Normalize(Vec3{ 0.5, 0.1, 0.8 }), frame);
			Check(std::abs(along - 1.7) < 1.0e-4 && std::abs(across - 0.3) < 1.0e-4 && std::abs(parallel - 1.0) < 1.0e-3,
				"EXAMPLE_BRUSH in a tilted frame: along " + std::to_string(along) + ", across " + std::to_string(across) + ", parallel " +
					std::to_string(parallel));
			std::printf("  EXAMPLE_BRUSH tilted frame: along %.6f across %.6f parallel %.6f\n", along, across, parallel);
		}
		for (const Worst* w : { &g_albedo, &g_mediumAlbedo, &g_histogram, &g_average, &g_furnace, &g_layeredAlbedo, &g_meanRoundTrip, &g_toSlabNormal, &g_toSlabDirectional,
				 &g_toSlabAverage, &g_mergeAverage, &g_mergeDirectional, &g_reciprocity }) {
			std::printf("  %-16s worst %.3g (tolerance %.3g) at %s\n", w->name, w->worst, w->tolerance, w->where.c_str());
		}
		std::printf("%zu closure, %zu cover, %zu extension kinds\n", closures, covers, extensions);
		if (g_failures != 0) {
			std::printf("SlabKindGenericTests: %d failure(s)\n", g_failures);
			return 1;
		}
		std::puts("SlabKindGenericTests passed");
		return 0;
	}
	catch (const std::exception& e) {
		std::fprintf(stderr, "SlabKindGenericTests failed: %s\n", e.what());
		return 1;
	}
}
