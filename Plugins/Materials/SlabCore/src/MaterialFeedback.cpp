#include "SlabCore/MaterialFeedback.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <optional>

#include "SlabCore/MaterialDerivatives.h"
#include "SlabCore/MaterialNodeDefs.h"
#include "SlabCore/MaterialProgram.h"

namespace slab::mg {

	namespace {

		// A value's dependence on the coordinate bases (MaterialFeedback.h): none (Uniform: no gradient), an affine function of
		// one base (its Jacobian, rows by the base's components), or something else (None, with the reason).
		struct Lin {
			enum class Kind : uint8_t { Uniform, Affine, None } kind = Kind::Uniform;
			uint32_t base = kInvalid;
			uint32_t rows = 1;
			uint32_t cols = 2;
			std::array<std::array<double, 3>, 4> j{};
			bool jKnown = true;		 // Affine: the Jacobian was evaluated
			bool valueKnown = false; // Uniform: the value is known (literals and the operators below)
			Value value;
			bool readsSlots = false; // the value or the Jacobian reads a material constant
			std::string reason;		 // None: why; Affine && !jKnown: why the offset is unknown
		};

		Lin NoneLin(std::string reason) {
			Lin l;
			l.kind = Lin::Kind::None;
			l.reason = std::move(reason);
			return l;
		}

		uint32_t ComponentsOf(BaseType type) { return std::max(FloatComponents(type), 1u); }

		double Component(const Value &v, uint32_t k) {
			const uint32_t n = v.Components();
			if (n == 0) {
				return v.type == BaseType::Integer ? static_cast<double>(v.i) : (v.b ? 1.0 : 0.0);
			}
			return n == 1 ? v.f[0] : v.f[std::min(k, n - 1)];
		}

		// The largest singular value of a rows x cols Jacobian (power iteration on J^T J).
		double OperatorNorm(const Lin &l) {
			std::array<double, 3> x{1.0, 0.7, 0.4};
			double norm = 0.0;
			for (int it = 0; it < 32; ++it) {
				std::array<double, 4> y{};
				for (uint32_t r = 0; r < l.rows; ++r) {
					for (uint32_t c = 0; c < l.cols; ++c) {
						y[r] += l.j[r][c] * x[c];
					}
				}
				std::array<double, 3> z{};
				for (uint32_t c = 0; c < l.cols; ++c) {
					for (uint32_t r = 0; r < l.rows; ++r) {
						z[c] += l.j[r][c] * y[r];
					}
				}
				double len = 0.0;
				for (uint32_t c = 0; c < l.cols; ++c) {
					len += z[c] * z[c];
				}
				len = std::sqrt(len);
				if (!(len > 0.0)) {
					return 0.0;
				}
				for (uint32_t c = 0; c < l.cols; ++c) {
					x[c] = z[c] / len;
				}
				norm = std::sqrt(len);
			}
			return norm;
		}

		// The UV set of a texcoord declaration (MaterialCompiler's TexcoordSet: uvN, or a bound host vector2 alias that requires a
		// texcoord), or -1.
		bool IsTexcoord(const ExternalDecl &decl, const Binding *b) {
			if (decl.type.base != BaseType::Vector2) {
				return false;
			}
			const std::string &name = decl.name;
			if (name.size() >= 3 && name.rfind("uv", 0) == 0 && std::all_of(name.begin() + 2, name.end(), [](char c) { return c >= '0' && c <= '9'; })) {
				return true;
			}
			return b && b->provider && b->provider->shape == ProviderShape::Host && b->provider->type.base == BaseType::Vector2 &&
				   (b->provider->requirements.bits & kRequireTexcoord) && b->provider->slotClass == SlotClass::None;
		}

		bool IsPosition(const ExternalDecl &decl) {
			return decl.type.base == BaseType::Vector3 && (decl.name == "Pworld" || decl.name == "Pobject" || decl.name == "Pmodel");
		}

		class Analyzer {
		public:
			// baseOf: the base index of an external (kInvalid: not a base; it carries no gradient here).
			Analyzer(const MaterialGraph &g, const std::vector<bool> &slotLiteral, std::function<uint32_t(const Node &, uint32_t &cols)> baseOf)
				: m_g(g), m_slotLiteral(slotLiteral), m_baseOf(std::move(baseOf)), m_memo(g.body.nodes.size()) {}

