// Coordinate derivatives: the plan and the CPU evaluator (MaterialDerivatives.h; Materials_Language_Reference.md §3).

#include "SlabCore/MaterialDerivatives.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <set>
#include <stdexcept>

namespace slab::mg {

	const char *GradientRuleName(GradientRule rule) {
		switch (rule) {
		case GradientRule::Zero: return "zero";
		case GradientRule::Analytic: return "analytic";
		case GradientRule::Finite: return "finite";
		case GradientRule::Seed: return "seed";
		case GradientRule::None: return "none";
		case GradientRule::Passthrough: return "passthrough";
		case GradientRule::Provided: return "provided";
		}
		return "?";
	}

	const char *GradientConsumerName(GradientConsumerKind kind) {
		switch (kind) {
		case GradientConsumerKind::Sample: return "sample";
		case GradientConsumerKind::Split: return "split";
		case GradientConsumerKind::Custom: return "custom";
		case GradientConsumerKind::HeightToNormal: return "heighttonormal";
		case GradientConsumerKind::Glint: return "glint";
		}
		return "?";
	}

	namespace {

		bool AnyFloatOutput(const NodeDef &def) {
			return std::any_of(def.outputs.begin(), def.outputs.end(), [](const NodeDefOutput &o) { return IsFloatValued(o.type); });
		}

		// Ops with a hand rule in PrimitiveTangent.
		bool HasHandRule(Op op) {
			switch (op) {
			case Op::Constant:
			case Op::Dot:
			case Op::Absval:
			case Op::Fract:
			case Op::Sin:
			case Op::Cos:
			case Op::Tan:
			case Op::Asin:
			case Op::Acos:
			case Op::Exp:
			case Op::Ln:
			case Op::Sqrt:
			case Op::Atan2:
			case Op::Add:
			case Op::Subtract:
			case Op::Multiply:
			case Op::Divide:
			case Op::Modulo:
			case Op::Power:
			case Op::Min:
			case Op::Max:
			case Op::Invert:
			case Op::Clamp:
			case Op::Smoothstep:
			case Op::Remap:
			case Op::Mix:
			case Op::Dotproduct:
			case Op::Crossproduct:
			case Op::Magnitude:
			case Op::Normalize:
			case Op::Combine2:
			case Op::Combine3:
			case Op::Combine4:
			case Op::Extract:
			case Op::Convert:
			case Op::Ifgreater:
			case Op::Ifgreatereq:
			case Op::Ifequal:
			case Op::Transpose:
			case Op::Transformmatrix:
			case Op::Transformpoint:
			case Op::Transformvector:
			case Op::Plus:
			case Op::Minus:
			case Op::Difference:
			case Op::Screen:
			case Op::Over:
			case Op::In:
			case Op::Out:
			case Op::Mask:
			case Op::Matte:
			case Op::Inside:
			case Op::Outside:
				return true;
			default:
				return false;
			}
		}

		// Piecewise-constant primitives (§3.3): zero. Cell noise is constant on each unit cell (MaterialX hashes the floored
		// coordinate), so a stochastic tap's offset leaves its coordinate's gradient as it is.
		bool IsPiecewiseConstant(Op op) {
			switch (op) {
			case Op::Ceil:
			case Op::Floor:
			case Op::Round:
			case Op::Cellnoise2d:
			case Op::Cellnoise3d:
			case Op::Sign:
			case Op::And:
			case Op::Or:
			case Op::Not:
				return true;
			default:
				return false;
			}
		}

	} // namespace

	GradientRule PrimitiveGradientRule(const NodeDef &def) {
		switch (def.cls) {
		case NodeDefClass::Texture: return GradientRule::None;
		case NodeDefClass::Provider: return AnyFloatOutput(def) ? GradientRule::Seed : GradientRule::Zero;
		case NodeDefClass::Brlib:
			if ((def.op == Op::BrFoldSum || def.op == Op::BrFoldArgmax) && AnyFloatOutput(def)) {
				return GradientRule::Analytic; // a sum of its elements' gradients, or the selected element's (OP9.3)
			}
			return def.op == Op::BrExternal && AnyFloatOutput(def) ? GradientRule::Seed : GradientRule::Zero;
		case NodeDefClass::Primitive: break;
		}
		if (!AnyFloatOutput(def) || IsPiecewiseConstant(def.op)) {
			return GradientRule::Zero;
		}
		// Every other pure primitive without a hand rule (the imported functions of §3.3, transformnormal (it normalises), the
		// matrix inverse and determinant, the pbrlib helpers) is three-point.
		return HasHandRule(def.op) ? GradientRule::Analytic : GradientRule::Finite;
	}

	// --- The plan ---------------------------------------------------------------------------------------------------------------

	namespace {

		GradientRule CustomRule(const CustomNodeDef &def) {
			switch (def.derivative) {
			case DerivativeRule::None: return GradientRule::None;
			case DerivativeRule::Passthrough: return GradientRule::Passthrough;
			case DerivativeRule::Provided: return GradientRule::Provided;
			case DerivativeRule::Finite:
			case DerivativeRule::Unstated: return GradientRule::Finite; // §3.7: the default for pure nodes; an error on an impure one
			}
			return GradientRule::None;
		}

		GradientRule NodeRule(const MaterialGraph &graph, const Node &n) {
			switch (n.cls) {
			case NodeClass::Value:
				return n.def < NodeDefs().size() ? PrimitiveGradientRule(GetNodeDef(n.def)) : GradientRule::Zero;
			case NodeClass::External:
				return n.external < graph.externals.size() && IsFloatValued(graph.externals[n.external].type.base) ? GradientRule::Seed : GradientRule::Zero;
			case NodeClass::Custom:
				return n.def < graph.customDefs.size() ? CustomRule(graph.customDefs[n.def]) : GradientRule::None;
			default:
				return GradientRule::Zero;
			}
		}

