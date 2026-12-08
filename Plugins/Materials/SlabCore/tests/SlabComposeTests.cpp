// Slab composition tests (docs/material/Slab_Implementation_Plan.md P2.1, P2.2 and the Phase 2 exit gate): coverage limits,
// shared masks, Beer-Lambert through a coat, the aggregated statistics against the enumerated-path reference, a mix as the
// weighted sum of its parts, and the white furnace for a coat over a white base. CPU only.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabCore/SlabCompose.h"
#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabReference.h"
#include "SlabCore/SlabValidate.h"

using namespace slab;

namespace {

	void Require(bool condition, const std::string& message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}

	std::string Fmt(const char* format, double a, double b = 0.0, double c = 0.0, double d = 0.0) {
		char buffer[256];
		std::snprintf(buffer, sizeof(buffer), format, a, b, c, d);
		return buffer;
	}

	// Graphs here are all constants: the sampler is never called.
	const TexelSampler kNoTextures = [](const SlabGraph&, const ValueNode&) { return std::array<double, 4>{}; };

	double MaxRelative(Vec3 a, Vec3 b) {
		const auto rel = [](double x, double y) { return std::abs(x - y) / (std::max)({ std::abs(x), std::abs(y), 1.0e-12 }); };
		return (std::max)({ rel(a.x, b.x), rel(a.y, b.y), rel(a.z, b.z) });
	}

	double MaxAbsolute(Vec3 a, Vec3 b) { return (std::max)({ std::abs(a.x - b.x), std::abs(a.y - b.y), std::abs(a.z - b.z) }); }

	// View and light directions over the upper hemisphere, light azimuths independent of the view.
	std::vector<Vec3> Directions() {
		std::vector<Vec3> out;
		for (double theta : { 0.1, 0.6, 1.0, 1.35 }) {
			for (double phi : { 0.0, 1.3, 2.9, 4.4 }) {
				out.push_back(DirectionFromAngles(theta, phi));
			}
		}
		return out;
	}

	struct Builder {
		SlabGraphBuilder b;