			Lin InputLin(const Input &in) {
				if (in.source == InputSource::Literal) {
					Lin l;
					l.valueKnown = in.literal < m_g.literals.size();
					if (l.valueKnown) {
						l.value = m_g.literals[in.literal];
					}
					l.readsSlots = in.literal < m_slotLiteral.size() && m_slotLiteral[in.literal];
					return l;
				}
				return NodeLin(in.port.node);
			}

			Lin NodeLin(NodeId id) {
				if (m_memo[id]) {
					return *m_memo[id];
				}
				Lin l = Compute(id);
				m_memo[id] = l;
				return l;
			}

		private:
			Lin Compute(NodeId id) {
				const Node &n = m_g.body.nodes[id];
				const std::span<const Input> inputs = m_g.InputsOf(m_g.body, id);
				switch (n.cls) {
				case NodeClass::External: {
					uint32_t cols = 2;
					const uint32_t base = m_baseOf(n, cols);
					Lin l;
					if (base == kInvalid) {
						return l; // no gradient here: a uniform of unknown value
					}
					l.kind = Lin::Kind::Affine;
					l.base = base;
					l.rows = cols;
					l.cols = cols;
					for (uint32_t k = 0; k < cols; ++k) {
						l.j[k][k] = 1.0;
					}
					return l;
				}
				case NodeClass::Custom: {
					const CustomNodeDef &def = m_g.customDefs[n.def];
					if (def.derivative == DerivativeRule::None) {
						return Lin{};
					}
					if (def.derivative == DerivativeRule::Passthrough) {
						for (uint32_t k = 0; k < inputs.size() && k < def.inputs.size(); ++k) {
							if (def.inputs[k].name == def.derivativeInput) {
								Lin l = InputLin(inputs[k]);
								if (l.kind == Lin::Kind::Uniform) {
									l.valueKnown = false;
								}
								return l;
							}
						}
						return Lin{};
					}
					return AllUniform(inputs) ? Lin{} : NoneLin("custom node " + def.name + " (" + (def.derivative == DerivativeRule::Provided ? "provided" : "finite") + " gradient)");
				}
				case NodeClass::Value:
					break;
				default:
					return NoneLin(std::string("a ") + NodeClassName(n.cls) + " node");
				}
				const NodeDef &def = GetNodeDef(n.def);
				if (def.cls == NodeDefClass::Texture || def.cls == NodeDefClass::Provider || def.cls == NodeDefClass::Brlib) {
					return Lin{}; // a sample's result (a dependent read derives from the sample's own base), or a gradient-free value
				}
				if (PrimitiveGradientRule(def) == GradientRule::Zero) {
					Lin l = Fold(def, inputs);
					return l;
				}
				std::vector<Lin> in;
				in.reserve(inputs.size());
				for (const Input &x : inputs) {
					in.push_back(InputLin(x));
				}
				bool slots = false;
				for (const Lin &x : in) {
					slots = slots || x.readsSlots;
					if (x.kind == Lin::Kind::None) {
						return x;
					}
				}
				if (std::all_of(in.begin(), in.end(), [](const Lin &x) { return x.kind == Lin::Kind::Uniform; })) {
					Lin l = Fold(def, inputs);
					l.readsSlots = slots;
					return l;
				}
				const auto named = [&](std::string_view name) -> const Lin * {
					const uint32_t k = def.InputIndex(name);
					return k < in.size() ? &in[k] : nullptr;
				};
				const uint32_t outRows = def.outputs.empty() ? 1u : ComponentsOf(def.outputs[0].type);
				Lin out;
				out.kind = Lin::Kind::Affine;
				out.rows = std::min(outRows, 4u);
				out.readsSlots = slots;
				// The base and columns of the affine inputs (one base only).
				for (const Lin &x : in) {
					if (x.kind != Lin::Kind::Affine) {
						continue;
					}
					if (out.base != kInvalid && out.base != x.base) {
						return NoneLin("two coordinate bases meet at " + def.node);
					}
					out.base = x.base;
					out.cols = x.cols;
					out.jKnown = out.jKnown && x.jKnown;
					if (!x.jKnown && out.reason.empty()) {
						out.reason = x.reason;
					}
				}
				const auto rowOf = [](const Lin &x, uint32_t r) -> std::array<double, 3> {
					if (x.kind != Lin::Kind::Affine) {
						return {};
					}
					return x.rows == 1 ? x.j[0] : (r < x.rows ? x.j[r] : std::array<double, 3>{});
				};
				const auto unknown = [&](std::string why) {
					if (out.jKnown) {
						out.jKnown = false;
						out.reason = std::move(why);
					}
				};
				switch (def.op) {
				case Op::Add:
				case Op::Subtract: {
					const Lin *a = named("in1");
					const Lin *b = named("in2");
					const double sign = def.op == Op::Subtract ? -1.0 : 1.0;
					for (uint32_t r = 0; r < out.rows; ++r) {
						const auto ra = a ? rowOf(*a, r) : std::array<double, 3>{};
						const auto rb = b ? rowOf(*b, r) : std::array<double, 3>{};
						for (uint32_t c = 0; c < 3; ++c) {
							out.j[r][c] = ra[c] + sign * rb[c];
						}
					}
					return out;
				}
				case Op::Multiply:
				case Op::Divide: {
					const Lin *a = named("in1");
					const Lin *b = named("in2");
					if (!a || !b) {
						return NoneLin(def.node + " without operands");
					}
					if (a->kind == Lin::Kind::Affine && b->kind == Lin::Kind::Affine) {
						return NoneLin("a product of coordinates at " + def.node);
					}
					if (def.op == Op::Divide && b->kind == Lin::Kind::Affine) {
						return NoneLin("a coordinate divides at " + def.node);
					}
					const Lin &x = a->kind == Lin::Kind::Affine ? *a : *b;
					const Lin &u = a->kind == Lin::Kind::Affine ? *b : *a;
					if (!u.valueKnown) {
						unknown("the scale at " + def.node + " is not a known value");
					}
					for (uint32_t r = 0; r < out.rows; ++r) {
						const auto rx = rowOf(x, r);
						double s = u.valueKnown ? Component(u.value, r) : 1.0;
						if (def.op == Op::Divide) {
							if (s == 0.0) {
								return NoneLin("a division by zero at " + def.node);
							}
							s = 1.0 / s;
						}
						for (uint32_t c = 0; c < 3; ++c) {
							out.j[r][c] = rx[c] * s;
						}
					}
					return out;
				}
				case Op::Extract: {
					const Lin *x = named("in");
					const Lin *index = named("index");
					if (!x || x->kind != Lin::Kind::Affine) {
						return NoneLin("extract of a non-coordinate");
					}
					out.rows = 1;
					if (!index || !index->valueKnown) {
						// Any of the rows: the largest keeps the offset an upper bound.
						uint32_t best = 0;
						double bestLen = -1.0;
						for (uint32_t r = 0; r < x->rows; ++r) {
							const double len = x->j[r][0] * x->j[r][0] + x->j[r][1] * x->j[r][1] + x->j[r][2] * x->j[r][2];
							if (len > bestLen) {
								bestLen = len;
								best = r;
							}
						}
						out.j[0] = x->j[best];
						return out;
					}
					const uint32_t k = static_cast<uint32_t>(std::max(0.0, Component(index->value, 0)));
					out.j[0] = k < x->rows ? x->j[k] : std::array<double, 3>{};
					return out;
				}
				case Op::Combine2:
				case Op::Combine3:
				case Op::Combine4: {
					uint32_t r = 0;
					for (uint32_t k = 0; k < inputs.size() && r < 4; ++k) {
						const uint32_t comps = k < def.inputs.size() ? ComponentsOf(def.inputs[k].type) : 1u;
						for (uint32_t c = 0; c < comps && r < 4; ++c, ++r) {
							out.j[r] = in[k].kind == Lin::Kind::Affine ? (in[k].rows == 1 ? in[k].j[0] : in[k].j[std::min(c, in[k].rows - 1)])
																	   : std::array<double, 3>{};
						}
					}
					out.rows = std::max(r, 1u);
					return out;
				}
				case Op::Convert:
				case Op::Constant:
				case Op::Fract:
				case Op::Rotate2d: { // rotation keeps every length: the offset needs no angle
					const Lin *x = named("in");
					if (!x || x->kind != Lin::Kind::Affine) {
						return NoneLin(def.node + " of a non-coordinate");
					}
					for (uint32_t r = 0; r < out.rows; ++r) {
						out.j[r] = rowOf(*x, r);
					}
					return out;
				}
				case Op::Modulo: {
					const Lin *x = named("in1");
					const Lin *m = named("in2");
					if (!x || x->kind != Lin::Kind::Affine || !m || m->kind != Lin::Kind::Uniform) {
						return NoneLin("modulo by a coordinate");
					}
					for (uint32_t r = 0; r < out.rows; ++r) {
						out.j[r] = rowOf(*x, r);
					}
					return out;
				}
				case Op::Ifgreater:
				case Op::Ifgreatereq:
				case Op::Ifequal: {
					const Lin *v1 = named("value1");
					const Lin *v2 = named("value2");
					const Lin *a = named("in1");
					const Lin *b = named("in2");
					if (!v1 || !v2 || v1->kind != Lin::Kind::Uniform || v2->kind != Lin::Kind::Uniform || !a || !b) {
						return NoneLin("a selection by a coordinate");
					}
					const Lin *pick = nullptr;
					if (v1->valueKnown && v2->valueKnown) {
						const double x = Component(v1->value, 0), y = Component(v2->value, 0);
						const bool c = def.op == Op::Ifgreater ? x > y : def.op == Op::Ifgreatereq ? x >= y : x == y;
						pick = c ? a : b;
					} else {
						// Either branch: the larger stretch keeps the offset an upper bound.
						Lin la = *a, lb = *b;
						la.rows = lb.rows = out.rows;
						pick = OperatorNorm(la) >= OperatorNorm(lb) ? a : b;
					}
					for (uint32_t r = 0; r < out.rows; ++r) {
						out.j[r] = rowOf(*pick, r);
					}
					if (pick->kind != Lin::Kind::Affine) {
						return Lin{};
					}
					return out;
				}
				default:
					return NoneLin(def.node + " of the coordinate is not affine");
				}
			}