		BaseType InputTypeOf(const MaterialGraph &graph, const Node &n, uint32_t k) {
			switch (n.cls) {
			case NodeClass::Value:
			case NodeClass::External:
				if (n.def < NodeDefs().size() && k < GetNodeDef(n.def).inputs.size()) {
					return GetNodeDef(n.def).inputs[k].type;
				}
				break;
			case NodeClass::Custom:
				if (n.def < graph.customDefs.size() && k < graph.customDefs[n.def].inputs.size()) {
					return graph.customDefs[n.def].inputs[k].type.base;
				}
				break;
			default:
				break;
			}
			return BaseType::Invalid;
		}

		// Whether a node of rule `rule` passes input k's gradient to its outputs.
		bool PassesGradient(const MaterialGraph &graph, const Node &n, GradientRule rule, uint32_t k, std::string_view name) {
			const bool floatInput = IsFloatValued(InputTypeOf(graph, n, k));
			switch (rule) {
			case GradientRule::Analytic:
				if (n.cls == NodeClass::Value) {
					const Op op = GetNodeDef(n.def).op;
					if ((op == Op::Ifgreater || op == Op::Ifgreatereq || op == Op::Ifequal) && (name == "value1" || name == "value2")) {
						return false; // the condition carries none (§3.5)
					}
					if (IsBrFoldCombineOp(op)) {
						return name == "value" || name == "default"; // a fold's key and index select, they carry none
					}
				}
				return floatInput;
			case GradientRule::Finite:
			case GradientRule::Provided: return floatInput;
			case GradientRule::Passthrough: return n.cls == NodeClass::Custom && name == graph.customDefs[n.def].derivativeInput;
			case GradientRule::Seed: return n.cls == NodeClass::External && name == "default"; // an unbound declaration takes its default's
			default: return false;
			}
		}

		// A gradient consumer at input k (§3.1), if any.
		std::optional<GradientConsumerKind> ConsumerAt(const MaterialGraph &graph, const Node &n, uint32_t k, std::string_view name) {
			if (n.cls == NodeClass::Value && n.def < NodeDefs().size()) {
				const NodeDef &def = GetNodeDef(n.def);
				if (def.cls == NodeDefClass::Texture) {
					if (def.op == Op::Heighttonormal) {
						return name == "in" ? std::optional(GradientConsumerKind::HeightToNormal) : std::nullopt;
					}
					if (def.op == Op::BrImageCube) {
						return name == "direction" ? std::optional(GradientConsumerKind::Sample) : std::nullopt; // W103
					}
					return name == "texcoord" ? std::optional(GradientConsumerKind::Sample) : std::nullopt;
				}
				if ((def.op == Op::Splitlr || def.op == Op::Splittb) && name == "texcoord") {
					return GradientConsumerKind::Split;
				}
				return std::nullopt;
			}
			if (n.cls == NodeClass::Closure) {
				const KindSchema &schema = GetKindSchema(n.def);
				return k < schema.inputs.size() && schema.inputs[k].role == KindInputRole::GlintTexcoord ? std::optional(GradientConsumerKind::Glint)
																										 : std::nullopt;
			}
			if (n.cls == NodeClass::Custom && n.def < graph.customDefs.size()) {
				const CustomNodeDef &c = graph.customDefs[n.def];
				if ((c.derivative == DerivativeRule::Passthrough && name == c.derivativeInput) ||
					(c.derivative == DerivativeRule::Provided && k < c.inputs.size() && IsFloatValued(c.inputs[k].type.base))) {
					return GradientConsumerKind::Custom;
				}
			}
			return std::nullopt;
		}

		bool CarriesGradient(GradientRule rule) {
			return rule == GradientRule::Analytic || rule == GradientRule::Finite || rule == GradientRule::Seed || rule == GradientRule::Passthrough ||
				   rule == GradientRule::Provided;
		}

	} // namespace

	DerivativePlan AnalyzeDerivatives(const MaterialGraph &graph, const LinkResult *link) {
		(void)link;
		DerivativePlan plan;
		const GraphBody &body = graph.body;
		const size_t count = body.nodes.size();
		plan.rules.resize(count);
		plan.dual.assign(count, false);
		for (NodeId id = 0; id < count; ++id) {
			plan.rules[id] = NodeRule(graph, body.nodes[id]);
		}
		std::set<std::string> seeds;
		for (size_t i = count; i-- > 0;) {
			const NodeId id = static_cast<NodeId>(i);
			const Node &n = body.nodes[id];
			const std::vector<std::string> names = InputNamesOf(graph, body, id);
			const std::span<const Input> inputs = graph.InputsOf(body, id);
			for (uint32_t k = 0; k < inputs.size(); ++k) {
				const std::string_view name = k < names.size() ? std::string_view(names[k]) : std::string_view();
				std::optional<GradientConsumerKind> consumer = ConsumerAt(graph, n, k, name);
				// An unconnected glint_texcoord is no coordinate: the host lays the lattice itself.
				if (consumer == GradientConsumerKind::Glint && inputs[k].source != InputSource::Connection) {
					consumer.reset();
				}
				if (consumer) {
					plan.consumers.push_back({*consumer, id, k});
					if (*consumer == GradientConsumerKind::HeightToNormal) {
						++plan.threePointSubgraphs;
					}
				}
				const bool demand = (consumer && *consumer != GradientConsumerKind::HeightToNormal) ||
									(plan.dual[id] && PassesGradient(graph, n, plan.rules[id], k, name));
				const Input &in = inputs[k];
				if (demand && in.source == InputSource::Connection && in.port.node < id && CarriesGradient(plan.rules[in.port.node])) {
					plan.dual[in.port.node] = true;
				}
			}
		}
		std::reverse(plan.consumers.begin(), plan.consumers.end());
		// Forward: a node's gradient can be nonzero only if a seed reaches it through gradient-passing inputs. A node in a
		// consumer's cone that no seed reaches (it reads only a sample's result and literals) carries no dual.
		std::vector<bool> live(count, false);
		for (NodeId id = 0; id < count; ++id) {
			const GradientRule rule = plan.rules[id];
			if (rule == GradientRule::Seed) {
				live[id] = true;
				continue;
			}
			if (!CarriesGradient(rule)) {
				continue;
			}
			const Node &n = body.nodes[id];
			const std::vector<std::string> names = InputNamesOf(graph, body, id);
			const std::span<const Input> inputs = graph.InputsOf(body, id);
			for (uint32_t k = 0; k < inputs.size() && !live[id]; ++k) {
				const std::string_view name = k < names.size() ? std::string_view(names[k]) : std::string_view();
				const Input &in = inputs[k];
				live[id] = in.source == InputSource::Connection && in.port.node < id && live[in.port.node] && PassesGradient(graph, n, rule, k, name);
			}
		}
		for (NodeId id = 0; id < count; ++id) {
			plan.dual[id] = plan.dual[id] && live[id];
			if (!plan.dual[id]) {
				continue;
			}
			++plan.dualNodes;
			const Node &n = body.nodes[id];
			if (plan.rules[id] == GradientRule::Finite) {
				++plan.finiteNodes;
			}
			if (n.cls == NodeClass::External && n.external < graph.externals.size()) {
				seeds.insert(graph.externals[n.external].name);
			}
			if (n.cls == NodeClass::Custom && n.def < graph.customDefs.size()) {
				const CustomNodeDef &c = graph.customDefs[n.def];
				if (!c.pure && plan.rules[id] == GradientRule::Finite) {
					Diagnostic d;
					d.code = DiagnosticCode::ImpureCoordinate;
					d.node = id;
					d.nodeName = n.name;
					d.message = c.name + " is impure and its gradient is read, without a derivative rule (none, passthrough or provided)";
					plan.diagnostics.push_back(std::move(d));
				}
			}
		}
		plan.seeds.assign(seeds.begin(), seeds.end());
		return plan;
	}