		NodeId Dielectric(Vec3 albedo, double roughness, const char* label = "dielectric") {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(albedo.x, albedo.y, albedo.z);
			d.roughness = b.Constant(roughness);
			return b.Slab(d, label);
		}
		NodeId Metal(Vec3 f0, double roughness) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(0.0, 0.0, 0.0);
			d.f0 = b.Constant(f0.x, f0.y, f0.z);
			d.roughness = b.Constant(roughness);
			return b.Slab(d, "metal");
		}
		// A clear or tinted coat: F0, roughness, transmittance `tint` through `distance` meters.
		NodeId Coat(double f0, double roughness, Vec3 tint, double distance, double f90 = 1.0) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(0.0, 0.0, 0.0);
			d.f0 = b.Constant(f0, f0, f0);
			d.f90 = b.Constant(f90, f90, f90);
			d.roughness = b.Constant(roughness);
			d.mediumTransmittance = b.Constant(tint.x, tint.y, tint.z);
			d.mediumDistance = b.Constant(distance);
			return b.Slab(d, "coat");
		}
		SlabGraph Finish(NodeId root) {
			b.SetRoot(root);
			SlabGraph g = b.Build();
			const auto diagnostics = Validate(g);
			Require(!HasErrors(diagnostics), "invalid test graph:\n" + FormatDiagnostics(g, diagnostics));
			return g;
		}
	};

	SurfaceReference Surface(const SlabGraph& g) { return SurfaceReference(ComposeSurface(g, kNoTextures)); }

	// Largest relative difference between two surfaces' BSDFs over the direction grid.
	double BsdfDifference(const SurfaceReference& a, const SurfaceReference& b) {
		double worst = 0.0;
		for (Vec3 v : Directions()) {
			for (Vec3 l : Directions()) {
				worst = (std::max)(worst, MaxRelative(a.Evaluate(l, v), b.Evaluate(l, v)));
			}
		}
		return worst;
	}

	// The BSDF of a lone slab with the given parameters, as a surface.
	SurfaceReference Alone(const SlabGraph& g, NodeId slabNode) {
		SlabGraph copy = g;
		copy.root = slabNode;
		return Surface(copy);
	}

	void TestCoverageLimits() {
		{
			Builder t;
			const NodeId a = t.Dielectric({ 0.7, 0.4, 0.2 }, 0.4);
			const NodeId zero = t.b.Weight(a, t.b.Constant(0.0));
			const NodeId one = t.b.Weight(a, t.b.Constant(1.0));
			const SlabGraph g = t.Finish(zero);
			const ComposedSurface s = ComposeSurface(g, kNoTextures);
			Require(s.closures.empty() && s.root.coverage == 0.0, "Weight(A, 0) left a closure or coverage");
			Require(MaxAbsolute(s.root.Throughput(), Splat(1.0)) == 0.0, "Weight(A, 0) is not fully transparent");
			SlabGraph g1 = g;
			g1.root = one;
			Require(BsdfDifference(Surface(g1), Alone(g, a)) < 1.0e-12, "Weight(A, 1) differs from A");
		}
		{
			Builder t;
			const NodeId a = t.Dielectric({ 0.7, 0.4, 0.2 }, 0.4);
			const NodeId b = t.Metal({ 0.95, 0.64, 0.54 }, 0.2);
			const NodeId mix0 = t.b.Mix(a, b, t.b.Constant(0.0));
			const NodeId mix1 = t.b.Mix(a, b, t.b.Constant(1.0));
			SlabGraph g = t.Finish(mix0);
			Require(BsdfDifference(Surface(g), Alone(g, a)) < 1.0e-12, "Mix(A, B, 0) differs from A");
			g.root = mix1;
			Require(BsdfDifference(Surface(g), Alone(g, b)) < 1.0e-12, "Mix(A, B, 1) differs from B");
		}
		{
			// An opaque top hides the base: the base's closure is emitted but transfers nothing.
			Builder t;
			const NodeId top = t.Dielectric({ 0.3, 0.3, 0.3 }, 0.5, "opaque top");
			const NodeId base = t.Metal({ 0.95, 0.64, 0.54 }, 0.2);
			SlabGraph g = t.Finish(t.b.Layer(top, base, t.b.Constant(1.0e-3)));
			Require(BsdfDifference(Surface(g), Alone(g, top)) < 1.0e-12, "an opaque top does not hide the base");
		}
		{
			// A zero-thickness reflecting top is not a zero-coverage top; the latter is the base alone.
			Builder t;
			const NodeId coat = t.Coat(0.04, 0.1, Splat(1.0), 1.0e-3);
			const NodeId base = t.Dielectric({ 0.6, 0.6, 0.6 }, 0.6, "base");
			const ValueId zeroThickness = t.b.Constant(0.0);
			const NodeId thin = t.b.Layer(coat, base, zeroThickness);
			const NodeId uncovered = t.b.Layer(t.b.Weight(coat, t.b.Constant(0.0)), base, zeroThickness);
			const NodeId reversed = t.b.Layer(base, coat, t.b.Constant(1.0e-3));
			SlabGraph g = t.Finish(thin);
			const SurfaceReference thinSurface = Surface(g);
			g.root = uncovered;
			const SurfaceReference uncoveredSurface = Surface(g);
			Require(BsdfDifference(uncoveredSurface, Alone(g, base)) < 1.0e-12, "a zero-coverage top is not the base alone");
			const double difference = BsdfDifference(thinSurface, uncoveredSurface);
			Require(difference > 0.05, Fmt("a zero-thickness top matches a zero-coverage one (difference %.3g)", difference));
			g.root = reversed;
			const double reversedDifference = BsdfDifference(Surface(g), thinSurface);
			Require(reversedDifference > 0.05, Fmt("reversing the layers changed nothing (difference %.3g)", reversedDifference));
		}
	}

	void TestSharedMasks() {
		// Two identical 50% masks cover 50% jointly, not 75% (guide §3.4).
		Builder t;
		const NodeId x = t.Coat(0.04, 0.2, Splat(0.8), 1.0e-3);
		const NodeId y = t.Dielectric({ 0.5, 0.5, 0.5 }, 0.5, "y");
		const ValueId shared = t.b.Constant(0.5);
		const ValueId separate = t.b.Constant(0.5); // an equal but distinct value: independent
		const NodeId correlated = t.b.Layer(t.b.Weight(x, shared), t.b.Weight(y, shared), t.b.Constant(1.0e-3));
		const NodeId independent = t.b.Layer(t.b.Weight(x, shared), t.b.Weight(y, separate), t.b.Constant(1.0e-3));
		SlabGraph g = t.Finish(correlated);
		Require(g.nodes[g.nodes[correlated].a].weight == g.nodes[g.nodes[correlated].b].weight, "the builder did not keep the shared weight shared");
		Require(g.nodes[g.nodes[independent].a].weight != g.nodes[g.nodes[independent].b].weight, "the builder merged equal constants");

		CoverageStatistics enumerated;
		const ComposedSurface s = ComposeSurface(g, kNoTextures);
		Require(EnumerateCoverageStatistics(g, kNoTextures, enumerated), "enumeration failed");
		Require(std::abs(s.root.coverage - 0.5) < 1.0e-15 && std::abs(enumerated.coverage - 0.5) < 1.0e-15,
			Fmt("shared masks: coverage %.6f (enumerated %.6f), not 0.5", s.root.coverage, enumerated.coverage));
		Require(MaxAbsolute(s.root.occupied, enumerated.occupied) < 1.0e-15, "shared masks: occupied transmission differs from enumeration");
		// The base, present only where the coat is, always sees the coat: one cover of coverage 1.
		for (const ContextClosure& c : s.closures) {
			if (c.leaf == y) {
				Require(c.covers.size() == 1 && c.covers[0].coverage == 1.0 && std::abs(c.weight - 0.5) < 1.0e-15,
					"shared masks: the base's context is not 'weight 0.5 under a full coat'");
			}
		}

		g.root = independent;
		const ComposedSurface si = ComposeSurface(g, kNoTextures);
		Require(EnumerateCoverageStatistics(g, kNoTextures, enumerated), "enumeration failed");
		Require(std::abs(si.root.coverage - 0.75) < 1.0e-15 && std::abs(enumerated.coverage - 0.75) < 1.0e-15, "independent masks: coverage is not 0.75");

		// A documented approximation failure: a weight shared between a top and a Mix beneath it is composed as
		// independent. The enumerated reference measures the error.
		Builder f;
		const NodeId fx = f.Coat(0.04, 0.2, Splat(0.5), 1.0e-3);
		const NodeId fy = f.Dielectric({ 0.5, 0.5, 0.5 }, 0.5, "y");
		const NodeId fz = f.Coat(0.04, 0.2, Splat(0.9), 1.0e-3);
		const ValueId w = f.b.Constant(0.5);
		SlabGraph fg = f.Finish(f.b.Layer(f.b.Weight(fx, w), f.b.Mix(fy, f.b.Weight(fz, w), f.b.Constant(0.5)), f.b.Constant(1.0e-3)));
		const ComposedSurface fs = ComposeSurface(fg, kNoTextures);
		Require(EnumerateCoverageStatistics(fg, kNoTextures, enumerated), "enumeration failed");
		const double coverageError = fs.root.coverage - enumerated.coverage;
		Require(std::abs(coverageError) > 1.0e-3, "the documented correlated-mask failure case is no longer a failure: update the docs");
		std::printf("  documented approximation failure (weight shared by a top and a mix below): coverage %.4f, enumerated %.4f\n",
			fs.root.coverage, enumerated.coverage);
	}

	void TestBeerLambert() {
		// Tint 0.5 at 1 mm, crossed over 2 mm: T(1) = 0.25. With no reflection (F0 = F90 = 0, IOR 1) tau(mu) = exp(-sigma d / mu).
		Builder t;
		const NodeId coat = t.Coat(0.0, 0.3, Splat(0.5), 1.0e-3, 0.0);
		const NodeId base = t.Dielectric({ 0.5, 0.5, 0.5 }, 0.5, "base");
		const NodeId twoMm = t.b.Layer(coat, base, t.b.Constant(2.0e-3));
		const NodeId halfMm = t.b.Layer(coat, base, t.b.Constant(0.5e-3));
		SlabGraph g = t.Finish(twoMm);
		const ComposedSurface s = ComposeSurface(g, kNoTextures);
		const ContextClosure* below = nullptr;
		for (const ContextClosure& c : s.closures) {
			if (c.leaf == base) {
				below = &c;
			}
		}
		Require(below && below->covers.size() == 1, "the base has no cover");
		Require(MaxAbsolute(below->covers[0].transmittance, Splat(0.25)) < 1.0e-14, "T(1) through 2 mm is not 0.25");
		const CoverModel model(below->covers[0]);
		Require(std::abs(model.Ior() - 1.0) < 1.0e-12, "F0 0 does not give IOR 1");
		const double sigma = -std::log(0.5) / 1.0e-3;
		for (double mu : { 1.0, 0.5, 0.2 }) {
			const double expected = std::exp(-sigma * 2.0e-3 / mu);
			Require(std::abs(model.Transmission(mu).x - expected) < 1.0e-12,
				Fmt("Beer-Lambert at mu %.2f: %.9f, expected %.9f", mu, model.Transmission(mu).x, expected));
		}
		// Unit conversion: half the reference distance gives the square root of the tint.
		g.root = halfMm;
		const ComposedSurface half = ComposeSurface(g, kNoTextures);
		for (const ContextClosure& c : half.closures) {
			if (c.leaf == base) {
				Require(std::abs(c.covers[0].transmittance.x - std::sqrt(0.5)) < 1.0e-14, "0.5 mm of a 1 mm tint is not sqrt(tint)");
			}
		}
		// With F0 0.04 the IOR is 1.5 and the path inside is the refracted one; what reflects does not enter.
		CoverSummary dielectric = below->covers[0];
		dielectric.top.f0 = Splat(0.04);
		dielectric.top.f90 = Splat(1.0);
		const CoverModel refracting(dielectric);
		Require(std::abs(refracting.Ior() - 1.5) < 1.0e-12, "F0 0.04 does not give IOR 1.5");
		const double mu = 0.5;
		const double inside = std::sqrt(1.0 - (1.0 - mu * mu) / (1.5 * 1.5));
		const double reflected = SlabReferenceModel(dielectric.top).SpecularDirectionalAlbedo(mu).x;
		const double expected = (1.0 - reflected) * std::pow(0.25, 1.0 / inside);
		Require(std::abs(refracting.Transmission(mu).x - expected) < 1.0e-12, "refracted Beer-Lambert path is wrong");
	}

	// A deterministic generator for the random trees.
	struct Lcg {
		uint64_t state = 0x9e3779b97f4a7c15ull;
		double Next() {
			state = state * 6364136223846793005ull + 1442695040888963407ull;
			return double(state >> 11) * 0x1.0p-53;
		}
	};

	void TestAggregateMatchesEnumeration() {
		Lcg rng;
		double worst = 0.0;
		for (int trial = 0; trial < 64; ++trial) {
			Builder t;
			const auto tint = [&] { return Vec3{ 0.2 + 0.8 * rng.Next(), 0.2 + 0.8 * rng.Next(), 0.2 + 0.8 * rng.Next() }; };
			const NodeId c1 = t.Coat(0.04, 0.3, tint(), 1.0e-3);
			const NodeId c2 = t.Coat(0.05, 0.2, tint(), 2.0e-3);
			const NodeId c3 = t.Coat(0.04, 0.5, tint(), 0.5e-3);
			const NodeId opaque = t.Dielectric({ 0.5, 0.5, 0.5 }, 0.5, "opaque");
			const auto w = [&] { return t.b.Constant(rng.Next()); };
			const NodeId top = t.b.Mix(t.b.Weight(c1, w()), c2, w());
			const NodeId middle = t.b.Layer(t.b.Weight(c3, w()), t.b.Mix(t.b.Weight(opaque, w()), c1, w()), t.b.Constant(rng.Next() * 3.0e-3));
			const NodeId root = t.b.Weight(t.b.Layer(top, middle, t.b.Constant(rng.Next() * 3.0e-3)), w());
			const SlabGraph g = t.Finish(root);
			const ComposedSurface s = ComposeSurface(g, kNoTextures);
			CoverageStatistics enumerated;
			Require(EnumerateCoverageStatistics(g, kNoTextures, enumerated), "enumeration failed");
			worst = (std::max)({ worst, std::abs(s.root.coverage - enumerated.coverage), MaxAbsolute(s.root.occupied, enumerated.occupied) });
		}
		Require(worst < 1.0e-14, Fmt("aggregated statistics differ from the enumerated paths by %.3g", worst));
	}

	void TestMixIsWeightedSum() {
		// TG §8.1 worked example: a 50% sharp-metal / rough-dielectric mix is the average of the two renders.
		Builder t;
		const NodeId metal = t.Metal({ 0.95, 0.64, 0.54 }, 0.1);
		const NodeId dielectric = t.Dielectric({ 0.2, 0.4, 0.8 }, 0.9, "rough dielectric");
		SlabGraph g = t.Finish(t.b.Mix(metal, dielectric, t.b.Constant(0.5)));
		const SurfaceReference mix = Surface(g);
		const SurfaceReference a = Alone(g, metal);
		const SurfaceReference b = Alone(g, dielectric);
		for (Vec3 v : Directions()) {
			for (Vec3 l : Directions()) {
				const Vec3 expected = (a.Evaluate(l, v) + b.Evaluate(l, v)) * 0.5;
				Require(MaxRelative(mix.Evaluate(l, v), expected) < 1.0e-12, "a 50% mix is not the average of its parts");
			}
		}
	}

	void TestLayeredFurnace() {
		// A clear coat over a white base keeps what enters and gains nothing. Interreflection (CoverInterreflection) returns
		// what the coat's 1 / eta^2 spreading and total internal reflection hold back (0.90 without it); the lower lobes'
		// unrefracted directions leave about 1% either way: albedo in (0.98, 1.01].
		double lowest = 2.0;
		double highest = 0.0;
		for (double coatRoughness : { 0.1, 0.5, 1.0 }) {
			Builder t;
			const NodeId coat = t.Coat(0.04, coatRoughness, Splat(1.0), 1.0e-3);
			const NodeId base = t.Dielectric(Splat(1.0), 0.5, "white base");
			const SlabGraph g = t.Finish(t.b.Layer(coat, base, t.b.Constant(1.0e-3)));
			const SurfaceReference s = Surface(g);
			for (double mu : { 0.95, 0.6, 0.3, 0.1 }) {
				const Vec3 albedo = s.DirectionalAlbedo(DirectionFromCosine(mu), 128);
				lowest = (std::min)(lowest, albedo.x);
				highest = (std::max)(highest, albedo.x);
				Require(albedo.x <= 1.01 && albedo.x > 0.98,
					Fmt("coat roughness %.2f, mu %.2f: albedo %.4f outside (0.98, 1.01]", coatRoughness, mu, albedo.x));
			}
		}
		std::printf("  clear coat over white base: albedo %.4f to %.4f\n", lowest, highest);
		// An absorbing coat only removes energy, more at grazing angles.
		Builder t;
		const NodeId coat = t.Coat(0.04, 0.3, { 0.9, 0.6, 0.3 }, 1.0e-3);
		const NodeId base = t.Dielectric(Splat(1.0), 0.5, "white base");
		const SlabGraph g = t.Finish(t.b.Layer(coat, base, t.b.Constant(1.0e-3)));
		const SurfaceReference s = Surface(g);
		const Vec3 normal = s.DirectionalAlbedo(DirectionFromCosine(0.95), 128);
		Require(normal.x > normal.y && normal.y > normal.z, "an absorbing coat did not tint the base by its absorption");
	}

	void TestLightIndependentOfView() {
		// The cover's attenuation is recomputed per light: moving the light at a fixed view changes the base's transfer
		// as tau(L) does, and the transfer is symmetric in L and V.
		Builder t;
		const NodeId coat = t.Coat(0.04, 0.2, { 0.8, 0.6, 0.4 }, 1.0e-3);
		const NodeId base = t.Dielectric({ 0.6, 0.6, 0.6 }, 0.5, "base");
		const SlabGraph g = t.Finish(t.b.Layer(coat, base, t.b.Constant(1.0e-3)));
		const ComposedSurface s = ComposeSurface(g, kNoTextures);
		const ContextClosure* below = nullptr;
		for (const ContextClosure& c : s.closures) {
			if (c.leaf == base) {
				below = &c;
			}
		}
		Require(below != nullptr, "no base closure");
		const CoverModel cover(below->covers[0]);
		const double muV = 0.8;
		const double ratio = cover.Transfer(0.3, muV).x / cover.Transfer(0.9, muV).x;
		const double expected = cover.Transmission(0.3).x / cover.Transmission(0.9).x;
		Require(std::abs(ratio - expected) < 1.0e-12 && ratio < 0.95, "the base's attenuation does not follow the light");
		Require(std::abs(cover.Transfer(0.3, 0.8).x - cover.Transfer(0.8, 0.3).x) < 1.0e-15, "the transfer is not reciprocal");
	}

	void TestEmission() {
		Builder t;
		SlabDesc d = t.b.DefaultSlabDesc();
		d.emission = t.b.Constant(2.0, 1.0, 0.5);
		const NodeId glow = t.b.Slab(d, "glow");
		const NodeId coat = t.Coat(0.04, 0.2, Splat(0.5), 1.0e-3);
		const NodeId covered = t.b.Layer(coat, glow, t.b.Constant(1.0e-3));
		const NodeId halfCovered = t.b.Weight(glow, t.b.Constant(0.5));
		SlabGraph g = t.Finish(covered);
		const SurfaceReference s = Surface(g);
		const Vec3 v = DirectionFromCosine(0.7);
		const CoverModel cover(s.Surface().closures.back().covers.at(0));
		const Vec3 spread = s.ClosureCoverScale(s.Surface().closures.size() - 1, 0).emission;
		Require(spread.x < 1.0, "emission under a refracting cover does not spread over the wider solid angle");
		Require(MaxRelative(s.Emission(v), Vec3{ 2.0, 1.0, 0.5 } * cover.Transmission(0.7) * spread) < 1.0e-12, "covered emission is not e tau(V) g");
		g.root = halfCovered;
		Require(MaxRelative(Surface(g).Emission(v), Vec3{ 1.0, 0.5, 0.25 }) < 1.0e-12, "Weight does not scale emission");
	}

	struct TestCase {
		const char* name;
		void (*fn)();
	};

} // namespace

int main() {
	const TestCase tests[] = {
		{ "CoverageLimits", TestCoverageLimits },
		{ "SharedMasks", TestSharedMasks },
		{ "BeerLambert", TestBeerLambert },
		{ "AggregateMatchesEnumeration", TestAggregateMatchesEnumeration },
		{ "MixIsWeightedSum", TestMixIsWeightedSum },
		{ "LayeredFurnace", TestLayeredFurnace },
		{ "LightIndependentOfView", TestLightIndependentOfView },
		{ "Emission", TestEmission },
	};
	int failures = 0;
	for (const TestCase& test : tests) {
		try {
			test.fn();
			std::printf("PASS %s\n", test.name);
		} catch (const std::exception& e) {
			std::printf("FAIL %s: %s\n", test.name, e.what());
			++failures;
		}
	}
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