			bool AllUniform(std::span<const Input> inputs) {
				for (const Input &x : inputs) {
					if (InputLin(x).kind != Lin::Kind::Uniform) {
						return false;
					}
				}
				return true;
			}

			// A uniform result: its value where the operator is one of the few evaluated here.
			Lin Fold(const NodeDef &def, std::span<const Input> inputs) {
				Lin l;
				std::vector<Lin> in;
				for (const Input &x : inputs) {
					in.push_back(InputLin(x));
					l.readsSlots = l.readsSlots || in.back().readsSlots;
				}
				const bool known = std::all_of(in.begin(), in.end(), [](const Lin &x) { return x.valueKnown; });
				if (!known || def.outputs.empty()) {
					return l;
				}
				const BaseType type = def.outputs[0].type;
				const uint32_t comps = FloatComponents(type);
				if (comps == 0 || comps > 4) {
					return l;
				}
				const auto named = [&](std::string_view name) -> const Lin * {
					const uint32_t k = def.InputIndex(name);
					return k < in.size() ? &in[k] : nullptr;
				};
				Value v = Value::Of(type);
				switch (def.op) {
				case Op::Add:
				case Op::Subtract:
				case Op::Multiply:
				case Op::Divide: {
					const Lin *a = named("in1");
					const Lin *b = named("in2");
					if (!a || !b) {
						return l;
					}
					for (uint32_t k = 0; k < comps; ++k) {
						const double x = Component(a->value, k), y = Component(b->value, k);
						v.f[k] = def.op == Op::Add ? x + y : def.op == Op::Subtract ? x - y : def.op == Op::Multiply ? x * y : (y != 0.0 ? x / y : 0.0);
					}
					break;
				}
				case Op::Convert:
				case Op::Constant: {
					const Lin *x = named(def.op == Op::Constant ? "value" : "in");
					if (!x) {
						return l;
					}
					for (uint32_t k = 0; k < comps; ++k) {
						v.f[k] = Component(x->value, k);
					}
					break;
				}
				case Op::Extract: {
					const Lin *x = named("in");
					const Lin *index = named("index");
					if (!x || !index) {
						return l;
					}
					v.f[0] = Component(x->value, static_cast<uint32_t>(std::max(0.0, Component(index->value, 0))));
					break;
				}
				case Op::Combine2:
				case Op::Combine3:
				case Op::Combine4: {
					uint32_t r = 0;
					for (uint32_t k = 0; k < in.size() && r < comps; ++k) {
						const uint32_t n = k < def.inputs.size() ? ComponentsOf(def.inputs[k].type) : 1u;
						for (uint32_t c = 0; c < n && r < comps; ++c) {
							v.f[r++] = Component(in[k].value, c);
						}
					}
					break;
				}
				default:
					return l;
				}
				l.valueKnown = true;
				l.value = v;
				return l;
			}