	// --- Rules ------------------------------------------------------------------------------------------------------------------

	namespace {

		double Scalar(const Value &v) {
			if (v.type == BaseType::Integer) {
				return v.i;
			}
			if (v.type == BaseType::Boolean) {
				return v.b ? 1.0 : 0.0;
			}
			return v.f[0];
		}
		// Component k, a scalar broadcast (as the reference reads operands).
		double C(const Value &a, uint32_t k) {
			const uint32_t n = a.Components();
			if (n == 0) {
				return Scalar(a);
			}
			return n == 1 ? a.f[0] : a.f[k];
		}
		// A tangent's component k: 0 for a non-float value.
		double T(const Value &a, uint32_t k) {
			const uint32_t n = a.Components();
			if (n == 0) {
				return 0.0;
			}
			return n == 1 ? a.f[0] : a.f[k];
		}
		template <typename F>
		Value Map(BaseType type, F f) {
			Value out = Value::Of(type);
			for (uint32_t k = 0; k < FloatComponents(type); ++k) {
				out.f[k] = f(k);
			}
			return out;
		}
		uint32_t MatrixSize(BaseType t) { return t == BaseType::Matrix44 ? 4u : 3u; }
		Value MatMul(const Value &a, const Value &b) {
			const uint32_t n = MatrixSize(a.type);
			Value out = Value::Of(a.type);
			for (uint32_t r = 0; r < n; ++r) {
				for (uint32_t c = 0; c < n; ++c) {
					double s = 0.0;
					for (uint32_t k = 0; k < n; ++k) {
						s += a.f[r * n + k] * b.f[k * n + c];
					}
					out.f[r * n + c] = s;
				}
			}
			return out;
		}
		Value MatAdd(const Value &a, const Value &b, double sb) {
			Value out = a;
			for (uint32_t k = 0; k < a.Components(); ++k) {
				out.f[k] = a.f[k] + sb * b.f[k];
			}
			return out;
		}
		Value Inverse(const Value &m) {
			std::string error;
			const NodeDefId def = FindNodeDef(std::string("ND_invertmatrix_") + TypeName(m.type));
			const Value in[] = {m};
			const auto r = EvaluateValueNode(def, in, nullptr, error);
			if (!r) {
				throw std::runtime_error("invertmatrix: " + error);
			}
			return (*r)[0];
		}

		struct Named {
			const NodeDef &def;
			std::span<const Value> values;
			std::span<const Value> tangents;
			uint32_t Index(std::string_view name) const {
				const uint32_t k = def.InputIndex(name);
				if (k == kInvalid || k >= values.size()) {
					throw std::invalid_argument(def.name + ": no input " + std::string(name));
				}
				return k;
			}
			const Value &V(std::string_view name) const { return values[Index(name)]; }
			const Value &D(std::string_view name) const { return tangents[Index(name)]; }
		};

