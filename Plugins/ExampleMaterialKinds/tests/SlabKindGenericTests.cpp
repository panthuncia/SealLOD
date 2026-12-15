// SlabKindGenericTests (P5b.5; BasicRenderer's docs/material/Materials_Module_Plan.md stage 11): the checks every slab kind
// must pass, run over every kind in SlabCore's registry, built-in and registered alike. This test registers the example kinds
// defined outside the materials module (EXTERNAL_DIFFUSE, EXTERNAL_TWO_TONE and EXAMPLE_BRUSH, ExampleMaterialKinds/ExampleKinds.h)
// first, so they run beside the built-ins; a module that registers its own kinds runs the same checks by linking this file's
// checks with its registration. EXAMPLE_BRUSH's world direction is also checked against a tilted closure frame.
//
// Closure kinds, at each of the kind's ExampleClosures and a spread of views:
//   albedo       Albedo(mu_v) against a stratified estimate through the kind's own sampler and pdf, per lobe; total <= 1
//   sampling     a histogram of SampleLocal's directions (mu, phi bins) against PdfLocal integrated over each bin
//   pdf          a sampled direction above the horizon has PdfLocal > 0; EvaluateLocal is zero below either horizon
//   average      AverageAlbedo against 2 int Albedo(mu) mu dmu (Gauss-Legendre)
//   layering     the closure under each cover kind's examples (SlabSurfaceModel): directional albedo finite and <= 1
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
// registered paths of both are checked here.

#include <ExampleMaterialKinds/ExampleKinds.h>
#include <SlabCore/SlabKinds.h>
#include <SlabCore/SlabSurface.h>
#include <SlabCore/SlabTables.h>

#include "TestKinds.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace slab;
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
	Worst g_histogram{ "histogram", 1.0 }; // in units of the bin's allowance
	Worst g_average{ "average albedo", 6.0e-3 };
	Worst g_furnace{ "layered furnace", 1.0e-3 };
	Worst g_meanRoundTrip{ "mean round trip", 1.0e-3 }; // its excess over the exact crossings, squared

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
							if (l.z > 0.0) Check(pdf > 0.0, name + ": a sampled direction above the horizon has pdf 0");
							if (l.z <= 0.0 || !(pdf > 0.0)) continue;
							const SurfaceResponse f = kind.EvaluateLocal(t, c, l, v);
							estimate[lobe] += (lobe == kSpecularLobe ? f.specular : f.diffuse) * (l.z / pdf);
						}
					}
					estimate[lobe] = estimate[lobe] * (1.0 / (double(n) * n));
				}
				const std::string at = name + " mu_v " + std::to_string(muV);
				const double albedoError = (std::max)(MaxAbs(estimate[kSpecularLobe] - closed.specular), MaxAbs(estimate[kDiffuseLobe] - closed.diffuse));
				kindAlbedo = (std::max)(kindAlbedo, albedoError);
				g_albedo.Add(albedoError, at);
				Check(MaxComponent(closed.Total()) <= 1.0 + 1.0e-3 && MinComponent(closed.diffuse) >= 0.0 && MinComponent(closed.specular) >= 0.0,
					at + ": albedo outside [0, 1]");
				// Zero below either horizon.
				const SurfaceResponse below = kind.EvaluateLocal(t, c, Direction(-0.4, 1.0), v);
				Check(MaxAbs(below.Total()) == 0.0, at + ": a response below the light's horizon");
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
						if (l.z <= 0.0) continue;
						++inside;
						const int mb = (std::min)(kMuBins - 1, int(l.z * kMuBins));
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
									p += kind.PdfLocal(t, c, Direction(mu, phi), v, lobe);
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
						const Vec3 a = model.DirectionalAlbedo(Direction(muV, 0.3)).Total();
						const std::string at = name + " under " + std::string(coverKind->Name()) + " mu_v " + std::to_string(muV);
						Check(Finite(a) && MinComponent(a) >= 0.0, at + ": layered albedo not finite and non-negative");
						g_furnace.Add((std::max)(0.0, MaxComponent(a) - 1.0), at);
					}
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
				for (Vec3 belowSpecular : { Vec3{ 0.0, 0.0, 0.0 }, Vec3{ 0.04, 0.04, 0.04 }, Vec3{ 0.0, 0.0, 0.0 } }) {
					const CoverScale g = kind.Interreflection(t, c, belowDiffuse, belowSpecular);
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
			CoverSource source;
			source.closure = c;
			source.base = kind.Id() == ClosureKind::Slab || kind.Id() == ClosureKind::Fuzz ? c : MakeSlabClosure(SlabParameters{}, c.normal);
			for (double transmittance : { 0.8, 0.0 }) {
				source.transmittance = Splat(kind.Id() == ClosureKind::Fuzz ? 1.0 : transmittance);
				const SurfaceCover cover = kind.MakeCover(source, 1.0, 0.75, kSurfaceNoCover);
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
		Check(defaults.size() <= 4 * kind.Units(), std::string(kind.Name()) + ": parameters past its words");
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
		RegisterClosureKind(kTestVeil);
		RegisterExtensionKind(kTestRipple);
		CloseKindRegistration();
		Check(KindRegistrationClosed(), "registration closes");
		bool threw = false;
		try {
			RegisterClosureKind(example_kinds::ExternalDiffuseKind());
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
		Check(closures == 5, "the built-in closure kinds, the example kinds and TEST_VEIL");
		Check(extensions == 3, "the glint, EXAMPLE_BRUSH and TEST_RIPPLE");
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
		for (const Worst* w : { &g_albedo, &g_histogram, &g_average, &g_furnace, &g_meanRoundTrip }) {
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