			const MaterialGraph &m_g;
			const std::vector<bool> &m_slotLiteral;
			std::function<uint32_t(const Node &, uint32_t &)> m_baseOf;
			std::vector<std::optional<Lin>> m_memo;
		};

		std::vector<bool> SlotLiterals(const Program &program) {
			std::vector<bool> slot(program.canonical.literals.size(), false);
			for (const ConstantSlot &s : program.Constants(ConstantClass::MaterialConstant).slots) {
				for (const uint32_t l : s.literals) {
					if (l < slot.size()) {
						slot[l] = true;
					}
				}
			}
			return slot;
		}

		// The role of each literal that a binding role's file use writes.
		std::map<uint32_t, uint32_t> RoleOfFileLiteral(const Program &program) {
			std::map<uint32_t, uint32_t> roles;
			for (uint32_t r = 0; r < program.roles.size(); ++r) {
				for (const RoleUse &u : program.roles[r].uses) {
					if (u.field == RoleUse::Field::File) {
						roles[u.literal] = r;
					}
				}
			}
			return roles;
		}

		// Per role, the samples' coordinates combined: one base, the largest offset.
		struct RoleLin {
			bool sampled = false;
			bool none = false;
			uint32_t base = kInvalid;
			double norm = 0.0;
			bool jKnown = true;
			bool readsSlots = false;
			std::string reason;
		};

