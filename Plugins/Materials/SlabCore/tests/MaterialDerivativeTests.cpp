// Coordinate derivatives (Materials_Overhaul_Plan.md §4.1 stage 6; docs/material/Materials_Compiler.md §8): every primitive with
// a hand rule against central finite differences at random inputs; the graph evaluator against finite differences of its seeds;
// dependent reads; conditionals with and without branches; three-point evaluation against the explicit secant; custom nodes'
// rules; the compile error for an impure node without a rule in a coordinate subgraph; the plan's data. CPU only.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialDerivatives.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialNodeDefs.h"
#include "SlabCore/MaterialProgram.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReference.h"
#include "SlabCore/SlabTables.h"

using namespace slab;
using namespace slab::mg;
using mg::NodeId;
using mg::Value;

namespace {

	void Require(bool condition, const std::string &message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}

	using B = MaterialGraphBuilder;

	ProviderRegistry &Host() {
		static ProviderRegistry registry = [] {
			ProviderRegistry r;
			RegisterHostProviders(r);
			return r;
		}();
		return registry;
	}

	Value Shifted(const Value &x, const Value &t, double s) {
		Value y = x;
		if (IsFloatValued(x.type)) {
			for (uint32_t k = 0; k < x.Components() && k < t.Components(); ++k) {
				y.f[k] += s * t.f[k];
			}
		}
		return y;
	}

	double Scale(double v) { return std::max(1.0, std::abs(v)); }

	// --- Per primitive ---

	// Random inputs for a definition: float values in [0.2, 0.9] (inside every domain the hand rules have), a valid index, the
	// definition's defaults otherwise.
	std::vector<Value> RandomInputs(const NodeDef &def, std::mt19937 &rng) {
		std::uniform_real_distribution<double> u(0.2, 0.9);
		std::vector<Value> in;
		uint32_t components = 4;
		for (const NodeDefInput &i : def.inputs) {
			if (i.name == "in" && IsFloatValued(i.type)) {
				components = FloatComponents(i.type);
			}
		}
		for (const NodeDefInput &i : def.inputs) {
			Value v = i.defaultValue;
			if (v.type == BaseType::Invalid) {
				v = Value::Of(i.type);
			}
			if (IsFloatValued(i.type)) {
				for (uint32_t k = 0; k < v.Components(); ++k) {
					v.f[k] = u(rng);
				}
			} else if (i.type == BaseType::Integer && i.name == "index") {
				v.i = static_cast<int32_t>(rng() % std::max(1u, components));
			} else if (i.type == BaseType::String && !i.enumValues.empty()) {
				v = Value::String(i.enumValues[rng() % i.enumValues.size()]);
			} else if (i.type == BaseType::String && (i.name == "fromspace" || i.name == "tospace")) {
				static const char *spaces[] = {"model", "object", "world"};
				v = Value::String(spaces[rng() % 3]);
			}
			in.push_back(v);
		}
		return in;
	}

	std::vector<Value> RandomTangents(const std::vector<Value> &inputs, std::mt19937 &rng) {
		std::uniform_real_distribution<double> u(-1.0, 1.0);
		std::vector<Value> t;
		for (const Value &x : inputs) {
			Value v = Value::Of(x.type);
			if (IsFloatValued(x.type)) {
				for (uint32_t k = 0; k < v.Components(); ++k) {
					v.f[k] = u(rng);
				}
			}
			t.push_back(v);
		}
		return t;
	}

