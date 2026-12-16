// Folds (Materials_Overhaul_Plan.md §11.5 OP9.3; SlabCore MaterialGraph.h "Folds", MaterialFold.h): each combine against its
// unrolled expansion (the source graph's reference, and the compiled canonical graph's loop) over lists shorter than, equal to and
// longer than max; the endpoints (a list of one is the body alone, count 0 the default); program identity (max enters it, a
// list's contents do not); the gradient through a sum fold against central differences and the unrolled graph's; the
// generated loop's shape (one list open per coordinate and per fold, W104). CPU only: the GPU loop is MaterialsCodegenGpuTests'.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "Materials/MaterialsMtlx.h"
#include "Materials/ProviderLibrary.h"
#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialDerivatives.h"
#include "SlabCore/MaterialFold.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialHlsl.h"
#include "SlabCore/MaterialProgram.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReference.h"
#include "SlabCore/MaterialValidate.h"
#include "SlabCore/SlabTables.h"

using namespace slab::mg;
using B = MaterialGraphBuilder;

namespace {

	void Require(bool condition, const std::string& message) {
		if (!condition) throw std::runtime_error(message);
	}

	constexpr const char* kLibrary = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <br_external name="layers" brshape="view" brexport="Fold::Records" brstate="Fold::State" braddressing="world-planar"
               brrecord="tint:color3, w:float, rough:float, key:float, offset:vector2">
    <input name="name" type="string" value="fold.list" />
  </br_external>
</materialx>
)";

	const ProviderRegistry& Registry() {
		static const ProviderRegistry registry = [] {
			ProviderRegistry r;
			RegisterHostProviders(r);
			const materials::ProviderLibrary library = materials::mtlx::ParseProviderLibrary(kLibrary, "FoldHost/", "fold.mtlx");
			Require(!library.HasErrors(), "the fold library:\n" + FormatDiagnostics(library.diagnostics));
			for (const ProviderRegistration& p : library.providers) Require(r.Register(p).empty(), "registers " + p.name);
			return r;
		}();
		return registry;
	}

	RecordValues Record(double r, double w, double rough, double key, double ox = 0.0) {
		return RecordValues{ { "tint", Value::Color3(r, 0.5 * r + 0.1, 0.3) }, { "w", Value::Float(w) }, { "rough", Value::Float(rough) },
			{ "key", Value::Float(key) }, { "offset", Value::Vector2(ox, 0.5 * ox) } };
	}

	// Lists of 0, 1, 3 (below max), 4 (max) and 6 (past it) records; weights summing below and above 1.
	std::vector<std::vector<RecordValues>> Lists() {
		const std::vector<RecordValues> all = { Record(0.9, 0.3, 0.2, 0.4, 0.1), Record(0.2, 0.25, 0.7, 0.9, -0.2), Record(0.5, 0.2, 0.4, 0.1, 0.05),
			Record(0.7, 0.6, 0.3, 0.9, 0.3), Record(0.1, 0.5, 0.9, 2.0, -0.4), Record(0.3, 0.4, 0.5, 3.0, 0.2) };
		std::vector<std::vector<RecordValues>> out;
		for (size_t n : { 0u, 1u, 3u, 4u, 6u }) {
			out.emplace_back(all.begin(), all.begin() + n);
		}
		return out;
	}

	enum class Body { Value, Argmax, Surface };

	// The bodies: tint[i] * scale (a sum), tint[i] with key[i] (an argmax), a slab of tint[i] and rough[i] with weight w[i] * scale
	// (the mixes).
	uint32_t AddBody(B& b, Body kind) {
		B body("ND_fold_body");
		const Port index = body.Parameter("index", { BaseType::Integer, Space::None }, Value::Integer(0));
		const Port scale = body.Parameter("scale", { BaseType::Float, Space::None }, Value::Float(1.0));
		const NodeId tint = body.ListGet("fold.list", "tint", BaseType::Color3, index, Value::Color3(0.0, 0.0, 0.0), MissingPolicy::Default, kWorkingColorSpace, "tint");
		std::vector<std::pair<std::string, Port>> outputs;
		switch (kind) {
		case Body::Value: {
			const NodeId out = body.Node("multiply", BaseType::Color3, { Arg("in1", B::Out(tint)), Arg("in2", scale) }, "scaled");
			outputs = { { "out", B::Out(out) } };
			break;
		}
		case Body::Argmax: {
			const NodeId key = body.ListGet("fold.list", "key", BaseType::Float, index, Value::Float(0.0), MissingPolicy::Default, kWorkingColorSpace, "key");
			outputs = { { "out", B::Out(tint) }, { "key", B::Out(key) } };
			break;
		}
		case Body::Surface: {
			const NodeId rough = body.ListGet("fold.list", "rough", BaseType::Float, index, Value::Float(0.5), MissingPolicy::Default, kWorkingColorSpace, "rough");
			const NodeId w = body.ListGet("fold.list", "w", BaseType::Float, index, Value::Float(0.0), MissingPolicy::Default, kWorkingColorSpace, "w");
			const NodeId weight = body.Node("multiply", BaseType::Float, { Arg("in1", B::Out(w)), Arg("in2", scale) }, "weight");
			const NodeId s = body.Closure("br_slab", { Arg("diffuse_albedo", B::Out(tint)), Arg("roughness", B::Out(rough)) }, "layer");
			outputs = { { "out", B::Out(s) }, { "weight", B::Out(weight) } };
			break;
		}
		}
		return b.AddFunction("ND_fold_body", "fold_body", std::move(body), std::move(outputs));
	}

	// A material of one fold: value folds export out (and key) as blends over a constant slab; surface folds are the surface.
	MaterialGraph Material(FoldCombine combine, int32_t max, bool withDefault, double scale = 1.0) {
		B b("fold_" + std::string(FoldCombineName(combine)));
		const Body kind = combine == FoldCombine::Sum ? Body::Value : combine == FoldCombine::Argmax ? Body::Argmax : Body::Surface;
		const uint32_t f = AddBody(b, kind);
		std::variant<Port, Value> fallback = Value::Color3(0.05, 0.1, 0.15);
		if (kind == Body::Surface) {
			fallback = withDefault ? std::variant<Port, Value>(B::Out(b.Closure("br_slab", { Arg("diffuse_albedo", Value::Color3(0.6, 0.6, 0.6)), Arg("roughness", 0.8) }, "base")))
								   : std::variant<Port, Value>(Value::EmptySurface());
		}
		const NodeId fold = b.Fold(f, "fold.list", combine, max, fallback, { Arg("scale", scale) }, "fold");
		MaterialGraph g;
		if (kind == Body::Surface) {
			b.Outputs().surface = B::Out(fold, 0);
			g = b.Build();
			g.outputs.blend.push_back({ "weight", B::Out(fold, 1) });
		} else {
			b.Outputs().surface = B::Out(b.Closure("br_slab", { Arg("roughness", 0.5) }, "plain"));
			g = b.Build();
			g.outputs.blend.push_back({ "out", B::Out(fold, 0) });
			if (kind == Body::Argmax) {
				g.outputs.blend.push_back({ "key", B::Out(fold, 1) });
			}
		}
		return g;
	}

	ReferenceInputs Inputs(const std::vector<RecordValues>& list) {
		ReferenceInputs in;
		in.sample.values["Pworld"] = Value::Vector3(0.25, 0.5, 0.0);
		in.sample.lists["fold.list"] = list;
		return in;
	}

	// What a material evaluates to: its blend exports and its surface's normal form (closures with weights, splits).
	struct Evaluated {
		std::vector<std::pair<std::string, Value>> blends;
		ReferenceMaterial material;
	};

	// chained: the graph chains parameter mixes (a parameter fold's expansion): the link's structure error is expected there, and
	// the reference evaluates the chain (ReferenceInputs::chainedParameterMixes).
	Evaluated Evaluate(const MaterialGraph& g, const ReferenceInputs& inputs, bool chained = false) {
		LinkResult link = Link(g, Registry());
		if (chained) {
			std::erase_if(link.diagnostics, [](const Diagnostic& d) { return d.code == DiagnosticCode::ParameterStructure; });
		}
		Require(!HasErrors(link.diagnostics), "the link:\n" + FormatDiagnostics(link.diagnostics));
		ReferenceInputs in = inputs;
		in.chainedParameterMixes = chained;
		MaterialReference reference(g, link, in, &slab::BakedSlabTables());
		Evaluated e;
		for (const BlendExport& x : g.outputs.blend) {
			e.blends.emplace_back(x.name, reference.Evaluate(x.port));
		}
		std::sort(e.blends.begin(), e.blends.end(), [](const auto& a, const auto& b) { return a.first < b.first; }); // canonical order
		e.material = reference.EvaluateMaterial();
		Require(!HasErrors(e.material.diagnostics), "the reference:\n" + FormatDiagnostics(e.material.diagnostics));
		return e;
	}

	bool Close(double a, double b, double tolerance) { return std::abs(a - b) <= tolerance * std::max(1.0, std::max(std::abs(a), std::abs(b))); }
	bool Close(const slab::Vec3& a, const slab::Vec3& b, double tolerance) { return Close(a.x, b.x, tolerance) && Close(a.y, b.y, tolerance) && Close(a.z, b.z, tolerance); }

	std::string Describe(const Evaluated& e) {
		std::string s;
		for (const auto& [name, v] : e.blends) {
			s += name + "=" + FormatValue(v) + " ";
		}
		s += "coverage=" + std::to_string(e.material.coverage) + " lowered=" + std::to_string(e.material.lowered.nodes.size()) + " diag=" +
			FormatDiagnostics(e.material.diagnostics) + " closures:";
		for (const slab::NormalFormClosure& c : e.material.form.closures) {
			const slab::SlabParameters& p = c.parameters;
			s += " [w " + std::to_string(c.weight) + " albedo " + std::to_string(p.diffuseAlbedo.x) + "," + std::to_string(p.diffuseAlbedo.y) + " r " +
				std::to_string(p.roughness) + "]";
		}
		return s;
	}

	// The same values: blends component by component, the coverage, and the closures' weights and parameters (zero-weight closures
	// aside: an exact fold keeps every element's closure, the expansion its own zero-weight mixes).
	void RequireSame(const Evaluated& a, const Evaluated& b, double tolerance, const std::string& what) {
		Require(a.blends.size() == b.blends.size(), what + ": blend counts");
		for (size_t k = 0; k < a.blends.size(); ++k) {
			const Value &x = a.blends[k].second, &y = b.blends[k].second;
			bool same = x.type == y.type;
			for (uint32_t c = 0; same && c < x.Components(); ++c) {
				same = Close(x.f[c], y.f[c], tolerance);
			}
			Require(same, what + ": blend " + a.blends[k].first + "\n  " + Describe(a) + "\n  " + Describe(b));
		}
		Require(Close(a.material.coverage, b.material.coverage, tolerance), what + ": coverage\n  " + Describe(a) + "\n  " + Describe(b));
		const auto weighted = [](const ReferenceMaterial& m) {
			std::vector<slab::NormalFormClosure> out;
			for (const slab::NormalFormClosure& c : m.form.closures) {
				if (c.weight > 1e-12) out.push_back(c);
			}
			return out;
		};
		const std::vector<slab::NormalFormClosure> x = weighted(a.material), y = weighted(b.material);
		bool same = x.size() == y.size();
		for (size_t i = 0; same && i < x.size(); ++i) {
			const slab::SlabParameters &p = x[i].parameters, &q = y[i].parameters;
			same = Close(x[i].weight, y[i].weight, tolerance) && Close(p.diffuseAlbedo, q.diffuseAlbedo, tolerance) && Close(p.f0, q.f0, tolerance) &&
				Close(p.f90, q.f90, tolerance) && Close(p.roughness, q.roughness, tolerance) && Close(p.emission, q.emission, tolerance);
		}
		Require(same, what + ": closures\n  " + Describe(a) + "\n  " + Describe(b));
	}

	// The compiled program's canonical graph at an instance (the loop the generated code runs, as the reference evaluates it).
	MaterialGraph Canonical(const MaterialGraph& g, std::shared_ptr<const Program>* program = nullptr) {
		CompileOptions options;
		options.tables = &slab::BakedSlabTables();
		const CompileResult r = CompileMaterial(g, Registry(), options);
		Require(r.Ok(), "compiles:\n" + FormatDiagnostics(r.diagnostics));
		if (program) *program = r.program;
		return InstantiateProgram(*r.program, r.instance);
	}

	// T1: each combine against its unrolled expansion, on the source graph and on the compiled canonical graph.
	void TestCombines() {
		for (const FoldCombine combine : { FoldCombine::Sum, FoldCombine::Argmax, FoldCombine::Parameter, FoldCombine::Exact }) {
			for (const bool withDefault : { false, true }) {
				if (withDefault && (combine == FoldCombine::Sum || combine == FoldCombine::Argmax)) {
					continue; // value folds always have a default (the colour above)
				}
				const int32_t max = 4;
				const MaterialGraph g = Material(combine, max, withDefault, 1.5);
				const MaterialGraph unrolled = ExpandFolds(g, FoldExpansion::All);
				Require(!HasFolds(unrolled) && HasFolds(g), "the expansion has no folds");
				// A parameter fold's expansion chains parameter mixes, which documents may not (the generated code keeps one merge per
				// pair): it is the reference's form, evaluated, not compiled.
				if (combine != FoldCombine::Parameter) {
					Require(!HasErrors(ValidateGraph(unrolled)), "the expansion validates:\n" + FormatDiagnostics(ValidateGraph(unrolled)));
				}
				const MaterialGraph canonical = Canonical(g);
				for (const std::vector<RecordValues>& list : Lists()) {
					const std::string what = std::string(FoldCombineName(combine)) + (withDefault ? " with a default" : "") + ", " + std::to_string(list.size()) +
						" records";
					const Evaluated loop = Evaluate(g, Inputs(list));
					RequireSame(loop, Evaluate(unrolled, Inputs(list), combine == FoldCombine::Parameter), 1e-12, what + " (source vs unrolled)");
					RequireSame(loop, Evaluate(canonical, Inputs(list)), 1e-9, what + " (source vs canonical loop)");
				}
			}
		}
		std::printf("  combines: sum, argmax, parameter and exact against the unrolled graph and the canonical loop\n");
	}

	// The endpoints: a list of one is the body alone (a sum at default 0, a parameter fold without a default at weight 1); count 0
	// is the default.
	void TestEndpoints() {
		const std::vector<RecordValues> one = { Record(0.6, 1.0, 0.35, 0.5) };
		{
			const Evaluated e = Evaluate(Material(FoldCombine::Sum, 4, false), Inputs(one));
			const Value& out = e.blends[0].second;
			Require(Close(out.f[0], 0.05 + 0.6, 1e-12) && Close(out.f[1], 0.1 + 0.4, 1e-12) && Close(out.f[2], 0.15 + 0.3, 1e-12), "a sum over one record");
			const Evaluated none = Evaluate(Material(FoldCombine::Sum, 4, false), Inputs({}));
			Require(none.blends[0].second == Value::Color3(0.05, 0.1, 0.15), "a sum over none is the default");
			const Evaluated argNone = Evaluate(Material(FoldCombine::Argmax, 4, false), Inputs({}));
			// blends by name: key, out
			Require(argNone.blends[1].second == Value::Color3(0.05, 0.1, 0.15) && argNone.blends[0].second == Value::Float(0.0), "an argmax over none: " + Describe(argNone));
		}
		{
			// The body alone: its slab at the record.
			B b("alone");
			const NodeId s = b.Closure("br_slab", { Arg("diffuse_albedo", Value::Color3(0.6, 0.4, 0.3)), Arg("roughness", 0.35) });
			b.Outputs().surface = B::Out(s);
			const Evaluated alone = Evaluate(b.Build(), Inputs({}));
			for (const FoldCombine combine : { FoldCombine::Parameter, FoldCombine::Exact }) {
				const Evaluated e = Evaluate(Material(combine, 4, false), Inputs(one));
				Evaluated a = alone;
				a.blends = e.blends; // the fold's weight export, not the plain material's
				RequireSame(e, a, 1e-12, std::string(FoldCombineName(combine)) + " over one record is the body");
				for (const bool withDefault : { false, true }) {
					const Evaluated none = Evaluate(Material(combine, 4, withDefault), Inputs({}));
					Require(Close(none.material.coverage, withDefault ? 1.0 : 0.0, 1e-12), std::string(FoldCombineName(combine)) + " over none: coverage");
				}
			}
		}
		std::printf("  endpoints: one record is the body, none the default\n");
	}

	// Program identity: max enters it; the list's contents are per sample and do not; the combine does.
	void TestIdentity() {
		std::shared_ptr<const Program> a, b, c, d;
		Canonical(Material(FoldCombine::Parameter, 4, true), &a);
		Canonical(Material(FoldCombine::Parameter, 4, true), &b);
		Canonical(Material(FoldCombine::Parameter, 5, true), &c);
		Canonical(Material(FoldCombine::Sum, 4, false), &d);
		Require(a->hash == b->hash, "one material, one program");
		Require(a->hash != c->hash, "max enters program identity");
		Require(a->hash != d->hash, "the combine enters program identity");
		// The scale argument is a material constant: another value, the same program.
		std::shared_ptr<const Program> e;
		Canonical(Material(FoldCombine::Parameter, 4, true, 0.5), &e);
		Require(a->hash == e->hash, "an argument's value is an instance's");
		// An exact fold over max 2 is its unrolled chain: two closures and the default's.
		std::shared_ptr<const Program> x;
		Canonical(Material(FoldCombine::Exact, 2, true), &x);
		Require(x->fitShape.closures.size() == 3u, "an exact fold of max 2: " + std::to_string(x->fitShape.closures.size()) + " closures");
		std::printf("  identity: max and the combine enter it, list contents and argument values do not\n");
	}

	// T1 derivatives: a sum fold of texcoord offsets read by an image: its coordinate's gradient against central differences of the
	// seed, and against the unrolled graph's.
	void TestGradients() {
		const std::array<Value, 2> seed{ Value::Vector2(0.013, -0.004), Value::Vector2(0.002, 0.017) };
		const auto build = [](bool unroll) {
			B b("fold_uv");
			B body("ND_fold_uv");
			const Port index = body.Parameter("index", { BaseType::Integer, Space::None }, Value::Integer(0));
			const Port uv = body.Parameter("uv", { BaseType::Vector2, Space::None }, Value::Vector2(0.0, 0.0));
			const NodeId w = body.ListGet("fold.list", "w", BaseType::Float, index, Value::Float(0.0), MissingPolicy::Default, kWorkingColorSpace, "w");
			const NodeId o = body.ListGet("fold.list", "offset", BaseType::Vector2, index, Value::Vector2(0.0, 0.0), MissingPolicy::Default, kWorkingColorSpace, "o");
			const NodeId scaled = body.Node("multiply", BaseType::Vector2, { Arg("in1", uv), Arg("in2", B::Out(w)) }, "scaled");
			const NodeId sq = body.Node("multiply", BaseType::Vector2, { Arg("in1", B::Out(scaled)), Arg("in2", B::Out(scaled)) }, "sq");
			const NodeId out = body.Node("add", BaseType::Vector2, { Arg("in1", B::Out(sq)), Arg("in2", B::Out(o)) }, "out");
			const uint32_t f = b.AddFunction("ND_fold_uv", "fold_uv", std::move(body), { { "out", B::Out(out) } });
			const Port uv0 = b.Geomprop("UV0");
			const NodeId fold = b.Fold(f, "fold.list", FoldCombine::Sum, 4, Value::Vector2(0.0, 0.0), { Arg("uv", uv0) }, "fold");
			const NodeId image = b.Node("image", BaseType::Color3, { Arg("file", Value::Filename("fold.png")), Arg("texcoord", B::Out(fold)) }, "image");
			b.Outputs().surface = B::Out(b.Closure("br_slab", { Arg("diffuse_albedo", B::Out(image)) }));
			MaterialGraph g = b.Build();
			return unroll ? ExpandFolds(g, FoldExpansion::All) : g;
		};
		const auto at = [&](const MaterialGraph& canonical, Value uv, const GradientInputs& gradients) {
			ReferenceInputs in = Inputs(Lists()[2]);
			in.sample.values["uv0"] = uv;
			in.texels = [](const TextureQuery&) -> std::optional<std::array<double, 4>> { return std::array<double, 4>{ 0.5, 0.5, 0.5, 1.0 }; };
			const GradientEvaluation ev = EvaluateGradients(canonical, Link(canonical, Registry()), in, gradients, &slab::BakedSlabTables());
			Require(ev.consumers.size() == 1u, "one gradient consumer");
			return ev.consumers[0].coordinate;
		};
		GradientInputs gradients;
		gradients.seeds["uv0"] = seed;
		const Value uv = Value::Vector2(0.3, 0.6);
		const MaterialGraph loop = Canonical(build(false));
		const MaterialGraph unrolled = Canonical(build(true));
		const Dual d = at(loop, uv, gradients);
		const Dual u = at(unrolled, uv, gradients);
		const double h = 1e-5;
		for (int axis = 0; axis < 2; ++axis) {
			Value plus = uv, minus = uv;
			for (uint32_t c = 0; c < 2; ++c) {
				plus.f[c] += h * seed[axis].f[c];
				minus.f[c] -= h * seed[axis].f[c];
			}
			const Value a = at(loop, plus, {}).value, b = at(loop, minus, {}).value;
			for (uint32_t c = 0; c < 2; ++c) {
				const double fd = (a.f[c] - b.f[c]) / (2.0 * h);
				Require(Close(d.gradient[axis].f[c], fd, 1e-6), "the fold's gradient against central differences: " + FormatValue(d.gradient[axis]) + " vs " +
					std::to_string(fd));
				Require(Close(d.gradient[axis].f[c], u.gradient[axis].f[c], 1e-12), "the fold's gradient against the unrolled graph's");
			}
		}
		Require(Close(d.value.f[0], u.value.f[0], 1e-12) && Close(d.value.f[1], u.value.f[1], 1e-12), "the coordinate against the unrolled graph's");
		std::printf("  gradients: a sum fold's coordinate against central differences and the unrolled graph\n");
	}

	// The generated loop: one [loop] per fold, the list opened once before it (W104), the merge include for parameter folds only.
	void TestGenerated() {
		const auto generate = [](const MaterialGraph& g) {
			const CompileResult r = CompileMaterial(g, Registry());
			Require(r.Ok(), "compiles:\n" + FormatDiagnostics(r.diagnostics));
			const GeneratedProgram p = GenerateProgramHlsl(*r.program, Registry());
			Require(p.ok, "generates:\n" + FormatDiagnostics(p.diagnostics));
			return p.source;
		};
		const auto count = [](const std::string& text, const std::string& what) {
			size_t n = 0;
			for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++n;
			return n;
		};
		const std::string parameter = generate(Material(FoldCombine::Parameter, 4, true));
		// The surface slice opens the list once (before its loop), the coverage slice once, the weight export once.
		const std::string surface = parameter.substr(parameter.find("EvaluateSurface("), parameter.find("EvaluateSurfaceLite(") - parameter.find("EvaluateSurface("));
		Require(count(surface, "[loop] for") == 1u && count(surface, "MaterialsListOpen(") == 1u && count(surface, "MaterialsFoldMerge(") >= 2u,
			"one loop, one list open, the merges in the surface slice:\n" + surface);
		Require(surface.find("MaterialsListOpen(") < surface.find("[loop] for"), "the list opens before the loop:\n" + surface);
		Require(parameter.find("materialFold.hlsli") != std::string::npos, "a parameter fold includes the merge");
		const std::string sum = generate(Material(FoldCombine::Sum, 4, false));
		Require(sum.find("materialFold.hlsli") == std::string::npos && count(sum, "[loop] for") >= 1u, "a sum fold loops without the merge:\n" + sum);
		const std::string exact = generate(Material(FoldCombine::Exact, 3, true));
		Require(count(exact, "[loop] for") == 0u, "an exact fold is unrolled");
		std::printf("  generated: one loop per fold, one list open per coordinate (W104)\n");
	}

} // namespace

int main() {
	try {
		TestCombines();
		TestEndpoints();
		TestIdentity();
		TestGradients();
		TestGenerated();
	} catch (const std::exception& e) {
		std::fprintf(stderr, "FAIL: %s\n", e.what());
		return 1;
	}
	std::printf("PASS: MaterialFoldTests\n");
	return 0;
}
