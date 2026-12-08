// Slab compiler tests (docs/material/Slab_Implementation_Plan.md P2.4-P2.7): the optimizer preserves the surface it
// simplifies, DAG expansion and its budget, visibility-slice checks, tier simplification with preserved coverage and
// emission, template classification, the fallback and the report. CPU only.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabCore/SlabCompiler.h"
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

	std::string Fmt(const char* format, double a, double b = 0.0, double c = 0.0) {
		char buffer[256];
		std::snprintf(buffer, sizeof(buffer), format, a, b, c);
		return buffer;
	}

	const TexelSampler kGrey = [](const SlabGraph&, const ValueNode&) { return std::array<double, 4>{ 0.5, 0.5, 0.5, 1.0 }; };

	double MaxAbsolute(Vec3 a, Vec3 b) { return (std::max)({ std::abs(a.x - b.x), std::abs(a.y - b.y), std::abs(a.z - b.z) }); }

	std::vector<Vec3> Directions() {
		std::vector<Vec3> out;
		for (double theta : { 0.1, 0.7, 1.3 }) {
			for (double phi : { 0.0, 2.1, 4.2 }) {
				out.push_back(DirectionFromAngles(theta, phi));
			}
		}
		return out;
	}

	struct Builder {
		SlabGraphBuilder b;

		NodeId Plastic(Vec3 albedo, double roughness, Vec3 emission = {}) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(albedo.x, albedo.y, albedo.z);
			d.roughness = b.Constant(roughness);
			d.emission = b.Constant(emission.x, emission.y, emission.z);
			return b.Slab(d, "plastic");
		}
		NodeId Metal(Vec3 f0, double roughness) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(0.0, 0.0, 0.0);
			d.f0 = b.Constant(f0.x, f0.y, f0.z);
			d.roughness = b.Constant(roughness);
			return b.Slab(d, "metal");
		}
		NodeId Fuzz(Vec3 color, double roughness) {
			SlabDesc d = b.DefaultSlabDesc();
			d.kind = ClosureKind::Fuzz;
			d.diffuseAlbedo = b.Constant(color.x, color.y, color.z);
			d.roughness = b.Constant(roughness);
			return b.Slab(d, "fuzz");
		}
		NodeId Coat(double f0, double roughness, Vec3 tint, double distance) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(0.0, 0.0, 0.0);
			d.f0 = b.Constant(f0, f0, f0);
			d.roughness = b.Constant(roughness);
			d.mediumTransmittance = b.Constant(tint.x, tint.y, tint.z);
			d.mediumDistance = b.Constant(distance);
			return b.Slab(d, "coat");
		}
		uint32_t Texture(const char* path) { return b.AddTexture({ path, 0, ColorSpace::Linear, TextureUsage::Scalar }); }
		SlabGraph Finish(NodeId root, AlphaMode mode = AlphaMode::Opaque) {
			b.SetRoot(root);
			b.SetVisibility({ mode, 0.5, false });
			b.SetSource(0x51ab, "test");
			SlabGraph g = b.Build();
			const auto diagnostics = Validate(g);
			Require(!HasErrors(diagnostics), "invalid test graph:\n" + FormatDiagnostics(g, diagnostics));
			return g;
		}
	};

	// Largest absolute BSDF, emission and coverage differences between two surfaces.
	double SurfaceDifference(const SlabGraph& a, const SlabGraph& b) {
		const ComposedSurface ca = ComposeSurface(a, kGrey);
		const ComposedSurface cb = ComposeSurface(b, kGrey);
		const SurfaceReference ra(ca);
		const SurfaceReference rb(cb);
		double worst = std::abs(ca.root.coverage - cb.root.coverage);
		worst = (std::max)(worst, MaxAbsolute(ca.root.occupied, cb.root.occupied));
		for (Vec3 v : Directions()) {
			worst = (std::max)(worst, MaxAbsolute(ra.Emission(v), rb.Emission(v)));
			for (Vec3 l : Directions()) {
				worst = (std::max)(worst, MaxAbsolute(ra.Evaluate(l, v), rb.Evaluate(l, v)));
			}
		}
		return worst;
	}

	// The varnished-metal fixture of the plan: a tinted varnish over Mix(brushed gold, red plastic, scratch).
	SlabGraph VarnishedMetal(double scratch) {
		Builder t;
		const NodeId varnish = t.Coat(0.04, 0.08, { 0.9, 0.8, 0.6 }, 1.0e-3);
		const NodeId gold = t.Metal({ 1.0, 0.78, 0.34 }, 0.3);
		const NodeId plastic = t.Plastic({ 0.7, 0.08, 0.05 }, 0.55);
		return t.Finish(t.b.Layer(varnish, t.b.Mix(gold, plastic, t.b.Constant(scratch)), t.b.Constant(0.2e-3)));
	}

	void TestEndpointPruning() {
		{
			Builder t;
			const NodeId a = t.Plastic({ 0.5, 0.4, 0.3 }, 0.4);
			const NodeId b = t.Metal({ 0.9, 0.9, 0.9 }, 0.2);
			const SlabGraph g = t.Finish(t.b.Weight(t.b.Mix(a, b, t.b.Constant(0.0)), t.b.Constant(1.0)));
			std::vector<std::string> notes;
			const SlabGraph o = OptimizeGraph(g, true, &notes);
			Require(o.nodes.size() == 1 && o.nodes[o.root].kind == NodeKind::Slab, "Weight(Mix(A, B, 0), 1) should be A");
			Require(notes.size() == 2, "expected two pruning notes, got " + std::to_string(notes.size()));
			Require(SurfaceDifference(g, o) < 1.0e-12, "pruning changed the surface");
			const SlabGraph kept = OptimizeGraph(g, false);
			Require(kept.nodes.size() == 4, "without pruning the endpoints stay");
		}
		{
			// An opaque, fully covering top hides its bottom; a coat does not.
			Builder t;
			const NodeId top = t.Plastic({ 0.5, 0.5, 0.5 }, 0.5);
			const NodeId bottom = t.Metal({ 0.9, 0.5, 0.2 }, 0.3);
			const SlabGraph g = t.Finish(t.b.Layer(top, bottom, t.b.Constant(1.0e-3)));
			const SlabGraph o = OptimizeGraph(g, true);
			Require(o.nodes.size() == 1, "opaque top should hide the bottom");
			Require(SurfaceDifference(g, o) < 1.0e-12, "hiding the bottom changed the surface");
			Builder c;
			const NodeId coat = c.Coat(0.04, 0.1, { 1.0, 1.0, 1.0 }, 1.0e-3);
			const SlabGraph coated = c.Finish(c.b.Layer(coat, c.Metal({ 0.9, 0.5, 0.2 }, 0.3), c.b.Constant(1.0e-3)));
			Require(OptimizeGraph(coated, true).nodes.size() == 3, "a coat must keep its base");
		}
		{
			// Weight 0 removes a subtree: Mix(W(A, 0), B, m) = W(B, m).
			Builder t;
			const NodeId a = t.Plastic({ 0.5, 0.5, 0.5 }, 0.5);
			const NodeId b = t.Metal({ 0.9, 0.5, 0.2 }, 0.3);
			const SlabGraph g = t.Finish(t.b.Mix(t.b.Weight(a, t.b.Constant(0.0)), b, t.b.Constant(0.3)));
			const SlabGraph o = OptimizeGraph(g, true);
			Require(o.nodes.size() == 2 && o.nodes[o.root].kind == NodeKind::Weight, "Mix(W(A,0), B, m) should be W(B, m)");
			Require(SurfaceDifference(g, o) < 1.0e-12, "removing a zero-weight input changed the surface");
		}
	}

	void TestCorrelatedMasks() {
		// A mask shared by a top and its bottom: exactly Weight(Layer(X, Y), w). The composer would treat the two
		// weights as independent without the rewrite; with it, the composed coverage is the enumerated (exact) one.
		Builder t;
		const uint32_t maskTexture = t.Texture("mask.png");
		const ValueId mask = t.b.Texture(maskTexture, 1);
		const NodeId coat = t.Coat(0.04, 0.2, { 0.8, 0.8, 0.8 }, 1.0e-3);
		const NodeId base = t.Plastic({ 0.5, 0.5, 0.5 }, 0.6);
		const SlabGraph g = t.Finish(t.b.Mix(t.b.Weight(coat, mask), t.b.Weight(base, mask), t.b.Constant(0.4)));
		std::vector<std::string> notes;
		const SlabGraph o = OptimizeGraph(g, true, &notes);
		Require(o.nodes[o.root].kind == NodeKind::Weight && o.nodes[o.nodes[o.root].a].kind == NodeKind::Mix, "Mix of shared masks not rewritten");
		CoverageStatistics enumerated;
		Require(EnumerateCoverageStatistics(o, kGrey, enumerated), "enumeration failed");
		Require(std::abs(ComposeStatistics(o, o.root, kGrey).coverage - enumerated.coverage) < 1.0e-12, "rewritten coverage is not exact");
		Require(SurfaceDifference(g, o) < 1.0e-12, "the rewrite changed the surface");
	}

	// Random graphs with shared nodes and endpoint constants: optimizing and expanding never changes the surface.
	void TestOptimizePreservesSurface() {
		uint64_t state = 0x9e3779b97f4a7c15ull;
		const auto next = [&]() {
			state = state * 6364136223846793005ull + 1442695040888963407ull;
			return double(state >> 11) * (1.0 / 9007199254740992.0);
		};
		double worst = 0.0;
		for (int trial = 0; trial < 48; ++trial) {
			Builder t;
			std::vector<NodeId> nodes;
			const auto weight = [&]() {
				const double r = next();
				return t.b.Constant(r < 0.2 ? 0.0 : (r < 0.4 ? 1.0 : next()));
			};
			for (int i = 0; i < 3; ++i) {
				const double r = next();
				if (r < 0.3) {
					nodes.push_back(t.Coat(0.02 + 0.1 * next(), 0.1 + 0.8 * next(), { next(), next(), next() }, 1.0e-3));
				} else if (r < 0.6) {
					nodes.push_back(t.Metal({ next(), next(), next() }, 0.1 + 0.8 * next()));
				} else {
					nodes.push_back(t.Plastic({ next(), next(), next() }, 0.1 + 0.8 * next(), { next(), 0.0, next() }));
				}
			}
			for (int i = 0; i < 4; ++i) {
				const NodeId a = nodes[size_t(next() * nodes.size())];
				const NodeId b = nodes[size_t(next() * nodes.size())];
				const double r = next();
				if (r < 0.35) {
					nodes.push_back(t.b.Mix(a, b, weight()));
				} else if (r < 0.6) {
					nodes.push_back(t.b.Weight(a, weight()));
				} else {
					nodes.push_back(t.b.Layer(a, b, t.b.Constant(next() * 2.0e-3)));
				}
			}
			const SlabGraph g = t.Finish(nodes.back());
			const CompileResult r = CompileSurface(g);
			Require(r.valid, "random graph did not compile:\n" + FormatDiagnostics(g, r.diagnostics));
			worst = (std::max)(worst, SurfaceDifference(g, r.surface));
		}
		std::printf("  optimize + expand, 48 random graphs: worst difference %.3g\n", worst);
		Require(worst < 1.0e-9, "optimizing changed a surface");
	}

	void TestExpansion() {
		{
			// One coat shared by two layers: two contextual instances of it.
			Builder t;
			const NodeId coat = t.Coat(0.04, 0.2, { 0.9, 0.9, 0.9 }, 1.0e-3);
			const NodeId a = t.b.Layer(coat, t.Metal({ 0.9, 0.6, 0.3 }, 0.3), t.b.Constant(1.0e-3));
			const NodeId b = t.b.Layer(coat, t.Plastic({ 0.2, 0.4, 0.6 }, 0.5), t.b.Constant(1.0e-3));
			const SlabGraph g = t.Finish(t.b.Mix(a, b, t.b.Constant(0.5)));
			uint32_t added = 0;
			const SlabGraph tree = ExpandToTree(g, &added);
			Require(added == 1 && tree.nodes.size() == g.nodes.size() + 1, "shared coat should become two instances");
			for (NodeId i = 0; i < tree.nodes.size(); ++i) {
				int parents = 0;
				for (const SurfaceNode& n : tree.nodes) {
					parents += (n.a == i) + (n.b == i);
				}
				Require(parents <= 1, "expanded graph is not a tree");
			}
			Require(SurfaceDifference(g, tree) < 1.0e-12, "expansion changed the surface");
		}
		{
			// Layer(X, X) doubles per level: past the budget the graph is rejected, naming the counts.
			Builder t;
			NodeId x = t.Coat(0.04, 0.2, { 0.9, 0.9, 0.9 }, 1.0e-3);
			for (int i = 0; i < 6; ++i) {
				x = t.b.Layer(x, x, t.b.Constant(1.0e-4));
			}
			const CompileResult r = CompileSurface(t.Finish(x));
			Require(!r.valid, "doubling graph should be rejected");
			bool found = false;
			for (const Diagnostic& d : r.diagnostics) {
				found = found || d.code == DiagnosticCode::UnboundedExpansion;
			}
			Require(found, "expected UnboundedExpansion");
		}
	}

	bool HasDiagnostic(const CompileResult& r, DiagnosticCode code, Severity severity) {
		for (const Diagnostic& d : r.diagnostics) {
			if (d.code == code && d.severity == severity) {
				return true;
			}
		}
		return false;
	}

	void TestVisibilitySlice() {
		{
			Builder t;
			const ValueId alpha = t.b.Texture(t.Texture("albedo.png"), 1, { 3, 0, 0, 0 });
			const SlabGraph g = t.Finish(t.b.Weight(t.Plastic({ 0.5, 0.5, 0.5 }, 0.5), alpha), AlphaMode::Mask);
			const CompileResult r = CompileSurface(g);
			Require(!HasErrors(r.diagnostics) && r.visibilityTextureSamples == 1, "one-texture alpha mask should fit the slice");
		}
		{
			Builder t;
			const ValueId alpha = t.b.Multiply(t.b.Texture(t.Texture("albedo.png"), 1, { 3, 0, 0, 0 }), t.b.Texture(t.Texture("mask.png"), 1));
			const SlabGraph g = t.Finish(t.b.Weight(t.Plastic({ 0.5, 0.5, 0.5 }, 0.5), alpha), AlphaMode::Mask);
			const CompileResult r = CompileSurface(g);
			Require(HasDiagnostic(r, DiagnosticCode::UnsupportedVisibilityInput, Severity::Error), "two-texture alpha mask must be rejected");
		}
		{
			Builder t;
			const SlabGraph g = t.Finish(t.Plastic({ 0.5, 0.5, 0.5 }, 0.5), AlphaMode::Mask);
			Require(HasDiagnostic(CompileSurface(g), DiagnosticCode::UnsupportedVisibilityInput, Severity::Warning), "mask without coverage should warn");
		}
		{
			// The same texture read twice is one sample: deduplicated.
			Builder t;
			const uint32_t tex = t.Texture("albedo.png");
			const uint32_t again = t.Texture("albedo.png");
			const ValueId alpha = t.b.Multiply(t.b.Texture(tex, 1, { 3, 0, 0, 0 }), t.b.Texture(again, 1, { 3, 0, 0, 0 }));
			const CompileResult r = CompileSurface(t.Finish(t.b.Weight(t.Plastic({ 0.5, 0.5, 0.5 }, 0.5), alpha), AlphaMode::Mask));
			Require(r.surface.textures.size() == 1 && r.visibilityTextureSamples == 1, "duplicate texture binding not merged");
		}
	}

	void TestTemplates() {
		Builder t;
		const NodeId s = t.Plastic({ 0.5, 0.5, 0.5 }, 0.5);
		const NodeId m = t.Metal({ 0.9, 0.9, 0.9 }, 0.3);
		const NodeId c = t.Coat(0.04, 0.1, { 1.0, 1.0, 1.0 }, 1.0e-3);
		const ValueId w = t.b.Texture(t.Texture("mask.png"), 1);
		const NodeId mix = t.b.Mix(t.b.Weight(s, w), m, t.b.Constant(0.3));
		const NodeId shapes[] = {
			s,
			t.b.Weight(s, w),
			mix,
			t.b.Layer(c, m, t.b.Constant(1.0e-3)),
			t.b.Layer(t.b.Weight(c, w), mix, t.b.Constant(1.0e-3)),
			t.b.Mix(t.b.Layer(c, m, t.b.Constant(1.0e-3)), s, t.b.Constant(0.5)),
			t.b.Layer(t.b.Weight(t.Fuzz({ 0.9, 0.9, 0.9 }, 0.5), w), t.b.Layer(c, m, t.b.Constant(1.0e-3)), t.b.Constant(0.0)),
		};
		const ProgramTemplate expected[] = { ProgramTemplate::Single, ProgramTemplate::SingleCoverage, ProgramTemplate::Mix2, ProgramTemplate::Layer,
			ProgramTemplate::LayerMix2, ProgramTemplate::Unsupported, ProgramTemplate::Layer2 };
		SlabGraph g = t.Finish(shapes[0]);
		for (size_t i = 0; i < std::size(shapes); ++i) {
			g.root = shapes[i];
			const ProgramTemplate got = AnalyzeProgram(g).programTemplate;
			Require(got == expected[i], std::string("shape ") + std::to_string(i) + " classified as " + ProgramTemplateName(got));
		}
	}

	void TestTiers() {
		for (double scratch : { 0.0, 0.35 }) {
			const SlabGraph g = VarnishedMetal(scratch);
			const CompileResult r = CompileSurface(g);
			Require(r.valid && r.tiers.size() == 3, "varnished metal should compile three tiers");
			const uint32_t closures = scratch == 0.0 ? 2u : 3u; // scratch 0 prunes the plastic
			const ProgramTemplate full = scratch == 0.0 ? ProgramTemplate::Layer : ProgramTemplate::LayerMix2;
			Require(r.tiers[2].closureCount == closures && r.tiers[2].program.programTemplate == full, "tier 4 keeps every closure");
			Require(r.tiers[2].albedoError == 0.0, "the full tier is exact");
			Require(r.tiers[1].closureCount == 2 && r.tiers[1].program.programTemplate == ProgramTemplate::Layer, "tier 2 keeps the coat");
			Require(r.tiers[0].closureCount == 1 && r.tiers[0].program.programTemplate == ProgramTemplate::Single, "tier 1 is one slab");
			for (const TierResult& tier : r.tiers) {
				Require(tier.coverageError < 1.0e-12, "a tier changed coverage");
			}
			Require(!r.tiers[0].lost.empty(), "the layer fit must record its losses");
			Require(r.selectedTier == 2, "the full tier should be selected");
			std::printf("  varnished metal scratch %.2f: tier error 1 closure %.3f, 2 closures %.3f\n", scratch, r.tiers[0].albedoError, r.tiers[1].albedoError);
		}
		{
			// The exit gate's worked example: a 50% sharp-metal / rough-dielectric mix. Tier 1 blends the parameters, and
			// its error is reported. Emitted energy and coverage survive the merge exactly.
			Builder t;
			const NodeId metal = t.Metal({ 0.95, 0.64, 0.54 }, 0.1);
			const NodeId dielectric = t.Plastic({ 0.2, 0.4, 0.7 }, 0.8, { 0.3, 0.6, 0.9 });
			const ValueId wa = t.b.Constant(0.8);
			const SlabGraph g = t.Finish(t.b.Mix(t.b.Weight(metal, wa), dielectric, t.b.Constant(0.5)));
			const CompileResult r = CompileSurface(g);
			const TierResult& one = r.tiers[0];
			Require(one.closureCount == 1, "tier 1 should merge the mix");
			const SurfaceReference full(ComposeSurface(r.surface, kGrey));
			const SurfaceReference merged(ComposeSurface(one.graph, kGrey));
			for (Vec3 v : Directions()) {
				Require(MaxAbsolute(full.Emission(v), merged.Emission(v)) < 1.0e-12, "merging changed the emitted energy");
			}
			Require(one.coverageError < 1.0e-12, "merging changed coverage");
			Require(one.albedoError > 0.0, "a parameter blend of these lobes cannot be exact");
			std::printf("  50%% sharp metal / rough dielectric: tier 1 albedo error %.3f (reported, not hidden)\n", one.albedoError);
		}
	}

	// Fuzz slabs (P5b.1): validation keeps them on Layer tops; a fully covering fuzz hides nothing; tiers keep the fuzz while
	// they can and drop it (recorded) when one slab must carry the surface.
	void TestFuzz() {
		{
			Builder t;
			const NodeId fuzz = t.Fuzz({ 0.9, 0.6, 0.6 }, 0.4);
			const NodeId plastic = t.Plastic({ 0.5, 0.2, 0.2 }, 0.6);
			const NodeId misplaced[] = {
				fuzz,
				t.b.Mix(fuzz, plastic, t.b.Constant(0.5)),
				t.b.Layer(plastic, t.b.Weight(fuzz, t.b.Constant(0.5)), t.b.Constant(0.0)),
			};
			t.b.SetRoot(misplaced[0]);
			SlabGraph g = t.b.Build();
			for (size_t i = 0; i < std::size(misplaced); ++i) {
				g.root = misplaced[i];
				const auto diagnostics = Validate(g);
				Require(HasErrors(diagnostics), "misplaced fuzz " + std::to_string(i) + " validated");
			}
			g.root = t.b.Layer(t.b.Weight(fuzz, t.b.Constant(0.5)), plastic, t.b.Constant(0.0));
		}
		{
			// A fuzz of weight 1 passes what it does not reflect: pruning keeps the base.
			Builder t;
			const SlabGraph g = t.Finish(t.b.Layer(t.Fuzz({ 1.0, 1.0, 1.0 }, 0.5), t.Plastic({ 0.5, 0.5, 0.5 }, 0.5), t.b.Constant(0.0)));
			const CompileResult r = CompileSurface(g);
			Require(r.valid && r.tiers.back().closureCount == 2 && r.tiers.back().program.programTemplate == ProgramTemplate::Layer,
				"a fully covering fuzz must keep the base beneath it");
		}
		{
			Builder t;
			const NodeId coat = t.Coat(0.04, 0.2, { 0.95, 0.9, 0.8 }, 1.0e-3);
			const NodeId coated = t.b.Layer(t.b.Weight(coat, t.b.Constant(0.8)), t.Metal({ 1.0, 0.78, 0.34 }, 0.35), t.b.Constant(1.0e-3));
			const SlabGraph g = t.Finish(t.b.Layer(t.b.Weight(t.Fuzz({ 0.8, 0.8, 0.95 }, 0.4), t.b.Constant(0.7)), coated, t.b.Constant(0.0)));
			const CompileResult r = CompileSurface(g);
			Require(r.valid && r.tiers.size() == 3, "fuzz over a coat should compile three tiers");
			const auto hasFuzz = [](const SlabGraph& tier) {
				for (const SlabDesc& s : tier.slabs) {
					if (s.kind == ClosureKind::Fuzz) return true;
				}
				return false;
			};
			Require(r.tiers[2].closureCount == 3 && r.tiers[2].program.programTemplate == ProgramTemplate::Layer2 && hasFuzz(r.tiers[2].graph),
				"tier 4 keeps the fuzz, the coat and the base (Layer2)");
			Require(r.tiers[1].closureCount == 2 && r.tiers[1].program.programTemplate == ProgramTemplate::Layer && hasFuzz(r.tiers[1].graph),
				"tier 2 fits the coat and keeps the fuzz");
			Require(r.tiers[0].closureCount == 1 && !hasFuzz(r.tiers[0].graph), "tier 1 is one slab");
			bool fuzzLost = false;
			for (const std::string& lost : r.tiers[0].lost) {
				fuzzLost = fuzzLost || lost.find("fuzz") != std::string::npos;
			}
			Require(fuzzLost, "tier 1 must record the fuzz it dropped");
			for (const TierResult& tier : r.tiers) {
				Require(tier.coverageError < 1.0e-12, "a tier changed coverage");
			}
			std::printf("  fuzz over a coat: tier error 1 closure %.3f, 2 closures %.3f\n", r.tiers[0].albedoError, r.tiers[1].albedoError);
		}
	}

	void TestFallbackAndReport() {
		// Mix(Layer, Layer) has no template at four closures; tier 2 fits both layers into Mix2.
		Builder t;
		const NodeId l1 = t.b.Layer(t.Coat(0.04, 0.1, { 0.9, 0.9, 0.9 }, 1.0e-3), t.Metal({ 0.9, 0.6, 0.3 }, 0.3), t.b.Constant(1.0e-3), "left");
		const NodeId l2 = t.b.Layer(t.Coat(0.05, 0.3, { 0.7, 0.8, 0.9 }, 1.0e-3), t.Plastic({ 0.2, 0.4, 0.6 }, 0.5), t.b.Constant(1.0e-3), "right");
		const SlabGraph g = t.Finish(t.b.Mix(l1, l2, t.b.Constant(0.5)));
		const CompileResult r = CompileSurface(g);
		Require(r.tiers[2].program.programTemplate == ProgramTemplate::Unsupported && !r.tiers[2].acceptable, "Mix(Layer, Layer) has no template");
		Require(r.tiers[1].program.programTemplate == ProgramTemplate::Mix2, "tier 2 should fit both layers");
		std::printf("  mix of layers: tier errors 1 closure %.3f, 2 closures %.3f\n", r.tiers[0].albedoError, r.tiers[1].albedoError);
		Require(r.selectedTier == 1, "tier 2 should be selected");
		const std::string report = FormatCompileReport(g, r, [](ProgramTemplate) { return 123u; });
		for (const char* needle : { "material \"test\"", "tier 2: template mix2", "[selected]", "fitted layer", "123 instructions" }) {
			Require(report.find(needle) != std::string::npos, std::string("report lacks \"") + needle + "\":\n" + report);
		}
		CompileOptions strict;
		strict.acceptableError = 0.0;
		const CompileResult none = CompileSurface(g, strict);
		Require(none.selectedTier < 0 && HasDiagnostic(none, DiagnosticCode::FallbackTaken, Severity::Warning), "expected the fallback");
	}

	struct TestCase {
		const char* name;
		void (*fn)();
	};

} // namespace

int main() {
	const TestCase tests[] = {
		{ "EndpointPruning", TestEndpointPruning },
		{ "CorrelatedMasks", TestCorrelatedMasks },
		{ "OptimizePreservesSurface", TestOptimizePreservesSurface },
		{ "Expansion", TestExpansion },
		{ "VisibilitySlice", TestVisibilitySlice },
		{ "Templates", TestTemplates },
		{ "Tiers", TestTiers },
		{ "Fuzz", TestFuzz },
		{ "FallbackAndReport", TestFallbackAndReport },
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