	void TestPrimitives() {
		std::mt19937 rng(0x5eed);
		const SampleInputs sample;
		uint32_t analytic = 0, samples = 0, skipped = 0;
		double worst = 0.0;
		std::string worstDef;
		const std::span<const NodeDef> defs = NodeDefs();
		for (NodeDefId id = 0; id < defs.size(); ++id) {
			const NodeDef &def = defs[id];
			if (PrimitiveGradientRule(def) != GradientRule::Analytic || IsBrFoldCombineOp(def.op)) {
				continue; // a fold's gradient is its loop's (EvaluateGradients; the fold tests check it)
			}
			++analytic;
			uint32_t compared = 0;
			for (int trial = 0; trial < 16; ++trial) {
				const std::vector<Value> x = RandomInputs(def, rng);
				const std::vector<Value> t = RandomTangents(x, rng);
				std::string error;
				const auto base = EvaluateValueNode(id, x, &sample, error);
				Require(base.has_value(), def.name + ": does not evaluate: " + error);
				const auto tangent = PrimitiveTangent(id, x, t, &sample, error);
				Require(tangent.has_value(), def.name + ": analytic, but no tangent: " + error);
				Require(tangent->size() == base->size(), def.name + ": tangent outputs");
				// Central differences at h and h/2: where the two disagree the point is at a kink or a jump; skip it.
				const auto central = [&](double h) {
					std::vector<Value> plus, minus;
					for (size_t k = 0; k < x.size(); ++k) {
						plus.push_back(Shifted(x[k], t[k], h));
						minus.push_back(Shifted(x[k], t[k], -h));
					}
					std::string e;
					const auto a = EvaluateValueNode(id, plus, &sample, e);
					const auto b = EvaluateValueNode(id, minus, &sample, e);
					std::vector<Value> d;
					for (size_t o = 0; a && b && o < a->size(); ++o) {
						Value v = (*a)[o];
						for (uint32_t c = 0; c < v.Components(); ++c) {
							v.f[c] = ((*a)[o].f[c] - (*b)[o].f[c]) / (2.0 * h);
						}
						d.push_back(v);
					}
					return d;
				};
				const std::vector<Value> c1 = central(1e-5), c2 = central(5e-6);
				if (c1.size() != base->size() || c2.size() != base->size()) {
					++skipped;
					continue;
				}
				bool smooth = true;
				for (size_t o = 0; o < c1.size() && smooth; ++o) {
					for (uint32_t c = 0; c < c1[o].Components(); ++c) {
						smooth = smooth && std::abs(c1[o].f[c] - c2[o].f[c]) <= 1e-6 * Scale(c1[o].f[c]);
					}
				}
				if (!smooth) {
					++skipped;
					continue;
				}
				for (size_t o = 0; o < c1.size(); ++o) {
					if (!IsFloatValued((*base)[o].type)) {
						continue;
					}
					const Value &a = (*tangent)[o];
					Require(a.Components() == c1[o].Components(), def.name + ": tangent type");
					for (uint32_t c = 0; c < a.Components(); ++c) {
						const double e = std::abs(a.f[c] - c2[o].f[c]) / Scale(c2[o].f[c]);
						if (e > worst) {
							worst = e;
							worstDef = def.name;
						}
						Require(e <= 1e-5, def.name + ": the hand rule differs from central differences: " + std::to_string(a.f[c]) + " vs " +
											   std::to_string(c2[o].f[c]) + " (output " + std::to_string(o) + ", component " + std::to_string(c) + ")");
					}
				}
				++compared;
				++samples;
			}
			Require(compared >= 4, def.name + ": too few smooth samples (" + std::to_string(compared) + " of 16)");
		}
		Require(analytic >= 200, "fewer analytic definitions than expected: " + std::to_string(analytic));
		std::printf("  primitives: %u definitions with a hand rule, %u samples, %u skipped at kinks, worst relative error %.2e (%s)\n", analytic, samples,
					skipped, worst, worstDef.c_str());

		// Rule classes.
		Require(PrimitiveGradientRule(GetNodeDef(FindNodeDef("ND_add_vector2"))) == GradientRule::Analytic, "add: analytic");
		Require(PrimitiveGradientRule(GetNodeDef(FindNodeDef("ND_floor_float"))) == GradientRule::Zero, "floor: zero");
		Require(PrimitiveGradientRule(GetNodeDef(FindNodeDef("ND_rotate2d_vector2"))) == GradientRule::Finite, "rotate2d: three-point");
		Require(PrimitiveGradientRule(GetNodeDef(FindNodeDef("ND_noise2d_float"))) == GradientRule::Finite, "noise2d: three-point");
		Require(PrimitiveGradientRule(GetNodeDef(FindNodeDef("ND_image_float"))) == GradientRule::None, "image: none");
		Require(PrimitiveGradientRule(GetNodeDef(FindNodeDef("ND_texcoord_vector2"))) == GradientRule::Seed, "texcoord: seed");
	}

	// --- Graphs ---

	ReferenceInputs Inputs(Value uv) {
		ReferenceInputs in;
		in.sample.values["uv0"] = uv;
		in.texels = [](const TextureQuery &q) -> std::optional<std::array<double, 4>> {
			const double s = std::sin(3.0 * q.uv[0] + 2.0 * q.uv[1]);
			return std::array<double, 4>{0.5 + 0.4 * s, 0.3, 0.2, 1.0};
		};
		return in;
	}