		std::optional<std::vector<Value>> Tangent(const NodeDef &def, const Named &in, const SampleInputs *sample, std::string &error) {
			const BaseType type = def.outputs.empty() ? BaseType::Invalid : def.outputs[0].type;
			std::vector<Value> out;
			for (const NodeDefOutput &o : def.outputs) {
				out.push_back(Value::Of(o.type));
			}
			if (out.empty() || !IsFloatValued(type)) {
				return out;
			}
			Value &r = out[0];
			const auto unary = [&](auto f) {
				const Value &x = in.V("in"), &dx = in.D("in");
				r = Map(type, [&](uint32_t k) { return f(C(x, k)) * T(dx, k); });
			};
			const auto fb = [&] { return std::tuple<const Value &, const Value &, const Value &, const Value &>(in.V("fg"), in.V("bg"), in.D("fg"), in.D("bg")); };
			switch (def.op) {
			case Op::Constant: r = Map(type, [&](uint32_t k) { return T(in.D("value"), k); }); break;
			case Op::Dot: r = Map(type, [&](uint32_t k) { return T(in.D("in"), k); }); break;
			case Op::Absval: unary([](double x) { return x > 0.0 ? 1.0 : (x < 0.0 ? -1.0 : 0.0); }); break;
			case Op::Fract: unary([](double) { return 1.0; }); break;
			case Op::Sin: unary([](double x) { return std::cos(x); }); break;
			case Op::Cos: unary([](double x) { return -std::sin(x); }); break;
			case Op::Tan:
				unary([](double x) {
					const double c = std::cos(x);
					return c == 0.0 ? 0.0 : 1.0 / (c * c);
				});
				break;
			case Op::Asin: unary([](double x) { return std::abs(x) < 1.0 ? 1.0 / std::sqrt(1.0 - x * x) : 0.0; }); break;
			case Op::Acos: unary([](double x) { return std::abs(x) < 1.0 ? -1.0 / std::sqrt(1.0 - x * x) : 0.0; }); break;
			case Op::Exp: unary([](double x) { return std::exp(x); }); break;
			case Op::Ln: unary([](double x) { return x > static_cast<double>(FLT_MIN) ? 1.0 / x : 0.0; }); break;
			case Op::Sqrt: unary([](double x) { return x > 0.0 ? 0.5 / std::sqrt(x) : 0.0; }); break;
			case Op::Atan2: {
				const Value &y = in.V("iny"), &x = in.V("inx"), &dy = in.D("iny"), &dx = in.D("inx");
				r = Map(type, [&](uint32_t k) {
					const double Y = C(y, k), X = C(x, k), q = X * X + Y * Y;
					return q == 0.0 ? 0.0 : (X * T(dy, k) - Y * T(dx, k)) / q;
				});
				break;
			}
			case Op::Add:
			case Op::Subtract:
			case Op::Multiply:
			case Op::Divide: {
				const Value &a = in.V("in1"), &b = in.V("in2"), &da = in.D("in1"), &db = in.D("in2");
				if (IsMatrix(type) && IsMatrix(b.type) && (def.op == Op::Multiply || def.op == Op::Divide)) {
					if (def.op == Op::Multiply) {
						r = MatAdd(MatMul(da, b), MatMul(a, db), 1.0);
					} else {
						// d(A B^-1) = dA B^-1 - A B^-1 dB B^-1
						const Value bi = Inverse(b);
						r = MatAdd(MatMul(da, bi), MatMul(MatMul(MatMul(a, bi), db), bi), -1.0);
					}
					break;
				}
				r = Map(type, [&](uint32_t k) {
					const double A = C(a, k), B = C(b, k), dA = T(da, k), dB = T(db, k);
					switch (def.op) {
					case Op::Add: return dA + dB;
					case Op::Subtract: return dA - dB;
					case Op::Multiply: return dA * B + A * dB;
					default: return B == 0.0 ? 0.0 : (dA * B - A * dB) / (B * B);
					}
				});
				break;
			}
			case Op::Modulo: {
				const Value &a = in.V("in1"), &b = in.V("in2"), &da = in.D("in1"), &db = in.D("in2");
				r = Map(type, [&](uint32_t k) {
					const double B = C(b, k);
					return B == 0.0 ? 0.0 : T(da, k) - std::floor(C(a, k) / B) * T(db, k);
				});
				break;
			}
			case Op::Power: {
				const Value &a = in.V("in1"), &b = in.V("in2"), &da = in.D("in1"), &db = in.D("in2");
				r = Map(type, [&](uint32_t k) {
					const double X = C(a, k), Y = C(b, k);
					if (X <= 0.0) {
						return 0.0; // the base is clamped (§2.3)
					}
					const double p = std::pow(X, Y);
					return Y * std::pow(X, Y - 1.0) * T(da, k) + p * std::log(X) * T(db, k);
				});
				break;
			}
			case Op::Min:
			case Op::Max: {
				const Value &a = in.V("in1"), &b = in.V("in2"), &da = in.D("in1"), &db = in.D("in2");
				r = Map(type, [&](uint32_t k) {
					const double A = C(a, k), B = C(b, k);
					const bool second = def.op == Op::Min ? B < A : B > A; // in1 on ties, as the value rule
					return second ? T(db, k) : T(da, k);
				});
				break;
			}
			case Op::Invert: r = Map(type, [&](uint32_t k) { return T(in.D("amount"), k) - T(in.D("in"), k); }); break;
			case Op::Clamp: {
				const Value &x = in.V("in"), &lo = in.V("low"), &hi = in.V("high");
				const Value &dx = in.D("in"), &dlo = in.D("low"), &dhi = in.D("high");
				r = Map(type, [&](uint32_t k) {
					// min(max(x, low), high), std's operand choice: the bound's gradient where the bound is selected.
					const double X = C(x, k), L = C(lo, k), H = C(hi, k);
					const double m = X < L ? L : X;
					const double dm = X < L ? T(dlo, k) : T(dx, k);
					return H < m ? T(dhi, k) : dm;
				});
				break;
			}
			case Op::Smoothstep: {
				const Value &x = in.V("in"), &lo = in.V("low"), &hi = in.V("high");
				const Value &dx = in.D("in"), &dlo = in.D("low"), &dhi = in.D("high");
				r = Map(type, [&](uint32_t k) {
					const double X = C(x, k), L = C(lo, k), H = C(hi, k);
					if (X >= H || X <= L) {
						return 0.0;
					}
					const double w = H - L, t = (X - L) / w;
					const double dt = ((T(dx, k) - T(dlo, k)) * w - (X - L) * (T(dhi, k) - T(dlo, k))) / (w * w);
					return 6.0 * t * (1.0 - t) * dt;
				});
				break;
			}
			case Op::Remap: {
				const char *names[] = {"in", "inlow", "inhigh", "outlow", "outhigh"};
				r = Map(type, [&](uint32_t k) {
					const double X = C(in.V(names[0]), k), il = C(in.V(names[1]), k), ih = C(in.V(names[2]), k), ol = C(in.V(names[3]), k),
								 oh = C(in.V(names[4]), k);
					const double dX = T(in.D(names[0]), k), dil = T(in.D(names[1]), k), dih = T(in.D(names[2]), k), dol = T(in.D(names[3]), k),
								 doh = T(in.D(names[4]), k);
					const double num = (X - il) * (oh - ol), den = ih - il;
					const double dnum = (dX - dil) * (oh - ol) + (X - il) * (doh - dol), dden = dih - dil;
					return dol + (den == 0.0 ? 0.0 : (dnum * den - num * dden) / (den * den));
				});
				break;
			}
			case Op::Mix: {
				const auto [f, b, df, db] = fb();
				const Value &m = in.V("mix"), &dm = in.D("mix");
				r = Map(type, [&](uint32_t k) {
					const double M = C(m, k);
					return T(db, k) * (1.0 - M) + T(df, k) * M + (C(f, k) - C(b, k)) * T(dm, k);
				});
				break;
			}
			case Op::Dotproduct: {
				const Value &a = in.V("in1"), &b = in.V("in2"), &da = in.D("in1"), &db = in.D("in2");
				double s = 0.0;
				for (uint32_t k = 0; k < a.Components(); ++k) {
					s += T(da, k) * b.f[k] + a.f[k] * T(db, k);
				}
				r.f[0] = s;
				break;
			}
			case Op::Crossproduct: {
				const Value &a = in.V("in1"), &b = in.V("in2"), &da = in.D("in1"), &db = in.D("in2");
				const auto cross = [](const std::array<double, 3> &u, const std::array<double, 3> &v) {
					return std::array<double, 3>{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
				};
				const std::array<double, 3> A{C(a, 0), C(a, 1), C(a, 2)}, B{C(b, 0), C(b, 1), C(b, 2)};
				const std::array<double, 3> dA{T(da, 0), T(da, 1), T(da, 2)}, dB{T(db, 0), T(db, 1), T(db, 2)};
				const std::array<double, 3> p = cross(dA, B), q = cross(A, dB);
				r = Map(type, [&](uint32_t k) { return p[k] + q[k]; });
				break;
			}
			case Op::Magnitude:
			case Op::Normalize: {
				const Value &a = in.V("in"), &da = in.D("in");
				double s = 0.0, d = 0.0;
				for (uint32_t k = 0; k < a.Components(); ++k) {
					s += a.f[k] * a.f[k];
					d += a.f[k] * T(da, k);
				}
				const double l = std::sqrt(s);
				if (def.op == Op::Magnitude) {
					r.f[0] = l == 0.0 ? 0.0 : d / l;
				} else {
					r = Map(type, [&](uint32_t k) { return l == 0.0 ? 0.0 : (T(da, k) - a.f[k] * d / s) / l; });
				}
				break;
			}
			case Op::Combine2:
			case Op::Combine3:
			case Op::Combine4: {
				uint32_t k = 0;
				for (size_t i = 0; i < in.values.size(); ++i) {
					const uint32_t n = std::max(in.values[i].Components(), 1u);
					for (uint32_t c = 0; c < n && k < FloatComponents(type); ++c) {
						r.f[k++] = T(in.tangents[i], c);
					}
				}
				break;
			}
			case Op::Extract: {
				const Value &a = in.V("in");
				const int32_t index = in.V("index").i;
				if (IsMatrix(a.type)) {
					const uint32_t n = a.type == BaseType::Matrix33 ? 3u : 4u;
					for (uint32_t c = 0; c < n; ++c) {
						r.f[c] = index >= 0 && static_cast<uint32_t>(index) < n ? T(in.D("in"), static_cast<uint32_t>(index) * n + c) : 0.0;
					}
					break;
				}
				r.f[0] = index >= 0 && static_cast<uint32_t>(index) < a.Components() ? T(in.D("in"), static_cast<uint32_t>(index)) : 0.0;
				break;
			}
			case Op::Convert: {
				const Value &a = in.V("in"), &da = in.D("in");
				const uint32_t inN = a.Components();
				if (inN <= 1) {
					r = Map(type, [&](uint32_t) { return inN == 0 ? 0.0 : T(da, 0); });
				} else {
					r = Map(type, [&](uint32_t k) { return k < inN ? T(da, k) : 0.0; }); // padded components are constants
				}
				break;
			}
			case Op::Ifgreater:
			case Op::Ifgreatereq:
			case Op::Ifequal: {
				if (def.InputIndex("in1") == kInvalid) {
					break;
				}
				// The selected side's gradient (§3.5); the condition carries none.
				const Value &a = in.V("value1"), &b = in.V("value2");
				bool c = false;
				if (def.op == Op::Ifequal) {
					c = true;
					for (uint32_t k = 0; k < std::max(a.Components(), 1u); ++k) {
						c = c && C(a, k) == C(b, k);
					}
					if (a.type == BaseType::Boolean) {
						c = a.b == b.b;
					}
				} else {
					c = def.op == Op::Ifgreater ? Scalar(a) > Scalar(b) : Scalar(a) >= Scalar(b);
				}
				const Value &d = c ? in.D("in1") : in.D("in2");
				r = Map(type, [&](uint32_t k) { return T(d, k); });
				break;
			}
			case Op::Transpose: {
				const Value &da = in.D("in");
				const uint32_t n = MatrixSize(type);
				for (uint32_t row = 0; row < n; ++row) {
					for (uint32_t col = 0; col < n; ++col) {
						r.f[col * n + row] = da.f[row * n + col];
					}
				}
				break;
			}
			case Op::Transformmatrix: {
				// v·M with v padded by 1 when one shorter: d = dv·M + v·dM (the padding's tangent is 0).
				const Value &v = in.V("in"), &m = in.V("mat"), &dv = in.D("in"), &dm = in.D("mat");
				const uint32_t n = MatrixSize(m.type), len = v.Components();
				for (uint32_t c = 0; c < n && c < FloatComponents(type); ++c) {
					double s = 0.0;
					for (uint32_t k = 0; k < n; ++k) {
						const double vk = k < len ? v.f[k] : 1.0;
						const double dvk = k < len ? T(dv, k) : 0.0;
						s += dvk * m.f[k * n + c] + vk * (dm.Components() ? dm.f[k * n + c] : 0.0);
					}
					r.f[c] = s;
				}
				break;
			}
			case Op::Transformpoint:
			case Op::Transformvector: {
				// Constant matrices (§3.6): a point's transform is affine, its linear part the vector transform.
				const NodeDef &vec = GetNodeDef(FindNodeDef("ND_transformvector_vector3"));
				std::vector<Value> args(vec.inputs.size());
				for (uint32_t k = 0; k < vec.inputs.size(); ++k) {
					args[k] = vec.inputs[k].name == "in" ? in.D("in") : in.V(vec.inputs[k].name);
				}
				args[vec.InputIndex("in")].type = BaseType::Vector3;
				std::string e;
				const auto v = EvaluateValueNode(FindNodeDef("ND_transformvector_vector3"), args, sample, e);
				if (!v) {
					error = e;
					return std::nullopt;
				}
				r = Map(type, [&](uint32_t k) { return (*v)[0].f[k]; });
				break;
			}
			case Op::Plus:
			case Op::Minus:
			case Op::Difference:
			case Op::Screen: {
				const auto [f, b, df, db] = fb();
				const Value &m = in.V("mix"), &dm = in.D("mix");
				r = Map(type, [&](uint32_t k) {
					const double F = C(f, k), B = C(b, k), M = C(m, k), dF = T(df, k), dB = T(db, k);
					double blend = 0.0, dblend = 0.0;
					switch (def.op) {
					case Op::Plus: blend = B + F, dblend = dB + dF; break;
					case Op::Minus: blend = B - F, dblend = dB - dF; break;
					case Op::Difference: {
						const double s = B - F > 0.0 ? 1.0 : (B - F < 0.0 ? -1.0 : 0.0);
						blend = std::abs(B - F), dblend = s * (dB - dF);
						break;
					}
					default: blend = 1.0 - (1.0 - F) * (1.0 - B), dblend = dF * (1.0 - B) + dB * (1.0 - F); break;
					}
					return T(dm, k) * (blend - B) + M * dblend + (1.0 - M) * dB;
				});
				break;
			}
			case Op::Over:
			case Op::In:
			case Op::Out:
			case Op::Mask:
			case Op::Matte: {
				const auto [f, b, df, db] = fb();
				const double m = Scalar(in.V("mix")), dm = T(in.D("mix"), 0);
				for (uint32_t k = 0; k < 4 && k < FloatComponents(type); ++k) {
					const double F = f.f[k], B = b.f[k], F3 = f.f[3], B3 = b.f[3];
					const double dF = T(df, k), dB = T(db, k), dF3 = T(df, 3), dB3 = T(db, 3);
					double blend = 0.0, dblend = 0.0;
					switch (def.op) {
					case Op::Over: blend = F + B * (1.0 - F3), dblend = dF + dB * (1.0 - F3) - B * dF3; break;
					case Op::In: blend = F * B3, dblend = dF * B3 + F * dB3; break;
					case Op::Out: blend = F * (1.0 - B3), dblend = dF * (1.0 - B3) - F * dB3; break;
					case Op::Mask: blend = B * F3, dblend = dB * F3 + B * dF3; break;
					default:
						if (k < 3) {
							blend = F * F3 + B * (1.0 - F3), dblend = dF * F3 + F * dF3 + dB * (1.0 - F3) - B * dF3;
						} else {
							blend = F3 + B3 * (1.0 - F3), dblend = dF3 + dB3 * (1.0 - F3) - B3 * dF3;
						}
						break;
					}
					r.f[k] = dblend * m + blend * dm + dB * (1.0 - m) - B * dm;
				}
				break;
			}
			case Op::Inside:
			case Op::Outside: {
				const Value &x = in.V("in"), &mk = in.V("mask"), &dx = in.D("in"), &dmk = in.D("mask");
				const bool inside = def.op == Op::Inside;
				r = Map(type, [&](uint32_t k) {
					const double M = C(mk, k);
					return inside ? T(dx, k) * M + C(x, k) * T(dmk, k) : T(dx, k) * (1.0 - M) - C(x, k) * T(dmk, k);
				});
				break;
			}
			default:
				error = def.name + ": no hand rule (three-point)";
				return std::nullopt;
			}
			return out;
		}

		Value ZeroLike(const Value &v) { return Value::Of(v.type); }

		Value Offset(const Value &v, const Value &d) {
			Value out = v;
			for (uint32_t k = 0; k < v.Components(); ++k) {
				out.f[k] += T(d, k);
			}
			return out;
		}
		Value Difference(const Value &a, const Value &b) {
			Value out = Value::Of(a.type);
			for (uint32_t k = 0; k < a.Components(); ++k) {
				out.f[k] = a.f[k] - b.f[k];
			}
			return out;
		}

	} // namespace