		std::vector<RoleLin> RoleLins(const Program &program, const MaterialGraph &g, Analyzer &analyzer) {
			std::vector<RoleLin> roles(program.roles.size());
			const std::map<uint32_t, uint32_t> fileRole = RoleOfFileLiteral(program);
			for (NodeId id = 0; id < g.body.nodes.size(); ++id) {
				const Node &n = g.body.nodes[id];
				if (n.cls != NodeClass::Value || n.def == kInvalid) {
					continue;
				}
				const NodeDef &def = GetNodeDef(n.def);
				if (def.cls != NodeDefClass::Texture || def.op == Op::Heighttonormal) {
					continue;
				}
				const std::span<const Input> inputs = g.InputsOf(g.body, id);
				const uint32_t fileInput = def.InputIndex("file");
				const uint32_t coordInput = def.InputIndex("texcoord");
				if (fileInput >= inputs.size() || inputs[fileInput].source != InputSource::Literal) {
					continue;
				}
				const auto found = fileRole.find(inputs[fileInput].literal);
				if (found == fileRole.end()) {
					continue;
				}
				RoleLin &role = roles[found->second];
				role.sampled = true;
				if (role.none) {
					continue;
				}
				const Lin l = coordInput < inputs.size() ? analyzer.InputLin(inputs[coordInput]) : Lin{};
				if (l.kind != Lin::Kind::Affine) {
					role.none = true;
					role.reason = l.kind == Lin::Kind::None ? l.reason : "the coordinate does not vary";
					continue;
				}
				if (role.base != kInvalid && role.base != l.base) {
					role.none = true;
					role.reason = "sampled against two bases";
					continue;
				}
				role.base = l.base;
				role.readsSlots = role.readsSlots || l.readsSlots;
				if (!l.jKnown) {
					if (role.jKnown) {
						role.reason = l.reason;
					}
					role.jKnown = false;
					continue;
				}
				role.norm = std::max(role.norm, OperatorNorm(l));
			}
			return roles;
		}

	} // namespace