	const std::array<Value, 2> kSeed{Value::Vector2(0.013, -0.004), Value::Vector2(0.002, 0.017)};

	GradientInputs Seeds() {
		GradientInputs g;
		g.seeds["uv0"] = kSeed;
		return g;
	}

	// The consumer's coordinate at a sample.
	const Dual &ConsumerAt(const GradientEvaluation &ev, NodeId node) {
		for (const GradientEvaluation::ConsumerValue &c : ev.consumers) {
			if (c.consumer.node == node) {
				return c.coordinate;
			}
		}
		throw std::runtime_error("no consumer at node " + std::to_string(node));
	}

	// Central differences of the consumer's coordinate along each seed direction (the screen step is the seed).
	std::array<Value, 2> FiniteDifference(const MaterialGraph &g, const LinkResult &link, NodeId consumer, Value uv) {
		std::array<Value, 2> out;
		const double h = 1e-4;
		for (int d = 0; d < 2; ++d) {
			const Value a = ConsumerAt(EvaluateGradients(g, link, Inputs(Shifted(uv, kSeed[d], h)), {}), consumer).value;
			const Value b = ConsumerAt(EvaluateGradients(g, link, Inputs(Shifted(uv, kSeed[d], -h)), {}), consumer).value;
			out[d] = a;
			for (uint32_t c = 0; c < a.Components(); ++c) {
				out[d].f[c] = (a.f[c] - b.f[c]) / (2.0 * h);
			}
		}
		return out;
	}

	void RequireClose(const Value &a, const Value &b, double tolerance, const std::string &what) {
		Require(a.Components() == b.Components(), what + ": types differ");
		for (uint32_t c = 0; c < a.Components(); ++c) {
			Require(std::abs(a.f[c] - b.f[c]) <= tolerance * Scale(b.f[c]),
					what + ": component " + std::to_string(c) + ": " + std::to_string(a.f[c]) + " vs " + std::to_string(b.f[c]));
		}
	}