	std::optional<std::vector<Value>> PrimitiveTangent(NodeDefId def, std::span<const Value> inputs, std::span<const Value> tangents,
													   const SampleInputs *sample, std::string &error) {
		if (def >= NodeDefs().size()) {
			error = "no node definition";
			return std::nullopt;
		}
		const NodeDef &d = GetNodeDef(def);
		if (inputs.size() != d.inputs.size() || tangents.size() != inputs.size()) {
			error = d.name + ": wrong input count";
			return std::nullopt;
		}
		if (PrimitiveGradientRule(d) == GradientRule::Zero) {
			std::vector<Value> out;
			for (const NodeDefOutput &o : d.outputs) {
				out.push_back(Value::Of(o.type));
			}
			return out;
		}
		try {
			return Tangent(d, Named{d, inputs, tangents}, sample, error);
		} catch (const std::exception &e) {
			error = e.what();
			return std::nullopt;
		}
	}

	std::optional<std::array<std::vector<Value>, 2>> ThreePointGradient(NodeDefId def, std::span<const Value> inputs,
																		 std::span<const std::array<Value, 2>> gradients, const SampleInputs *sample,
																		 std::string &error) {
		const auto base = EvaluateValueNode(def, inputs, sample, error);
		if (!base) {
			return std::nullopt;
		}
		std::array<std::vector<Value>, 2> out;
		for (uint32_t d = 0; d < 2; ++d) {
			std::vector<Value> shifted(inputs.begin(), inputs.end());
			for (size_t k = 0; k < shifted.size() && k < gradients.size(); ++k) {
				if (IsFloatValued(shifted[k].type)) {
					shifted[k] = Offset(shifted[k], gradients[k][d]);
				}
			}
			const auto at = EvaluateValueNode(def, shifted, sample, error);
			if (!at) {
				return std::nullopt;
			}
			for (size_t o = 0; o < at->size(); ++o) {
				out[d].push_back(IsFloatValued((*at)[o].type) ? Difference((*at)[o], (*base)[o]) : Value::Of((*at)[o].type));
			}
		}
		return out;
	}