	FeedbackPlan AnalyzeFeedback(const Program &program, const LinkResult &link) {
		FeedbackPlan plan;
		const MaterialGraph &g = program.canonical;
		const std::vector<bool> slotLiteral = SlotLiterals(program);
		std::map<std::string, uint32_t> baseIndex;
		std::vector<std::string> overflow;
		// Bases in first-use order of the externals that seed them (the analysis visits on demand).
		const auto baseOf = [&](const Node &n, uint32_t &cols) -> uint32_t {
			if (n.external >= g.externals.size()) {
				return kInvalid;
			}
			const ExternalDecl &decl = g.externals[n.external];
			const Binding *b = n.external < link.bindings.size() ? &link.bindings[n.external] : nullptr;
			if (IsTexcoord(decl, b)) {
				cols = 2;
			} else if (IsPosition(decl)) {
				cols = 3;
			} else {
				return kInvalid;
			}
			if (const auto it = baseIndex.find(decl.name); it != baseIndex.end()) {
				return it->second;
			}
			const uint32_t index = static_cast<uint32_t>(plan.bases.size());
			plan.bases.push_back({decl.name, cols});
			baseIndex.emplace(decl.name, index);
			return index;
		};
		Analyzer analyzer(g, slotLiteral, baseOf);
		const std::vector<RoleLin> roles = RoleLins(program, g, analyzer);
		plan.roles.resize(roles.size());
		for (uint32_t r = 0; r < roles.size(); ++r) {
			const RoleLin &l = roles[r];
			RoleFeedback &f = plan.roles[r];
			if (!l.sampled) {
				f.reason = "not sampled";
				continue;
			}
			if (l.none || l.base == kInvalid) {
				f.reason = l.reason.empty() ? "no coordinate base" : l.reason;
				continue;
			}
			if (l.base >= kFeedbackMaxBases) {
				f.reason = "more than " + std::to_string(kFeedbackMaxBases) + " coordinate bases";
				continue;
			}
			f.base = l.base;
			f.offsetKnown = l.jKnown;
			f.reason = l.jKnown ? std::string() : l.reason;
			// The canonical graph's material constants hold zeros: an offset that reads one is the instance's (FeedbackOffsets).
			f.offsetStatic = l.jKnown && !l.readsSlots;
			if (f.offsetStatic) {
				if (!(l.norm > 0.0)) {
					f = RoleFeedback{};
					f.reason = "the coordinate does not vary";
					continue;
				}
				f.log2Offset = std::log2(l.norm);
			}
		}
		if (plan.bases.size() > kFeedbackMaxBases) {
			plan.bases.resize(kFeedbackMaxBases);
		}
		return plan;
	}

	std::vector<float> FeedbackOffsets(const Program &program, const Instance &instance, const FeedbackPlan &plan) {
		std::vector<float> offsets(plan.roles.size(), 0.0f);
		bool any = false;
		for (uint32_t r = 0; r < plan.roles.size(); ++r) {
			const RoleFeedback &f = plan.roles[r];
			if (f.base == kInvalid || !f.offsetKnown) {
				continue;
			}
			if (f.offsetStatic) {
				offsets[r] = static_cast<float>(f.log2Offset);
			} else {
				any = true;
			}
		}
		if (!any) {
			return offsets;
		}
		const MaterialGraph g = InstantiateProgram(program, instance);
		const std::vector<bool> slotLiteral = SlotLiterals(program);
		const auto baseOf = [&](const Node &n, uint32_t &cols) -> uint32_t {
			if (n.external >= g.externals.size()) {
				return kInvalid;
			}
			const std::string &name = g.externals[n.external].name;
			for (uint32_t b = 0; b < plan.bases.size(); ++b) {
				if (plan.bases[b].declaration == name) {
					cols = plan.bases[b].components;
					return b;
				}
			}
			return kInvalid;
		};
		Analyzer analyzer(g, slotLiteral, baseOf);
		const std::vector<RoleLin> roles = RoleLins(program, g, analyzer);
		for (uint32_t r = 0; r < plan.roles.size() && r < roles.size(); ++r) {
			const RoleFeedback &f = plan.roles[r];
			if (f.base == kInvalid || !f.offsetKnown || f.offsetStatic) {
				continue;
			}
			const RoleLin &l = roles[r];
			offsets[r] = (l.jKnown && l.norm > 0.0) ? static_cast<float>(std::log2(l.norm)) : 0.0f;
		}
		return offsets;
	}

} // namespace slab::mg