	void TestChain() {
		// coord = sin(uv * (2, 3)) / (1 + |uv|^2) + normalize(uv) * 0.1, sampled.
		B b("chain");
		const Port uv = b.Geomprop("UV0");
		const NodeId scaled = b.Node("multiply", BaseType::Vector2, {Arg("in1", uv), Arg("in2", Value::Vector2(2.0, 3.0))});
		const NodeId s = b.Node("sin", BaseType::Vector2, {Arg("in", B::Out(scaled))});
		const NodeId len = b.Node("dotproduct", BaseType::Float, {Arg("in1", uv), Arg("in2", uv)});
		const NodeId den = b.Node("add", BaseType::Float, {Arg("in1", B::Out(len)), Arg("in2", 1.0)});
		const NodeId q = b.Node("divide", BaseType::Vector2, {Arg("in1", B::Out(s)), Arg("in2", B::Out(den))});
		const NodeId nrm = b.Node("normalize", BaseType::Vector2, {Arg("in", uv)});
		const NodeId small = b.Node("multiply", BaseType::Vector2, {Arg("in1", B::Out(nrm)), Arg("in2", 0.1)});
		const NodeId coord = b.Node("add", BaseType::Vector2, {Arg("in1", B::Out(q)), Arg("in2", B::Out(small))});
		const NodeId tex = b.Node("image", BaseType::Color3, {Arg("file", Value::Filename("a.png")), Arg("texcoord", B::Out(coord))});
		// An unrelated branch: no dual.
		const NodeId other = b.Node("multiply", BaseType::Color3, {Arg("in1", B::Out(tex)), Arg("in2", 0.5)});
		b.Outputs().surface = B::Out(b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(other))}));
		const MaterialGraph g = b.Build();
		const LinkResult link = Link(g, Host());
		const Value at = Value::Vector2(0.31, 0.67);
		const GradientEvaluation ev = EvaluateGradients(g, link, Inputs(at), Seeds());
		Require(ev.plan.consumers.size() == 1 && ev.plan.consumers[0].kind == GradientConsumerKind::Sample, "one sample consumer");
		Require(ev.plan.seeds == std::vector<std::string>{"uv0"}, "the seed is uv0");
		Require(!ev.plan.dual[tex] && !ev.plan.dual[other], "the sample and what reads it carry no dual");
		Require(ev.plan.dual[coord] && ev.plan.dual[den] && ev.plan.dual[nrm], "the coordinate subgraph carries duals");
		Require(ev.plan.dualNodes == 9 && ev.plan.finiteNodes == 0, "dual nodes: " + std::to_string(ev.plan.dualNodes));
		const Dual &c = ConsumerAt(ev, tex);
		const std::array<Value, 2> fd = FiniteDifference(g, link, tex, at);
		RequireClose(c.gradient[0], fd[0], 1e-6, "chain d/dX");
		RequireClose(c.gradient[1], fd[1], 1e-6, "chain d/dY");
		// A compiled program carries the same plan on its canonical graph.
		CompileOptions o;
		const CompileResult r = CompileMaterial(g, Host(), o);
		Require(r.Ok(), "chain: compile\n" + FormatDiagnostics(r.diagnostics));
		Require(r.program->derivatives.consumers.size() == 1 && r.program->derivatives.dualNodes > 0 && r.program->derivatives.seeds == ev.plan.seeds,
				"the program's derivative plan");
	}

	void TestDependentRead() {
		// coord2 = uv + 0.3 * image(uv).r: the first sample's result carries no gradient, so coord2's gradient is uv's.
		B b("dependent");
		const Port uv = b.Geomprop("UV0");
		const NodeId first = b.Node("image", BaseType::Float, {Arg("file", Value::Filename("offset.png")), Arg("texcoord", uv)});
		const NodeId k = b.Node("multiply", BaseType::Float, {Arg("in1", B::Out(first)), Arg("in2", 0.3)});
		const NodeId coord = b.Node("add", BaseType::Vector2, {Arg("in1", uv), Arg("in2", B::Out(k))});
		const NodeId second = b.Node("image", BaseType::Color3, {Arg("file", Value::Filename("b.png")), Arg("texcoord", B::Out(coord))});
		b.Outputs().surface = B::Out(b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(second))}));
		const MaterialGraph g = b.Build();
		const LinkResult link = Link(g, Host());
		const GradientEvaluation ev = EvaluateGradients(g, link, Inputs(Value::Vector2(0.4, 0.2)), Seeds());
		Require(ev.plan.consumers.size() == 2, "two sample consumers");
		Require(!ev.plan.dual[first] && !ev.plan.dual[k] && ev.plan.dual[coord], "a dependent read cuts the gradient");
		const Dual &c = ConsumerAt(ev, second);
		RequireClose(c.gradient[0], kSeed[0], 1e-15, "dependent read d/dX");
		RequireClose(c.gradient[1], kSeed[1], 1e-15, "dependent read d/dY");
		RequireClose(ConsumerAt(ev, first).gradient[0], kSeed[0], 1e-15, "the first read's coordinate");
	}

	void TestConditional() {
		// ifgreater(uv.x, 0.5, uv * 2, uv * 3): the selected side's gradient; the condition carries none.
		for (const bool branch : {false, true}) {
			B b("conditional");
			const Port uv = b.Geomprop("UV0");
			const NodeId x = b.Node("extract", BaseType::Float, {Arg("in", uv), Arg("index", Value::Integer(0))});
			const NodeId two = b.Node("multiply", BaseType::Vector2, {Arg("in1", uv), Arg("in2", 2.0)});
			const NodeId three = b.Node("multiply", BaseType::Vector2, {Arg("in1", uv), Arg("in2", 3.0)});
			const NodeId sel = b.Node("ifgreater", BaseType::Vector2,
									  {Arg("value1", B::Out(x)), Arg("value2", 0.5), Arg("in1", B::Out(two)), Arg("in2", B::Out(three))});
			if (branch) {
				b.SetBranch(sel, true);
			}
			const NodeId tex = b.Node("image", BaseType::Color3, {Arg("file", Value::Filename("a.png")), Arg("texcoord", B::Out(sel))});
			b.Outputs().surface = B::Out(b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(tex))}));
			const MaterialGraph g = b.Build();
			const LinkResult link = Link(g, Host());
			for (const double ux : {0.7, 0.3}) {
				const GradientEvaluation ev = EvaluateGradients(g, link, Inputs(Value::Vector2(ux, 0.4)), Seeds());
				Require(!ev.plan.dual[x], "the condition carries no dual");
				const double k = ux > 0.5 ? 2.0 : 3.0;
				const Dual &c = ConsumerAt(ev, tex);
				for (int d = 0; d < 2; ++d) {
					RequireClose(c.gradient[d], Value::Vector2(k * kSeed[d].f[0], k * kSeed[d].f[1]), 1e-14,
								 std::string("conditional ") + (branch ? "branch " : "") + std::to_string(ux));
				}
			}
		}
	}

	void TestThreePoint() {
		// rotate2d and noise2d have no hand rule: f(x + dx) - f(x) per direction, which is the explicit secant.
		B b("threepoint");
		const Port uv = b.Geomprop("UV0");
		const NodeId rot = b.Node("rotate2d", BaseType::Vector2, {Arg("in", uv), Arg("amount", 30.0)});
		const NodeId n = b.Node("noise2d", BaseType::Float, {Arg("texcoord", B::Out(rot)), Arg("amplitude", 0.2)});
		const NodeId coord = b.Node("add", BaseType::Vector2, {Arg("in1", B::Out(rot)), Arg("in2", B::Out(n))});
		const NodeId tex = b.Node("image", BaseType::Color3, {Arg("file", Value::Filename("a.png")), Arg("texcoord", B::Out(coord))});
		b.Outputs().surface = B::Out(b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(tex))}));
		const MaterialGraph g = b.Build();
		const LinkResult link = Link(g, Host());
		const Value at = Value::Vector2(0.37, 0.58);
		const GradientEvaluation ev = EvaluateGradients(g, link, Inputs(at), Seeds());
		Require(ev.plan.rules[rot] == GradientRule::Finite && ev.plan.rules[n] == GradientRule::Finite && ev.plan.finiteNodes == 2, "three-point nodes");
		// rotate2d is linear in uv: its three-point gradient is exact.
		Require(ev.plan.dual[rot], "rotate2d carries a dual");
		for (int d = 0; d < 2; ++d) {
			const Value a = EvaluateGradients(g, link, Inputs(Shifted(at, kSeed[d], 1.0)), {}).nodes[rot][0].value;
			Value secant = a;
			for (uint32_t c = 0; c < 2; ++c) {
				secant.f[c] = a.f[c] - ev.nodes[rot][0].value.f[c];
			}
			RequireClose(ev.nodes[rot][0].gradient[d], secant, 1e-12, "rotate2d secant");
		}
		// noise2d over rotate2d: the chained three-point gradient is noise(rot + drot) - noise(rot), with drot rotate2d's.
		for (int d = 0; d < 2; ++d) {
			std::string error;
			const Value rotAt = ev.nodes[rot][0].value;
			const Value shifted = Shifted(rotAt, ev.nodes[rot][0].gradient[d], 1.0);
			const std::span<const Input> ins = g.InputsOf(g.body, n);
			std::vector<Value> args;
			for (size_t k = 0; k < ins.size(); ++k) {
				args.push_back(ins[k].source == InputSource::Literal ? g.literals[ins[k].literal] : shifted);
			}
			const auto value = EvaluateValueNode(g.body.nodes[n].def, args, nullptr, error);
			Require(value.has_value(), "noise2d evaluates: " + error);
			RequireClose(ev.nodes[n][0].gradient[d], Value::Float((*value)[0].f[0] - ev.nodes[n][0].value.f[0]), 1e-12, "noise2d secant");
		}
		// And the whole is a first-order difference: within O(|dx|^2) of the central difference.
		const std::array<Value, 2> fd = FiniteDifference(g, link, tex, at);
		RequireClose(ConsumerAt(ev, tex).gradient[0], fd[0], 0.05, "three-point vs central d/dX");
	}

	void TestSplitAndHeight() {
		B b("split");
		const Port uv = b.Geomprop("UV0");
		const NodeId scaled = b.Node("multiply", BaseType::Vector2, {Arg("in1", uv), Arg("in2", 4.0)});
		const NodeId split = b.Node("splitlr", BaseType::Color3,
									{Arg("valuel", Value::Color3(1, 0, 0)), Arg("valuer", Value::Color3(0, 0, 1)), Arg("center", 0.5), Arg("texcoord", B::Out(scaled))});
		const NodeId h = b.Node("image", BaseType::Float, {Arg("file", Value::Filename("h.png"))});
		const NodeId normal = b.Node("heighttonormal", BaseType::Vector3, {Arg("in", B::Out(h))});
		b.Outputs().surface = B::Out(b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(split)), Arg("normal", B::Out(normal))}));
		const MaterialGraph g = b.Build();
		const DerivativePlan plan = AnalyzeDerivatives(g);
		uint32_t splits = 0, samples = 0, heights = 0;
		for (const GradientConsumer &c : plan.consumers) {
			splits += c.kind == GradientConsumerKind::Split;
			samples += c.kind == GradientConsumerKind::Sample;
			heights += c.kind == GradientConsumerKind::HeightToNormal;
		}
		Require(splits == 1 && heights == 1 && samples == 1 && plan.threePointSubgraphs == 1, "split, height and the height texture's sample consumers");
		Require(plan.dual[scaled] && !plan.dual[h], "heighttonormal's input is three-point evaluated, not a dual");
		const LinkResult link = Link(g, Host());
		const GradientEvaluation ev = EvaluateGradients(g, link, Inputs(Value::Vector2(0.2, 0.9)), Seeds());
		RequireClose(ConsumerAt(ev, split).gradient[1], Value::Vector2(4.0 * kSeed[1].f[0], 4.0 * kSeed[1].f[1]), 1e-14, "splitlr's coordinate");
	}

	CustomNodeDef Warp(bool pure, DerivativeRule rule) {
		CustomNodeDef warp;
		warp.name = "ND_fixture_warp";
		warp.node = "fixture_warp";
		warp.inputs = {{"uv", {BaseType::Vector2, Space::None}, Value::Vector2(0.0, 0.0), false}};
		warp.outputs = {{"out", {BaseType::Vector2, Space::None}, {}}};
		warp.hlslFile = "fixture_warp.hlsli";
		warp.hlslFunction = "fixture_warp";
		warp.pure = pure;
		warp.derivative = rule;
		warp.derivativeInput = rule == DerivativeRule::Passthrough ? "uv" : "";
		return warp;
	}

	MaterialGraph WarpGraph(bool pure, DerivativeRule rule, NodeId *warpNode, NodeId *texNode) {
		B b("warp");
		const uint32_t def = b.AddCustomDef(Warp(pure, rule));
		const Port uv = b.Geomprop("UV0");
		const NodeId warped = b.Custom(def, {Arg("uv", uv)}, "warp");
		const NodeId tex = b.Node("image", BaseType::Color3, {Arg("file", Value::Filename("a.png")), Arg("texcoord", B::Out(warped))});
		b.Outputs().surface = B::Out(b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(tex))}));
		*warpNode = warped;
		*texNode = tex;
		return b.Build();
	}

	void TestCustom() {
		// warp(uv) = uv^2 (the CPU twin).
		const auto twin = [](std::span<const Value> in) {
			return std::vector<Value>{Value::Vector2(in[0].f[0] * in[0].f[0], in[0].f[1] * in[0].f[1])};
		};
		const Value at = Value::Vector2(0.3, 0.6);
		NodeId warp = kInvalid, tex = kInvalid;
		{
			// Impure without a rule in a coordinate subgraph: a compile error (validation and the plan agree).
			const MaterialGraph g = WarpGraph(false, DerivativeRule::Unstated, &warp, &tex);
			const DerivativePlan plan = AnalyzeDerivatives(g);
			Require(plan.diagnostics.size() == 1 && plan.diagnostics[0].code == DiagnosticCode::ImpureCoordinate &&
						plan.diagnostics[0].severity == Severity::Error && plan.diagnostics[0].nodeName == "warp",
					"the plan's impure-coordinate error");
			const CompileResult r = CompileMaterial(g, Host(), {});
			Require(!r.Ok() && std::any_of(r.diagnostics.begin(), r.diagnostics.end(),
										   [](const Diagnostic &d) { return d.code == DiagnosticCode::ImpureCoordinate && d.severity == Severity::Error; }),
					"an impure ruleless node in a coordinate subgraph compiles:\n" + FormatDiagnostics(r.diagnostics));
		}
		{
			// Impure with rule none: compiles; the sample sees no gradient.
			const MaterialGraph g = WarpGraph(false, DerivativeRule::None, &warp, &tex);
			const DerivativePlan plan = AnalyzeDerivatives(g);
			Require(plan.diagnostics.empty() && !plan.dual[warp] && plan.rules[warp] == GradientRule::None, "rule none");
			ReferenceInputs in = Inputs(at);
			in.customOutputs["warp"] = twin(std::vector<Value>{at});
			const GradientEvaluation ev = EvaluateGradients(g, Link(g, Host()), in, Seeds());
			RequireClose(ConsumerAt(ev, tex).gradient[0], Value::Vector2(0, 0), 0.0, "rule none: zero");
		}
		{
			// Impure passthrough: the input's gradient, and the input is a consumer.
			const MaterialGraph g = WarpGraph(false, DerivativeRule::Passthrough, &warp, &tex);
			const DerivativePlan plan = AnalyzeDerivatives(g);
			Require(plan.diagnostics.empty() && plan.dual[warp] && plan.consumers.size() == 2, "rule passthrough");
			ReferenceInputs in = Inputs(at);
			in.customOutputs["warp"] = twin(std::vector<Value>{at});
			const GradientEvaluation ev = EvaluateGradients(g, Link(g, Host()), in, Seeds());
			RequireClose(ConsumerAt(ev, tex).gradient[1], kSeed[1], 1e-15, "rule passthrough");
		}
		{
			// Pure, rule unstated: three-point over the twin.
			const MaterialGraph g = WarpGraph(true, DerivativeRule::Unstated, &warp, &tex);
			const DerivativePlan plan = AnalyzeDerivatives(g);
			Require(plan.diagnostics.empty() && plan.rules[warp] == GradientRule::Finite && plan.finiteNodes == 1, "pure: three-point");
			ReferenceInputs in = Inputs(at);
			in.customOutputs["warp"] = twin(std::vector<Value>{at});
			GradientInputs gi = Seeds();
			gi.customFunctions["warp"] = twin;
			const GradientEvaluation ev = EvaluateGradients(g, Link(g, Host()), in, gi);
			for (int d = 0; d < 2; ++d) {
				const Value s = Shifted(at, kSeed[d], 1.0);
				const Value expect = Value::Vector2(s.f[0] * s.f[0] - at.f[0] * at.f[0], s.f[1] * s.f[1] - at.f[1] * at.f[1]);
				RequireClose(ConsumerAt(ev, tex).gradient[d], expect, 1e-14, "pure custom: the secant");
			}
		}
		{
			// Provided: the twin's gradient (2 uv duv).
			const MaterialGraph g = WarpGraph(false, DerivativeRule::Provided, &warp, &tex);
			const DerivativePlan plan = AnalyzeDerivatives(g);
			Require(plan.diagnostics.empty() && plan.dual[warp], "rule provided");
			ReferenceInputs in = Inputs(at);
			in.customOutputs["warp"] = twin(std::vector<Value>{at});
			GradientInputs gi = Seeds();
			gi.customGradients["warp"] = [](std::span<const Dual> x) {
				std::array<Value, 2> g;
				for (int d = 0; d < 2; ++d) {
					g[d] = Value::Vector2(2.0 * x[0].value.f[0] * x[0].gradient[d].f[0], 2.0 * x[0].value.f[1] * x[0].gradient[d].f[1]);
				}
				return std::vector<std::array<Value, 2>>{g};
			};
			const GradientEvaluation ev = EvaluateGradients(g, Link(g, Host()), in, gi);
			RequireClose(ConsumerAt(ev, tex).gradient[0], Value::Vector2(2 * at.f[0] * kSeed[0].f[0], 2 * at.f[1] * kSeed[0].f[1]), 1e-14, "rule provided");
		}
	}

	struct TestCase {
		const char *name;
		void (*fn)();
	};

} // namespace

int main() {
	const TestCase tests[] = {
		{"primitives", TestPrimitives}, {"chain", TestChain},		{"dependent read", TestDependentRead}, {"conditional", TestConditional},
		{"three-point", TestThreePoint}, {"split and height", TestSplitAndHeight}, {"custom", TestCustom},
	};
	int failed = 0;
	for (const TestCase &t : tests) {
		try {
			t.fn();
			std::printf("[pass] %s\n", t.name);
		} catch (const std::exception &e) {
			++failed;
			std::printf("[FAIL] %s: %s\n", t.name, e.what());
		}
	}
	std::printf("%d failed\n", failed);
	return failed == 0 ? 0 : 1;
}