	// --- The evaluator ----------------------------------------------------------------------------------------------------------

	GradientEvaluation EvaluateGradients(const MaterialGraph &graph, const LinkResult &link, const ReferenceInputs &inputs, const GradientInputs &gradients,
										 const SlabTables *tables) {
		GradientEvaluation ev;
		ev.plan = AnalyzeDerivatives(graph, &link);
		MaterialReference reference(graph, link, inputs, tables);
		const SliceAnalysis slices = AnalyzeSlices(graph);
		const GraphBody &body = graph.body;
		const auto note = [&](NodeId id, std::string message) {
			Diagnostic d;
			d.severity = Severity::Note;
			d.code = DiagnosticCode::ReferenceValue;
			d.node = id;
			d.nodeName = body.nodes[id].name;
			d.message = std::move(message);
			ev.diagnostics.push_back(std::move(d));
		};
		ev.nodes.resize(body.nodes.size());
		// The duals of one node into `store` (ev.nodes, or a fold element's copy), its values from `valueOf`.
		const auto sliceOf = [&](NodeId id) {
			const uint32_t mask = id < slices.nodeSlices.size() ? slices.nodeSlices[id] : 0u;
			return (mask & kSliceSurface) || mask == 0 ? Slice::Surface : (mask & kSliceCoverage) ? Slice::Coverage : Slice::Displacement;
		};
		const std::function<void(NodeId, std::vector<std::vector<Dual>> &, const std::function<Value(Port, Slice)> &)> computeNode =
			[&](NodeId id, std::vector<std::vector<Dual>> &store, const std::function<Value(Port, Slice)> &valueOf) {
			const auto inputDual = [&](const Input &in) -> Dual {
				if (in.source == InputSource::Literal) {
					const Value &v = in.literal < graph.literals.size() ? graph.literals[in.literal] : Value();
					return {v, {ZeroLike(v), ZeroLike(v)}};
				}
				if (in.port.node < store.size() && in.port.output < store[in.port.node].size()) {
					return store[in.port.node][in.port.output];
				}
				return {};
			};
			const Node &n = body.nodes[id];
			const Slice slice = sliceOf(id);
			std::vector<Dual> &outs = store[id];
			outs.clear();
			for (uint32_t o = 0; o < n.outputCount; ++o) {
				Dual d;
				const ValueType t = body.outputTypes[n.firstOutput + o];
				d.value = (t.base == BaseType::Surface || t.base == BaseType::Material) ? Value::EmptySurface() : valueOf({id, o}, slice);
				d.gradient = {ZeroLike(d.value), ZeroLike(d.value)};
				outs.push_back(std::move(d));
			}
			if (!ev.plan.dual[id]) {
				return;
			}
			if (n.cls == NodeClass::Value && IsBrFoldCombineOp(GetNodeDef(n.def).op)) {
				// A fold's gradient (OP9.3): its body's duals per element, at the element's values (MaterialReference::EvaluateInFold),
				// summed (br_fold_sum) or the selected element's (br_fold_argmax), on the default's.
				const NodeDef &def = GetNodeDef(n.def);
				const std::span<const Input> ins = graph.InputsOf(body, id);
				const Input &indexIn = ins[def.InputIndex("index")];
				const Dual fallback = inputDual(ins[def.InputIndex("default")]);
				outs[0].gradient = fallback.gradient;
				if (indexIn.source != InputSource::Connection) {
					return;
				}
				const NodeId index = indexIn.port.node;
				const NodeDef &indexDef = GetNodeDef(body.nodes[index].def);
				const Input &countIn = graph.InputsOf(body, index)[indexDef.InputIndex("count")];
				const Input &maxIn = graph.InputsOf(body, index)[indexDef.InputIndex("max")];
				const int32_t max = maxIn.source == InputSource::Literal ? std::clamp(graph.literals[maxIn.literal].i, 0, kFoldMaxLimit) : 0;
				const int32_t count = std::clamp(inputDual(countIn).value.i, 0, max);
				std::vector<NodeId> region;
				{
					std::vector<bool> reads(id, false);
					reads[index] = true;
					for (NodeId x = index + 1; x < id; ++x) {
						bool r = false;
						for (const Input &in : graph.InputsOf(body, x)) {
							r = r || (in.source == InputSource::Connection && in.port.node < x && reads[in.port.node]);
						}
						const Node &xn = body.nodes[x];
						const std::span<const Input> xi = graph.InputsOf(body, x);
						if (r && xn.cls == NodeClass::Value && IsBrFoldCombineOp(GetNodeDef(xn.def).op) && !xi.empty() && xi[0].source == InputSource::Connection &&
							xi[0].port.node == index) {
							r = false;
						}
						reads[x] = r;
						if (r) {
							region.push_back(x);
						}
					}
				}
				const uint32_t kValue = def.InputIndex("value");
				const uint32_t kKey = def.InputIndex("key");
				double bestKey = 0.0;
				bool has = false;
				for (int32_t i = 0; i < count; ++i) {
					std::vector<std::vector<Dual>> local = store;
					const auto at = [&](Port p, Slice sl) { return reference.EvaluateInFold(p, sl, index, i); };
					local[index] = {Dual{Value::Integer(i), {Value::Integer(0), Value::Integer(0)}}};
					for (NodeId r : region) {
						computeNode(r, local, at);
					}
					const auto read = [&](uint32_t k) -> Dual {
						const Input &in = ins[k];
						if (in.source == InputSource::Connection && in.port.node < local.size() && in.port.output < local[in.port.node].size()) {
							return local[in.port.node][in.port.output];
						}
						return inputDual(in);
					};
					const Dual v = read(kValue);
					if (def.op == Op::BrFoldSum) {
						for (uint32_t dir = 0; dir < 2; ++dir) {
							outs[0].gradient[dir] = Offset(outs[0].gradient[dir], v.gradient[dir]);
						}
					} else if (def.op == Op::BrFoldArgmax) {
						const double key = read(kKey).value.f[0];
						if (!has || key > bestKey) {
							has = true;
							bestKey = key;
							outs[0].gradient = v.gradient;
						}
					}
				}
				return;
			}
			const std::span<const Input> ins = graph.InputsOf(body, id);
			std::vector<Dual> in;
			for (const Input &x : ins) {
				in.push_back(inputDual(x));
			}
			std::vector<Value> values;
			for (const Dual &x : in) {
				values.push_back(x.value);
			}
			const auto setGradients = [&](uint32_t dir, const std::vector<Value> &g) {
				for (size_t o = 0; o < outs.size() && o < g.size(); ++o) {
					if (outs[o].value.Components() == g[o].Components()) {
						outs[o].gradient[dir] = g[o];
					}
				}
			};
			switch (ev.plan.rules[id]) {
			case GradientRule::Seed: {
				const ExternalDecl &decl = graph.externals[n.external];
				const Binding *b = n.external < link.bindings.size() ? &link.bindings[n.external] : nullptr;
				const BindingState state = b ? b->State(slice) : BindingState::Missing;
				const bool supplied = (state == BindingState::Bound || state == BindingState::Deferred) && inputs.sample.Find(decl.name);
				if (!supplied) {
					// The default: a literal (zero) or a port (its gradient).
					const uint32_t k = InputIndexOf(graph, body, id, "default");
					if (k != kInvalid && k < in.size() && ins[k].source == InputSource::Connection) {
						outs[0].gradient = in[k].gradient;
					}
					break;
				}
				const auto it = gradients.seeds.find(decl.name);
				if (it == gradients.seeds.end()) {
					break;
				}
				for (uint32_t dir = 0; dir < 2; ++dir) {
					Value g = ZeroLike(outs[0].value);
					for (uint32_t k = 0; k < g.Components(); ++k) {
						g.f[k] = k < it->second[dir].Components() ? it->second[dir].f[k] : 0.0;
					}
					outs[0].gradient[dir] = g;
				}
				break;
			}
			case GradientRule::Analytic: {
				for (uint32_t dir = 0; dir < 2; ++dir) {
					std::vector<Value> tangents;
					for (const Dual &x : in) {
						tangents.push_back(x.gradient[dir]);
					}
					std::string error;
					const auto t = PrimitiveTangent(n.def, values, tangents, &inputs.sample, error);
					if (!t) {
						note(id, "no gradient: " + error);
						break;
					}
					setGradients(dir, *t);
				}
				break;
			}
			case GradientRule::Finite: {
				std::vector<std::array<Value, 2>> g;
				for (const Dual &x : in) {
					g.push_back(x.gradient);
				}
				if (n.cls == NodeClass::Value) {
					std::string error;
					const auto t = ThreePointGradient(n.def, values, g, &inputs.sample, error);
					if (!t) {
						note(id, "no gradient: " + error);
						break;
					}
					setGradients(0, (*t)[0]);
					setGradients(1, (*t)[1]);
					break;
				}
				// A custom node: its twin, three times.
				const CustomNodeDef &def = graph.customDefs[n.def];
				auto twin = gradients.customFunctions.find(n.name);
				if (twin == gradients.customFunctions.end()) {
					twin = gradients.customFunctions.find(def.name);
				}
				if (twin == gradients.customFunctions.end()) {
					note(id, "no CPU twin for " + def.name + ": zero gradient");
					break;
				}
				const std::vector<Value> base = twin->second(values);
				for (uint32_t dir = 0; dir < 2; ++dir) {
					std::vector<Value> shifted = values;
					for (size_t k = 0; k < shifted.size(); ++k) {
						if (IsFloatValued(shifted[k].type)) {
							shifted[k] = Offset(shifted[k], in[k].gradient[dir]);
						}
					}
					const std::vector<Value> at = twin->second(shifted);
					std::vector<Value> diff;
					for (size_t o = 0; o < at.size() && o < base.size(); ++o) {
						diff.push_back(Difference(at[o], base[o]));
					}
					setGradients(dir, diff);
				}
				break;
			}
			case GradientRule::Passthrough: {
				const CustomNodeDef &def = graph.customDefs[n.def];
				const uint32_t k = InputIndexOf(graph, body, id, def.derivativeInput);
				if (k == kInvalid || k >= in.size()) {
					break;
				}
				for (Dual &o : outs) {
					if (o.value.type == in[k].value.type) {
						o.gradient = in[k].gradient;
					}
				}
				break;
			}
			case GradientRule::Provided: {
				const CustomNodeDef &def = graph.customDefs[n.def];
				auto twin = gradients.customGradients.find(n.name);
				if (twin == gradients.customGradients.end()) {
					twin = gradients.customGradients.find(def.name);
				}
				if (twin == gradients.customGradients.end()) {
					note(id, "no gradient twin for " + def.name + ": zero gradient");
					break;
				}
				const std::vector<std::array<Value, 2>> g = twin->second(in);
				for (size_t o = 0; o < outs.size() && o < g.size(); ++o) {
					outs[o].gradient = g[o];
				}
				break;
			}
			case GradientRule::Zero:
			case GradientRule::None: break;
			}
		};
		const auto rootValue = [&](Port p, Slice sl) { return reference.Evaluate(p, sl); };
		for (NodeId id = 0; id < body.nodes.size(); ++id) {
			computeNode(id, ev.nodes, rootValue);
		}
		for (const GradientConsumer &c : ev.plan.consumers) {
			const std::span<const Input> ins = graph.InputsOf(body, c.node);
			if (c.input < ins.size()) {
				const Input &in = ins[c.input];
				Dual d;
				if (in.source == InputSource::Literal) {
					d.value = in.literal < graph.literals.size() ? graph.literals[in.literal] : Value();
					d.gradient = {ZeroLike(d.value), ZeroLike(d.value)};
				} else if (in.port.node < ev.nodes.size() && in.port.output < ev.nodes[in.port.node].size()) {
					d = ev.nodes[in.port.node][in.port.output];
				}
				ev.consumers.push_back({c, d});
			}
		}
		return ev;
	}

} // namespace slab::mg
