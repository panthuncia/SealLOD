// The normal form against the enumerated-path reference (docs/material/Materials_Normal_Form.md, Materials_Overhaul_Plan.md
// §16 items 1 and 18): flattening, the light-time attenuation with interreflection, mask correlation, emission under covers,
// root statistics, and MixOver / LayerOver on independently flattened surfaces against composing the graphs first. CPU only.
// Prints the error table the doc quotes, as Markdown.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabCore/SlabCompose.h"
#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabNormalForm.h"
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

	const TexelSampler kNoTextures = [](const SlabGraph&, const ValueNode&) { return std::array<double, 4>{}; };

	// |a - b| relative to b, with a floor of 1e-3 (BSDF values here run from about 0.01 to several hundred).
	double RelativeError(Vec3 a, Vec3 b) {
		const auto rel = [](double x, double y) { return std::abs(x - y) / (std::max)(std::abs(y), 1.0e-3); };
		return (std::max)({ rel(a.x, b.x), rel(a.y, b.y), rel(a.z, b.z) });
	}

	// Views and lights over the upper hemisphere, light azimuths independent of the view, plus each view's mirror direction.
	struct DirectionPair {
		Vec3 l;
		Vec3 v;
	};
	std::vector<Vec3> Views() {
		std::vector<Vec3> out;
		for (double theta : { 0.05, 0.45, 0.85, 1.2, 1.45 }) {
			for (double phi : { 0.0, 2.2 }) {
				out.push_back(DirectionFromAngles(theta, phi));
			}
		}
		return out;
	}
	std::vector<DirectionPair> Pairs() {
		std::vector<DirectionPair> out;
		for (Vec3 v : Views()) {
			for (double theta : { 0.05, 0.5, 0.95, 1.3, 1.5 }) {
				for (double phi : { 0.4, 1.9, 3.4, 4.9 }) {
					out.push_back({ DirectionFromAngles(theta, phi), v });
				}
			}
			out.push_back({ { -v.x, -v.y, v.z }, v });
		}
		return out;
	}

	struct Builder {
		SlabGraphBuilder b;

		NodeId Dielectric(Vec3 albedo, double roughness, Vec3 emission = {}, const char* label = "dielectric") {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(albedo.x, albedo.y, albedo.z);
			d.roughness = b.Constant(roughness);
			if (emission.x > 0.0 || emission.y > 0.0 || emission.z > 0.0) {
				d.emission = b.Constant(emission.x, emission.y, emission.z);
			}
			return b.Slab(d, label);
		}
		NodeId Metal(Vec3 f0, double roughness) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(0.0, 0.0, 0.0);
			d.f0 = b.Constant(f0.x, f0.y, f0.z);
			d.roughness = b.Constant(roughness);
			return b.Slab(d, "metal");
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
		NodeId Fuzz(Vec3 color, double roughness) {
			SlabDesc d = b.DefaultSlabDesc();
			d.kind = ClosureKind::Fuzz;
			d.diffuseAlbedo = b.Constant(color.x, color.y, color.z);
			d.roughness = b.Constant(roughness);
			return b.Slab(d, "fuzz");
		}
		ValueId C(double v) { return b.Constant(v); }
		SlabGraph Finish(NodeId root, bool validate = true) {
			b.SetRoot(root);
			SlabGraph g = b.Build();
			if (validate) {
				const auto diagnostics = Validate(g);
				Require(!HasErrors(diagnostics), "invalid test graph:\n" + FormatDiagnostics(g, diagnostics));
			}
			return g;
		}
	};

	// Graph b appended to a copy of graph a, ids remapped. Returns the copy and b's root in it.
	SlabGraph Append(const SlabGraph& a, const SlabGraph& b, NodeId& bRoot) {
		SlabGraph out = a;
		const uint32_t vo = static_cast<uint32_t>(a.values.size());
		const uint32_t to = static_cast<uint32_t>(a.textures.size());
		const uint32_t so = static_cast<uint32_t>(a.slabs.size());
		const uint32_t no = static_cast<uint32_t>(a.nodes.size());
		const auto value = [&](ValueId id) { return id == kInvalidId ? id : id + vo; };
		for (ValueNode v : b.values) {
			if (v.texture != kInvalidId) {
				v.texture += to;
			}
			for (ValueId& arg : v.args) {
				arg = value(arg);
			}
			out.values.push_back(v);
		}
		out.textures.insert(out.textures.end(), b.textures.begin(), b.textures.end());
		for (SlabDesc d : b.slabs) {
			for (ValueId* input : d.MutableInputs()) {
				*input = value(*input);
			}
			if (d.normal.texture != kInvalidId) {
				d.normal.texture += to;
			}
			out.slabs.push_back(d);
		}
		for (SurfaceNode n : b.nodes) {
			if (n.slab != kInvalidId) {
				n.slab += so;
			}
			if (n.a != kInvalidId) {
				n.a += no;
			}
			if (n.b != kInvalidId) {
				n.b += no;
			}
			n.weight = value(n.weight);
			n.thickness = value(n.thickness);
			out.nodes.push_back(n);
		}
		bRoot = b.root + no;
		return out;
	}

	ValueId PushConstant(SlabGraph& g, double v) {
		ValueNode n;
		n.constant = { v, v, v, v };
		g.values.push_back(n);
		return static_cast<ValueId>(g.values.size() - 1);
	}

	NodeId PushNode(SlabGraph& g, SurfaceNode n) {
		g.nodes.push_back(std::move(n));
		return static_cast<NodeId>(g.nodes.size() - 1);
	}

	// Mix(a, b, w) as one graph.
	SlabGraph ComposeMix(const SlabGraph& a, const SlabGraph& b, double w) {
		NodeId bRoot;
		SlabGraph g = Append(a, b, bRoot);
		SurfaceNode mix;
		mix.kind = NodeKind::Mix;
		mix.a = a.root;
		mix.b = bRoot;
		mix.weight = PushConstant(g, w);
		g.root = PushNode(g, mix);
		return g;
	}

	// Layer(Weight(top, c), base, d) as one graph.
	SlabGraph ComposeLayer(const SlabGraph& base, const SlabGraph& top, double c, double d) {
		NodeId topRoot;
		SlabGraph g = Append(base, top, topRoot);
		SurfaceNode weight;
		weight.kind = NodeKind::Weight;
		weight.a = topRoot;
		weight.weight = PushConstant(g, c);
		const NodeId weighted = PushNode(g, weight);
		SurfaceNode layer;
		layer.kind = NodeKind::Layer;
		layer.a = weighted;
		layer.b = base.root;
		layer.thickness = PushConstant(g, d);
		g.root = PushNode(g, layer);
		return g;
	}

	EnumeratedSurfaceReference Enumerate(const SlabGraph& g) {
		EnumeratedSurfaceReference reference;
		Require(EnumeratedSurfaceReference::Build(g, kNoTextures, reference), "enumeration failed (too many variables)");
		return reference;
	}

	double BsdfError(const std::function<Vec3(Vec3, Vec3)>& a, const std::function<Vec3(Vec3, Vec3)>& b) {
		double worst = 0.0;
		for (const DirectionPair& p : Pairs()) {
			worst = (std::max)(worst, RelativeError(a(p.l, p.v), b(p.l, p.v)));
		}
		return worst;
	}

	double EmissionError(const std::function<Vec3(Vec3)>& a, const std::function<Vec3(Vec3)>& b) {
		double worst = 0.0;
		for (Vec3 v : Views()) {
			worst = (std::max)(worst, RelativeError(a(v), b(v)));
		}
		return worst;
	}

	double StatisticsError(const CoverageStatistics& a, const CoverageStatistics& b) {
		return (std::max)(std::abs(a.coverage - b.coverage), RelativeError(a.occupied, b.occupied) * (std::max)(MaxComponent(b.occupied), 1.0e-3));
	}

	// One row of the doc's table.
	struct Row {
		std::string fixture;
		NormalFormCounts counts;
		uint32_t paths = 0;
		double chainStates = 0.0;
		double closureAndCover = 0.0;
		double meanField = 0.0;
		double composeSurface = -1.0; // -1: not applicable
		double emission = 0.0;
		double statistics = 0.0;
		std::string note;
	};
	std::vector<Row>& Rows() {
		static std::vector<Row> rows;
		return rows;
	}

	constexpr double kExact = 1.0e-9;

	// Measures one graph: the form under each interreflection context, ComposeSurface, emission and statistics, against the
	// enumerated paths. exact: the normative rule must match to rounding.
	Row Measure(const std::string& name, const SlabGraph& g, bool exact, const std::string& note = {}, bool exactEmission = true,
		const FlattenOptions& options = {}) {
		const EnumeratedSurfaceReference reference = Enumerate(g);
		const NormalForm form = FlattenSurface(g, kNoTextures, options);
		const NormalFormModel chain(form, InterreflectionContext::ChainStates);
		const NormalFormModel closureAndCover(form, InterreflectionContext::ClosureAndCover);
		const NormalFormModel meanField(form, InterreflectionContext::MeanField);
		const auto ref = [&](Vec3 l, Vec3 v) { return reference.Evaluate(l, v); };
		Row row;
		row.fixture = name;
		row.note = note;
		row.counts = CountNormalForm(form);
		row.paths = static_cast<uint32_t>(reference.PathCount());
		row.chainStates = BsdfError([&](Vec3 l, Vec3 v) { return chain.Evaluate(l, v); }, ref);
		row.closureAndCover = BsdfError([&](Vec3 l, Vec3 v) { return closureAndCover.Evaluate(l, v); }, ref);
		row.meanField = BsdfError([&](Vec3 l, Vec3 v) { return meanField.Evaluate(l, v); }, ref);
		{
			const SurfaceReference compose(ComposeSurface(g, kNoTextures));
			row.composeSurface = BsdfError([&](Vec3 l, Vec3 v) { return compose.Evaluate(l, v); }, ref);
		}
		row.emission = EmissionError([&](Vec3 v) { return chain.Emission(v); }, [&](Vec3 v) { return reference.Emission(v); });
		CoverageStatistics enumerated;
		Require(EnumerateCoverageStatistics(g, kNoTextures, enumerated), "statistics enumeration failed");
		row.statistics = StatisticsError(NormalFormStatistics(form), enumerated);
		Rows().push_back(row);
		if (exact) {
			Require(row.chainStates < kExact, name + Fmt(": normal form differs from the enumerated paths by %.3g", row.chainStates));
		}
		if (exactEmission) {
			Require(row.emission < kExact, name + Fmt(": emission differs from the enumerated paths by %.3g", row.emission));
		}
		Require(row.statistics < 1.0e-12, name + Fmt(": root statistics differ from the enumeration by %.3g", row.statistics));
		return row;
	}

	// --- Fixtures --------------------------------------------------------------------------------------------------

	void TestSingleSlab() {
		{
			Builder t;
			Measure("single slab", t.Finish(t.Dielectric({ 0.7, 0.4, 0.2 }, 0.4, { 0.5, 0.2, 0.1 })), true);
		}
		{
			Builder t;
			const NodeId coat = t.Coat(0.05, 0.1, { 0.8, 0.6, 0.4 }, 1.0e-3);
			const NodeId base = t.Dielectric({ 0.7, 0.4, 0.2 }, 0.5, { 0.4, 0.4, 0.4 });
			Measure("coat over slab", t.Finish(t.b.Layer(coat, base, t.C(1.0e-3))), true);
		}
	}

	void TestMixOfTwoKinds() {
		{
			Builder t;
			const NodeId a = t.Dielectric({ 0.7, 0.4, 0.2 }, 0.45);
			const NodeId b = t.Metal({ 0.95, 0.64, 0.54 }, 0.2);
			Measure("Mix(dielectric, metal)", t.Finish(t.b.Mix(a, b, t.C(0.3))), true);
		}
		{
			// Two cover kinds in one group: a fuzz alternative and a coat alternative, exclusive, over one base.
			Builder t;
			const NodeId fuzz = t.b.Weight(t.Fuzz({ 0.9, 0.3, 0.3 }, 0.6), t.C(0.6));
			const NodeId coat = t.Coat(0.04, 0.15, { 0.9, 0.9, 0.7 }, 1.0e-3);
			const NodeId base = t.Dielectric({ 0.2, 0.5, 0.7 }, 0.6);
			// Validation admits fuzz only as W?(fuzz) directly on a top, so this graph is not validated.
			Measure("Layer(Mix(fuzz, coat), slab)", t.Finish(t.b.Layer(t.b.Mix(fuzz, coat, t.C(0.4)), base, t.C(1.0e-3)), false), true);
		}
	}

	void TestThreeWayMix() {
		Builder t;
		const NodeId a = t.Dielectric({ 0.8, 0.8, 0.8 }, 0.3);
		const NodeId b = t.Metal({ 0.95, 0.64, 0.54 }, 0.15);
		const NodeId c = t.Dielectric({ 0.1, 0.4, 0.1 }, 0.8, { 0.2, 0.0, 0.0 });
		Measure("three-way Mix", t.Finish(t.b.Mix(t.b.Mix(a, b, t.C(0.4)), c, t.C(0.3))), true);
	}

	void TestLayerOverMix() {
		Builder t;
		const NodeId coat = t.Coat(0.05, 0.08, { 1.0, 1.0, 1.0 }, 1.0e-3);
		const NodeId white = t.Dielectric({ 0.95, 0.95, 0.95 }, 0.5);
		const NodeId dark = t.Metal({ 0.05, 0.05, 0.05 }, 0.3);
		const Row row = Measure("Layer(coat, Mix(white, dark metal))", t.Finish(t.b.Layer(coat, t.b.Mix(white, dark, t.C(0.5)), t.C(1.0e-3))), true);
		// The mean-field rule (today's) darkens the white half: its interreflection sees half the albedo beneath the coat.
		Require(row.meanField > 0.1, Fmt("mean-field interreflection unexpectedly close (%.3g)", row.meanField));
	}

	void TestMixInsideTop() {
		Builder t;
		const NodeId coatA = t.Coat(0.04, 0.05, { 0.9, 0.5, 0.3 }, 1.0e-3);
		const NodeId coatB = t.Coat(0.12, 0.45, { 0.4, 0.7, 0.9 }, 1.0e-3);
		const NodeId base = t.Dielectric({ 0.6, 0.6, 0.6 }, 0.5);
		Measure("Layer(Mix(coat A, coat B), slab)", t.Finish(t.b.Layer(t.b.Mix(coatA, coatB, t.C(0.45)), base, t.C(2.0e-3))), true,
			"ComposeSurface averages the two interfaces");
	}

	void TestNestedLayerInTop() {
		{
			Builder t;
			const NodeId c1 = t.Coat(0.04, 0.05, { 0.9, 0.9, 0.9 }, 1.0e-3);
			const NodeId c2 = t.Coat(0.08, 0.3, { 0.6, 0.8, 0.9 }, 1.0e-3);
			const NodeId base = t.Dielectric({ 0.8, 0.5, 0.3 }, 0.5);
			Measure("Layer(Layer(c1, c2), slab)", t.Finish(t.b.Layer(t.b.Layer(c1, c2, t.C(5.0e-4)), base, t.C(2.0e-3))), true,
				"ComposeSurface summarises the top as one interface");
		}
		{
			Builder t;
			const NodeId c1 = t.Coat(0.04, 0.05, { 0.9, 0.9, 0.9 }, 1.0e-3);
			const NodeId c2 = t.Coat(0.08, 0.3, { 0.6, 0.8, 0.9 }, 1.0e-3);
			const NodeId c3 = t.Coat(0.05, 0.6, { 0.9, 0.6, 0.6 }, 1.0e-3);
			const NodeId base = t.Dielectric({ 0.8, 0.5, 0.3 }, 0.5);
			const NodeId top = t.b.Mix(t.b.Layer(c1, c2, t.C(5.0e-4)), c3, t.C(0.35));
			Measure("Layer(Mix(Layer(c1, c2), c3), slab)", t.Finish(t.b.Layer(top, base, t.C(2.0e-3))), true);
		}
	}

	void TestWeightInsideTop() {
		Builder t;
		const NodeId coat = t.Coat(0.05, 0.1, { 0.7, 0.8, 1.0 }, 1.0e-3);
		const NodeId base = t.Dielectric({ 0.9, 0.9, 0.9 }, 0.5);
		Measure("Layer(Weight(coat, 0.35), slab)", t.Finish(t.b.Layer(t.b.Weight(coat, t.C(0.35)), base, t.C(1.0e-3))), true);
	}

	void TestSharedSubtree() {
		Builder t;
		const NodeId coat = t.Coat(0.05, 0.1, { 0.8, 0.8, 0.6 }, 1.0e-3);
		const NodeId a = t.Dielectric({ 0.9, 0.2, 0.2 }, 0.5);
		const NodeId b = t.Metal({ 0.9, 0.9, 0.9 }, 0.25);
		Measure("Mix(Layer(coat, A), Layer(coat, B)), coat shared",
			t.Finish(t.b.Mix(t.b.Layer(coat, a, t.C(1.0e-3)), t.b.Layer(coat, b, t.C(1.0e-3)), t.C(0.6))), true);
	}

	void TestPartialCoverageBeneathCover() {
		{
			// A varnish over a partially covering opaque decal over wood: the varnish's g sees the decal or the wood, never
			// their mean. ChainStates expands the decal's presence; the per-group product cannot.
			Builder t;
			const NodeId varnish = t.Coat(0.05, 0.08, { 1.0, 1.0, 1.0 }, 1.0e-3);
			const NodeId decal = t.Dielectric({ 0.05, 0.05, 0.05 }, 0.4);
			const NodeId wood = t.Dielectric({ 0.9, 0.8, 0.7 }, 0.6);
			const NodeId inner = t.b.Layer(t.b.Weight(decal, t.C(0.5)), wood, t.C(1.0e-4));
			const Row row = Measure("Layer(varnish, Layer(Weight(decal, 0.5), wood))", t.Finish(t.b.Layer(varnish, inner, t.C(1.0e-3))), true);
			Require(row.closureAndCover > 0.05, Fmt("per-group product unexpectedly close (%.3g)", row.closureAndCover));
		}
		{
			// The one inexact case: a covered closure (c2's own reflection) over a random context (the mixed base). Its g sees
			// the base's conditional mean.
			Builder t;
			const NodeId c1 = t.Coat(0.05, 0.08, { 1.0, 1.0, 1.0 }, 1.0e-3);
			const NodeId c2 = t.Coat(0.06, 0.2, { 1.0, 1.0, 1.0 }, 1.0e-3);
			const NodeId white = t.Dielectric({ 0.95, 0.95, 0.95 }, 0.5);
			const NodeId black = t.Dielectric({ 0.02, 0.02, 0.02 }, 0.5);
			const NodeId inner = t.b.Layer(c2, t.b.Mix(white, black, t.C(0.5)), t.C(1.0e-3));
			Measure("Layer(c1, Layer(c2, Mix(white, black)))", t.Finish(t.b.Layer(c1, inner, t.C(1.0e-3))), false, "c2's own lobe under c1: mean of the base");
		}
	}

	// The inexact class swept: a transmitting top (coat or fuzz) under an outer coat, over a random context (a Mix of two bases,
	// or a partial third coat over a base). Reports the worst error found; the doc quotes it as the empirical bound.
	void TestInexactSweep() {
		double worst = 0.0;
		std::string where;
		uint32_t cases = 0;
		for (int topKind = 0; topKind < 2; ++topKind) {
			for (int context = 0; context < 2; ++context) {
				for (double m : { 0.1, 0.5, 0.9 }) {
					for (double f0 : { 0.04, 0.12 }) {
						Builder t;
						const NodeId outer = t.Coat(f0, 0.08, { 1.0, 1.0, 1.0 }, 1.0e-3);
						const NodeId inner = topKind == 0 ? t.Coat(f0, 0.25, { 0.9, 0.95, 1.0 }, 1.0e-3) : t.b.Weight(t.Fuzz({ 0.9, 0.9, 0.9 }, 0.5), t.C(1.0));
						const NodeId white = t.Dielectric({ 0.97, 0.97, 0.97 }, 0.5);
						NodeId below;
						if (context == 0) {
							below = t.b.Mix(white, t.Dielectric({ 0.01, 0.01, 0.01 }, 0.5), t.C(m));
						} else {
							below = t.b.Layer(t.b.Weight(t.Dielectric({ 0.01, 0.01, 0.01 }, 0.4), t.C(m)), white, t.C(1.0e-4));
						}
						const SlabGraph g = t.Finish(t.b.Layer(outer, t.b.Layer(inner, below, t.C(1.0e-3)), t.C(1.0e-3)), topKind == 0);
						const EnumeratedSurfaceReference reference = Enumerate(g);
						const NormalFormModel model(FlattenSurface(g, kNoTextures));
						const double e = BsdfError([&](Vec3 l, Vec3 v) { return model.Evaluate(l, v); }, [&](Vec3 l, Vec3 v) { return reference.Evaluate(l, v); });
						++cases;
						if (e > worst) {
							worst = e;
							where = std::string(topKind == 0 ? "coat" : "fuzz") + (context == 0 ? " over Mix(white, black)" : " over W(black) on white") +
									Fmt(", m %.1f, F0 %.2f", m, f0);
						}
					}
				}
			}
		}
		Row row;
		row.fixture = Fmt("sweep: covered coat/fuzz over a random context, %.0f cases", cases);
		row.chainStates = worst;
		row.closureAndCover = row.meanField = row.composeSurface = row.emission = row.statistics = -1.0;
		row.note = "worst: " + where;
		Rows().push_back(row);
		Require(worst < 0.05, Fmt("the inexact class exceeds 5%% (%.3g)", worst));
	}

	void TestCorrelatedMasks() {
		{
			Builder t;
			const ValueId w = t.C(0.4);
			const NodeId coat = t.Coat(0.05, 0.1, { 0.8, 0.8, 0.6 }, 1.0e-3);
			const NodeId base = t.Dielectric({ 0.9, 0.5, 0.2 }, 0.5);
			const SlabGraph g = t.Finish(t.b.Layer(t.b.Weight(coat, w), t.b.Weight(base, w), t.C(1.0e-3)));
			Measure("Layer(Weight(coat, w), Weight(slab, w))", g, true);
			FlattenOptions independent;
			independent.expandCorrelatedMasks = false;
			const EnumeratedSurfaceReference reference = Enumerate(g);
			const NormalFormModel off(FlattenSurface(g, kNoTextures, independent));
			Row row;
			row.fixture = "  same, masks taken as independent";
			row.chainStates = BsdfError([&](Vec3 l, Vec3 v) { return off.Evaluate(l, v); }, [&](Vec3 l, Vec3 v) { return reference.Evaluate(l, v); });
			row.closureAndCover = row.meanField = row.composeSurface = row.emission = row.statistics = -1.0;
			row.counts = CountNormalForm(off.Form());
			row.paths = static_cast<uint32_t>(reference.PathCount());
			Rows().push_back(row);
			Require(row.chainStates > 0.1, "independent masks unexpectedly match the correlated reference");
		}
		{
			// The shared weight sits on a top and on one alternative of a Mix below: no factoring applies, Shannon expansion does.
			Builder t;
			const ValueId w = t.C(0.6);
			const NodeId coat = t.Coat(0.05, 0.1, { 0.8, 0.8, 0.6 }, 1.0e-3);
			const NodeId y = t.Dielectric({ 0.9, 0.9, 0.9 }, 0.5);
			const NodeId z = t.Metal({ 0.9, 0.6, 0.3 }, 0.3);
			const NodeId bottom = t.b.Mix(t.b.Weight(y, w), z, t.C(0.3));
			Measure("Layer(Weight(coat, w), Mix(Weight(Y, w), Z))", t.Finish(t.b.Layer(t.b.Weight(coat, w), bottom, t.C(1.0e-3))), true);
		}
	}

	void TestEmissionUnderCovers() {
		Builder t;
		const NodeId coat = t.Coat(0.06, 0.1, { 0.5, 0.7, 0.9 }, 1.0e-3);
		const NodeId a = t.Dielectric({ 0.5, 0.5, 0.5 }, 0.5, { 2.0, 1.0, 0.5 });
		const NodeId b = t.Dielectric({ 0.9, 0.9, 0.9 }, 0.5, { 0.2, 0.4, 1.0 });
		const NodeId inner = t.b.Layer(t.b.Weight(t.Coat(0.04, 0.3, { 0.9, 0.9, 0.9 }, 1.0e-3), t.C(0.5)), t.b.Mix(a, b, t.C(0.3)), t.C(1.0e-3));
		const SlabGraph g = t.Finish(t.b.Layer(t.b.Weight(coat, t.C(0.7)), inner, t.C(2.0e-3)));
		Measure("emission: Layer(W(coat), Layer(W(coat), Mix(e1, e2)))", g, false, "inner coat's lobe over the mixed base");
		// The rejected rule of item 18: attenuation folded at normal incidence when flattening.
		const EnumeratedSurfaceReference reference = Enumerate(g);
		const NormalFormModel model(FlattenSurface(g, kNoTextures));
		double worst = 0.0;
		for (Vec3 v : Views()) {
			worst = (std::max)(worst, RelativeError(model.EmissionAtNormalIncidence(), reference.Emission(v)));
		}
		Row row;
		row.fixture = "  same, emission folded at normal incidence";
		row.chainStates = row.closureAndCover = row.meanField = row.composeSurface = row.statistics = -1.0;
		row.emission = worst;
		row.counts = CountNormalForm(model.Form());
		row.paths = static_cast<uint32_t>(reference.PathCount());
		Rows().push_back(row);
		Require(worst > 0.1, Fmt("normal-incidence folding unexpectedly close (%.3g)", worst));
	}

	// --- Run-time operators ------------------------------------------------------------------------------------------

	SlabGraph CoatedMix() {
		Builder t;
		const NodeId coat = t.Coat(0.05, 0.08, { 0.9, 0.95, 1.0 }, 1.0e-3);
		const NodeId white = t.Dielectric({ 0.9, 0.9, 0.9 }, 0.5, { 0.3, 0.1, 0.0 });
		const NodeId metal = t.Metal({ 0.95, 0.64, 0.54 }, 0.25);
		return t.Finish(t.b.Layer(t.b.Weight(coat, t.C(0.8)), t.b.Mix(white, metal, t.C(0.35)), t.C(1.0e-3)));
	}

	SlabGraph Deposit() {
		Builder t;
		const NodeId water = t.Coat(0.02, 0.05, { 0.95, 0.97, 1.0 }, 1.0e-3);
		const NodeId dust = t.Dielectric({ 0.6, 0.55, 0.5 }, 0.9);
		return t.Finish(t.b.Mix(water, t.b.Weight(dust, t.C(0.5)), t.C(0.3)));
	}

	double FormDifference(const NormalForm& a, const NormalForm& b) {
		const NormalFormModel ma(a);
		const NormalFormModel mb(b);
		double worst = BsdfError([&](Vec3 l, Vec3 v) { return ma.Evaluate(l, v); }, [&](Vec3 l, Vec3 v) { return mb.Evaluate(l, v); });
		worst = (std::max)(worst, EmissionError([&](Vec3 v) { return ma.Emission(v); }, [&](Vec3 v) { return mb.Emission(v); }));
		return (std::max)(worst, StatisticsError(NormalFormStatistics(a), NormalFormStatistics(b)));
	}

	void TestMixOver() {
		const SlabGraph a = CoatedMix();
		const SlabGraph b = Deposit();
		const NormalForm fa = FlattenSurface(a, kNoTextures);
		const NormalForm fb = FlattenSurface(b, kNoTextures);
		for (double w : { 0.0, 0.37, 1.0 }) {
			const SlabGraph composed = ComposeMix(a, b, w);
			const double vsGraph = FormDifference(MixOver(fa, fb, w), FlattenSurface(composed, kNoTextures));
			Require(vsGraph < 1.0e-12, Fmt("MixOver(w = %.2f) differs from flattening the composed graph by %.3g", w, vsGraph));
		}
		Measure("MixOver(coated mix, deposit, 0.37) as a graph", ComposeMix(a, b, 0.37), true);
		// Endpoints are branches: the forms come back unchanged.
		Require(FormDifference(MixOver(fa, fb, 0.0), fa) == 0.0 && FormDifference(MixOver(fa, fb, 1.0), fb) == 0.0, "MixOver endpoints are not exact");
	}

	void TestLayerOver() {
		const SlabGraph base = CoatedMix();
		const SlabGraph top = Deposit();
		const NormalForm fbase = FlattenSurface(base, kNoTextures);
		const NormalForm ftop = FlattenSurface(top, kNoTextures);
		for (double c : { 0.0, 0.6, 1.0 }) {
			const SlabGraph composed = ComposeLayer(base, top, c, 2.0e-3);
			const double vsGraph = FormDifference(LayerOver(fbase, ftop, c, 2.0e-3), FlattenSurface(composed, kNoTextures));
			Require(vsGraph < 1.0e-12, Fmt("LayerOver(c = %.2f) differs from flattening the composed graph by %.3g", c, vsGraph));
		}
		Measure("LayerOver(coated mix, deposit, 0.6) as a graph", ComposeLayer(base, top, 0.6, 2.0e-3), false, "the coat's lobe over the mixed base");
		Require(FormDifference(LayerOver(fbase, ftop, 0.0, 2.0e-3), fbase) == 0.0, "LayerOver(c = 0) is not the base");
		// A top that is itself layered: its inner group must see the new base beneath it.
		Builder t;
		const NodeId c1 = t.Coat(0.04, 0.05, { 0.9, 0.9, 0.9 }, 1.0e-3);
		const NodeId c2 = t.Coat(0.08, 0.3, { 0.6, 0.8, 0.9 }, 1.0e-3);
		const SlabGraph layeredTop = t.Finish(t.b.Layer(c1, t.b.Weight(c2, t.C(0.7)), t.C(5.0e-4)));
		const SlabGraph composed = ComposeLayer(base, layeredTop, 0.6, 2.0e-3);
		const double vsGraph = FormDifference(LayerOver(fbase, FlattenSurface(layeredTop, kNoTextures), 0.6, 2.0e-3), FlattenSurface(composed, kNoTextures));
		Require(vsGraph < 1.0e-12, Fmt("LayerOver with a layered top differs from the composed graph by %.3g", vsGraph));
		Measure("LayerOver(coated mix, Layer(c1, W(c2)), 0.6) as a graph", composed, false, "W(c2) partial under c1, over a mixed base");
	}

	void TestEnergy() {
		// White furnace: a white base, the same base under a clear coat, and run-time blends of the two.
		Builder t;
		const NodeId white = t.Dielectric({ 1.0, 1.0, 1.0 }, 0.5);
		const SlabGraph whiteGraph = t.Finish(white);
		Builder u;
		const NodeId coat = u.Coat(0.04, 0.1, { 1.0, 1.0, 1.0 }, 1.0e-3);
		const NodeId white2 = u.Dielectric({ 1.0, 1.0, 1.0 }, 0.5);
		const SlabGraph coated = u.Finish(u.b.Layer(coat, white2, u.C(1.0e-3)));
		Builder c;
		const SlabGraph clear = c.Finish(c.Coat(0.04, 0.1, { 1.0, 1.0, 1.0 }, 1.0e-3));
		const NormalForm fw = FlattenSurface(whiteGraph, kNoTextures);
		const NormalForm fc = FlattenSurface(coated, kNoTextures);
		const NormalForm fclear = FlattenSurface(clear, kNoTextures);
		// The operators add no energy: MixOver's albedo is (1 - w) A + w B, and LayerOver's is linear in the coverage between
		// the base and the fully covered base (the top's own interreflection does not depend on its coverage). So a blend never
		// exceeds its endpoints, which are compile-time surfaces. The endpoints' own furnace (the coat over white reads up to
		// 1.004 at normal incidence) is the layer model's (SlabCompose.h CoverInterreflection), reported, not the operators'.
		double worstLinearity = 0.0;
		double worstEndpoint = 0.0;
		for (double mu : { 0.2, 0.6, 1.0 }) {
			const Vec3 v = DirectionFromCosine(mu);
			const double aw = NormalFormModel(fw).DirectionalAlbedo(v).x;
			const double ac = NormalFormModel(fc).DirectionalAlbedo(v).x;
			const double afull = NormalFormModel(LayerOver(fw, fclear, 1.0, 1.0e-3)).DirectionalAlbedo(v).x;
			worstEndpoint = (std::max)({ worstEndpoint, aw, ac, afull });
			for (double w : { 0.0, 0.25, 0.5, 0.75, 1.0 }) {
				const double am = NormalFormModel(MixOver(fw, fc, w)).DirectionalAlbedo(v).x;
				const double al = NormalFormModel(LayerOver(fw, fclear, w, 1.0e-3)).DirectionalAlbedo(v).x;
				worstLinearity = (std::max)(worstLinearity, std::abs(am - ((1.0 - w) * aw + w * ac)));
				worstLinearity = (std::max)(worstLinearity, std::abs(al - ((1.0 - w) * aw + w * afull)));
			}
		}
		std::printf("  energy: white furnace endpoints up to %.4f; MixOver and LayerOver linear in w to %.2g\n", worstEndpoint, worstLinearity);
		Require(worstLinearity < 1.0e-9, Fmt("a run-time blend is not the convex combination of its endpoints (%.3g)", worstLinearity));
		Require(worstEndpoint < 1.01, Fmt("white furnace endpoint above 1.01 (%.4f)", worstEndpoint));
	}

	void PrintTable() {
		std::printf("\n| Fixture | Closures | Groups | Cover refs | Chain states | g per pixel | Paths | ChainStates (normative) | ClosureAndCover | MeanField | ComposeSurface | Emission | Root C, U |\n");
		std::printf("|---|---|---|---|---|---|---|---|---|---|---|---|---|\n");
		const auto cell = [](double e) {
			char buffer[32];
			if (e < 0.0) {
				std::snprintf(buffer, sizeof(buffer), "—");
			} else if (e < 1.0e-12) {
				std::snprintf(buffer, sizeof(buffer), "<1e-12");
			} else {
				std::snprintf(buffer, sizeof(buffer), "%.2g", e);
			}
			return std::string(buffer);
		};
		for (const Row& r : Rows()) {
			std::printf("| %s | %u | %u | %u | %u | %u | %u | %s | %s | %s | %s | %s | %s |%s%s\n", r.fixture.c_str(), r.counts.closures, r.counts.groups,
				r.counts.coverReferences, r.counts.chainStates, r.counts.interreflections, r.paths, cell(r.chainStates).c_str(), cell(r.closureAndCover).c_str(), cell(r.meanField).c_str(),
				cell(r.composeSurface).c_str(), cell(r.emission).c_str(), cell(r.statistics).c_str(), r.note.empty() ? "" : " ", r.note.c_str());
		}
	}

	struct TestCase {
		const char* name;
		void (*fn)();
	};

} // namespace

int main() {
	const TestCase tests[] = {
		{ "SingleSlab", TestSingleSlab },
		{ "MixOfTwoKinds", TestMixOfTwoKinds },
		{ "ThreeWayMix", TestThreeWayMix },
		{ "LayerOverMix", TestLayerOverMix },
		{ "MixInsideTop", TestMixInsideTop },
		{ "NestedLayerInTop", TestNestedLayerInTop },
		{ "WeightInsideTop", TestWeightInsideTop },
		{ "SharedSubtree", TestSharedSubtree },
		{ "PartialCoverageBeneathCover", TestPartialCoverageBeneathCover },
		{ "InexactSweep", TestInexactSweep },
		{ "CorrelatedMasks", TestCorrelatedMasks },
		{ "EmissionUnderCovers", TestEmissionUnderCovers },
		{ "MixOver", TestMixOver },
		{ "LayerOver", TestLayerOver },
		{ "Energy", TestEnergy },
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
	PrintTable();
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
