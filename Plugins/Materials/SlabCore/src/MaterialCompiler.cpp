#include "SlabCore/MaterialCompiler.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <unordered_map>

#include "SlabCore/MaterialFold.h"
#include "SlabCore/MaterialRow.h"
#include "SlabCore/MaterialValidate.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabNormalForm.h"
#include "SlabCore/SlabRecord.h"

// The compiler's front half (docs/material/Materials_Compiler.md). Stages, in order:
//
//   1. Validate the source graph and link it (MaterialValidate.h, MaterialProviders.h).
//   2. Inline (Inliner): every Call expands into the root body; a Parameter is its argument. The result is the work graph: one
//      flat body whose literals carry a class (static, slot, binding) and a source token (the call path, node and input).
//      Pass-throughs that keep identity are resolved here: dot nodes, parameters, and declarations no provider binds (they
//      compile to their default).
//   3. Simplify, in topological order: endpoint folding (a slot literal exactly 0 or 1 that removes a closure, a layer or a
//      fetch becomes static, and the node folds to the side it keeps), empty-surface propagation, conditionals with literal
//      selectors that drop a costly side, constant folding of nodes whose inputs are all static, and family-absent textures.
//   4. Common subexpressions, from the outputs: nodes with equal content merge. A slot is its own token, so a node holding a
//      material constant only merges with itself; a node read directly by a surface weight (a mask) is pinned and never
//      merges, so masks that were independent stay independent (normal form N6). Commutative operands are sorted.
//   5. Constant substitution: a constant node read once (or a static one read by non-weight inputs) becomes a literal.
//   6. Canonical order: structural hashes down (inputs) and up (consumers), then a post-order from the outputs with commutative
//      operands ordered by them. The canonical graph is emitted in that order: slots and binding roles are numbered by first
//      appearance, so equal structure gives equal layouts whatever the source order or names.
//   7. Program/instance split, identity, slices, coverage class, surface shape, family layout.

namespace slab::mg {

	namespace {

		// --- Hashing ----------------------------------------------------------------------------------------------------------

		constexpr uint64_t Mix64(uint64_t x) {
			x ^= x >> 30;
			x *= 0xbf58476d1ce4e5b9ull;
			x ^= x >> 27;
			x *= 0x94d049bb133111ebull;
			x ^= x >> 31;
			return x;
		}

		class Hasher {
		  public:
			explicit Hasher(uint64_t seed = 0x6a09e667f3bcc909ull) : m_h(seed) {}
			Hasher &U(uint64_t v) {
				m_h = Mix64(m_h + 0x9e3779b97f4a7c15ull + Mix64(v ^ 0x243f6a8885a308d3ull));
				return *this;
			}
			Hasher &Str(std::string_view s) {
				U(s.size());
				for (size_t i = 0; i < s.size(); i += 8) {
					uint64_t chunk = 0;
					std::memcpy(&chunk, s.data() + i, std::min<size_t>(8, s.size() - i));
					U(chunk);
				}
				return *this;
			}
			Hasher &F(double d) { return U(std::bit_cast<uint64_t>(d == 0.0 ? 0.0 : d)); }
			Hasher &Val(const Value &v) {
				U(static_cast<uint64_t>(v.type));
				if (IsFloatValued(v.type)) {
					for (uint32_t c = 0; c < v.Components(); ++c) {
						F(v.f[c]);
					}
				} else if (v.type == BaseType::Integer) {
					U(static_cast<uint64_t>(static_cast<int64_t>(v.i)));
				} else if (v.type == BaseType::Boolean) {
					U(v.b ? 1 : 0);
				} else if (v.type == BaseType::String || v.type == BaseType::Filename) {
					Str(v.s);
				}
				return *this;
			}
			uint64_t Get() const { return m_h; }

		  private:
			uint64_t m_h;
		};

		// A custom surface node's declared shape (OP7.2): part of the node's identity, as its version is.
		// Value nodes (no shape) hash nothing, so their programs keep their hashes.
		void HashSurfaceShape(Hasher &h, const CustomSurfaceShape &shape) {
			if (shape.Empty()) {
				return;
			}
			h.U(0x5AFE).U(shape.closures.size());
			for (const DeclaredClosure &c : shape.closures) {
				h.U(static_cast<uint64_t>(c.kind)).U(c.glint ? 1 : 0);
			}
		}

		// An exact key (CSE): the bytes of what it was told.
		class KeyWriter {
		  public:
			void U(uint64_t v) { m_s.append(reinterpret_cast<const char *>(&v), sizeof(v)); }
			void Str(std::string_view s) {
				U(s.size());
				m_s.append(s);
			}
			void Val(const Value &v) {
				U(static_cast<uint64_t>(v.type));
				if (IsFloatValued(v.type)) {
					for (uint32_t c = 0; c < v.Components(); ++c) {
						U(std::bit_cast<uint64_t>(v.f[c]));
					}
				} else if (v.type == BaseType::Integer) {
					U(static_cast<uint64_t>(static_cast<int64_t>(v.i)));
				} else if (v.type == BaseType::Boolean) {
					U(v.b ? 1 : 0);
				} else {
					Str(v.s);
				}
			}
			std::string Take() { return std::move(m_s); }

		  private:
			std::string m_s;
		};

		// --- The work graph ---------------------------------------------------------------------------------------------------

		enum class LitClass : uint8_t { Static = 0, Slot = 1, Binding = 2 };

		struct WLit {
			Value value;
			LitClass cls = LitClass::Static;
			uint64_t token = 0;		 // the source position (call path, node, input): a slot's identity
			bool noEndpoint = false; // a family placeholder: never made static by the endpoint rule
			bool neutral = false;	 // a family's absent (static) or placeholder (binding) texture
			std::array<double, 4> neutralTexel{};
		};

		struct WRef {
			bool connected = false;
			uint32_t node = kInvalid;
			uint32_t output = 0;
			WLit lit;
			static WRef Port(uint32_t n, uint32_t o) {
				WRef r;
				r.connected = true;
				r.node = n;
				r.output = o;
				return r;
			}
			static WRef Literal(WLit l) {
				WRef r;
				r.lit = std::move(l);
				return r;
			}
			bool IsEmptySurface() const { return !connected && lit.value.type == BaseType::Surface; }
		};

		struct WIn {
			WRef ref;
			std::string name;
			BaseType type = BaseType::Invalid;
			bool uniform = false;
		};

		struct WNode {
			NodeClass cls = NodeClass::Value;
			uint32_t def = kInvalid;
			std::string name;
			ColorSpace colorSpace = kWorkingColorSpace;
			bool branch = false;
			std::vector<WIn> in;
			std::vector<ValueType> out;
			uint32_t decl = kInvalid; // External: the source declaration
			uint64_t uid = 0;
			std::vector<WRef> alias; // non-empty: consumers read these instead (per output)
		};

		struct WOut {
			std::string name;
			bool set = false;
			WRef ref;
		};

		const NodeDef *DefOf(const WNode &n) {
			if ((n.cls == NodeClass::Value || n.cls == NodeClass::External || n.cls == NodeClass::Mix || n.cls == NodeClass::Weight ||
				 n.cls == NodeClass::Layer) &&
				n.def < NodeDefs().size()) {
				return &GetNodeDef(n.def);
			}
			return nullptr;
		}
		Op OpOf(const WNode &n) {
			const NodeDef *d = DefOf(n);
			return d ? d->op : Op::Unknown;
		}
		bool IsConstantNode(const WNode &n) { return n.cls == NodeClass::Value && OpOf(n) == Op::Constant && n.in.size() == 1 && !n.in[0].ref.connected; }
		bool IsTextureNode(const WNode &n) {
			const NodeDef *d = DefOf(n);
			return n.cls == NodeClass::Value && d && d->cls == NodeDefClass::Texture;
		}
		bool IsSurfaceOperator(NodeClass cls) { return cls == NodeClass::Mix || cls == NodeClass::Weight || cls == NodeClass::Layer; }
		bool IsWeightInput(NodeClass cls, std::string_view name) {
			return (cls == NodeClass::Mix && name == "mix") || (cls == NodeClass::Weight && name == "weight") ||
				   (cls == NodeClass::Layer && name == "thickness");
		}
		bool IsSurfaceOperandInput(NodeClass cls, std::string_view name) {
			return (cls == NodeClass::Mix && (name == "fg" || name == "bg")) || (cls == NodeClass::Weight && name == "in") ||
				   (cls == NodeClass::Layer && (name == "top" || name == "base"));
		}
		int32_t InputIndex(const WNode &n, std::string_view name) {
			for (size_t k = 0; k < n.in.size(); ++k) {
				if (n.in[k].name == name) {
					return static_cast<int32_t>(k);
				}
			}
			return -1;
		}

		// Commutative binary operations whose two operands have one type: their operands are sorted.
		bool IsCommutative(const WNode &n) {
			const NodeDef *d = DefOf(n);
			if (!d || n.cls != NodeClass::Value || n.in.size() != 2 || n.in[0].name != "in1" || n.in[1].name != "in2" || n.in[0].type != n.in[1].type) {
				return false;
			}
			switch (d->op) {
			case Op::Add:
			case Op::Multiply:
			case Op::Min:
			case Op::Max:
			case Op::Dotproduct:
			case Op::And:
			case Op::Or:
				return true;
			default:
				return false;
			}
		}

		NodeDefId ConstantDef(BaseType type) {
			if (type == BaseType::Surface || type == BaseType::Material || type == BaseType::Invalid) {
				return kInvalid;
			}
			return FindNodeDef(std::string("ND_constant_") + TypeName(type));
		}

		// Language reference §1.1: the class of an unconnected input.
		LitClass Classify(BaseType type, bool uniform, bool kindStatic, std::string_view name, bool textureNode, const Value &value) {
			if (type == BaseType::Surface || type == BaseType::Material) {
				return LitClass::Static;
			}
			if (type == BaseType::Filename || value.type == BaseType::Filename) {
				return LitClass::Binding;
			}
			if (IsTextureHandle(type)) {
				return LitClass::Static; // a handle beyond 2D comes from data only: a literal one binds nothing
			}
			if (type == BaseType::String) {
				if (textureNode && (name == "uaddressmode" || name == "vaddressmode")) {
					return value.s == "constant" ? LitClass::Static : LitClass::Binding; // rule 4: constant addressing is code
				}
				if (textureNode && name == "filtertype") {
					return LitClass::Binding;
				}
				return LitClass::Static;
			}
			if (kindStatic) {
				return LitClass::Static;
			}
			if (type == BaseType::Boolean || type == BaseType::Integer) {
				return uniform ? LitClass::Static : LitClass::Slot;
			}
			if (IsFloatValued(type)) {
				return LitClass::Slot;
			}
			return LitClass::Static;
		}

		// --- Family -----------------------------------------------------------------------------------------------------------

		enum class ArgMode : uint8_t { AsIs = 0, Absent, Placeholder };

		struct FamilyPlan {
			const FamilySpec *spec = nullptr;
			NodeId call = kInvalid;
			std::vector<ArgMode> modes;	   // per function parameter
			std::vector<int32_t> optional; // per function parameter: index into spec->optional, or -1
			uint32_t presentMask = 0;
			uint32_t declaredMask = 0; // the spec's optional inputs the function has: the maximal program's present mask
			bool maximal = false; // compile the family's maximal program
		};

		// --- The front half ---------------------------------------------------------------------------------------------------

		struct Front {
			const MaterialGraph &g;
			const LinkResult &link;
			const FamilyPlan *plan = nullptr;
			std::vector<WNode> nodes;
			std::vector<WOut> outputs; // surface, coverage, alpha_cutoff, displacement, occlusion, blend.* (sorted)
			std::set<std::string> functions;
			CompileStatistics stats;
			std::vector<Diagnostic> diagnostics;

			Front(const MaterialGraph &graph, const LinkResult &l, const FamilyPlan *p) : g(graph), link(l), plan(p) {}

			// --- Inline ---

			struct InputInfo {
				std::string name;
				BaseType type = BaseType::Invalid;
				bool uniform = false;
				bool kindStatic = false;
			};

			std::vector<InputInfo> InfoOf(const GraphBody &body, NodeId id) const {
				const Node &n = body.nodes[id];
				std::vector<InputInfo> out;
				switch (n.cls) {
				case NodeClass::Value:
				case NodeClass::External:
				case NodeClass::Mix:
				case NodeClass::Weight:
				case NodeClass::Layer:
					for (const NodeDefInput &in : GetNodeDef(n.def).inputs) {
						out.push_back({in.name, in.type, in.uniform, false});
					}
					break;
				case NodeClass::Closure:
					for (const KindSchemaInput &in : GetKindSchema(n.def).inputs) {
						out.push_back({in.name, in.type.base, in.isStatic, in.isStatic});
					}
					break;
				case NodeClass::Extension:
					for (const KindSchemaInput &in : GetExtensionSchema(n.def).inputs) {
						out.push_back({in.name, in.type.base, in.isStatic, in.isStatic});
					}
					break;
				case NodeClass::Call:
					for (const FunctionParameter &p : g.functions[n.def].parameters) {
						out.push_back({p.name, p.type.base, p.uniform, false});
					}
					break;
				case NodeClass::Custom:
					for (const FunctionParameter &p : g.customDefs[n.def].inputs) {
						out.push_back({p.name, p.type.base, p.uniform, false});
					}
					break;
				case NodeClass::Fold: {
					const GraphFunction &f = g.functions[n.def];
					BaseType outType = BaseType::Invalid;
					for (const FunctionOutput &o : f.outputs) {
						if (o.name == "out") {
							outType = o.type.base;
						}
					}
					out.push_back({"count", BaseType::Integer, false, false});
					out.push_back({"combine", BaseType::String, true, true});
					out.push_back({"max", BaseType::Integer, true, true});
					out.push_back({"default", outType, false, false});
					for (const FunctionParameter &p : f.parameters) {
						out.push_back({p.name, p.type.base, p.uniform, false});
					}
					break;
				}
				case NodeClass::Parameter:
					break;
				}
				return out;
			}

			// A numeric literal the source's canonical form kept static (MaterialGraph::staticLiterals).
			bool MarkedStatic(uint32_t literal) const {
				return std::find(g.staticLiterals.begin(), g.staticLiterals.end(), literal) != g.staticLiterals.end();
			}

			uint32_t Push(WNode n) {
				nodes.push_back(std::move(n));
				return static_cast<uint32_t>(nodes.size() - 1);
			}

			// A constant node holding `lit` (one node, so every reader shares its identity), or the literal itself where no
			// constant definition exists (surfaces).
			WRef ConstantRef(WLit lit, BaseType type, std::string name, uint64_t uid) {
				const NodeDefId def = ConstantDef(type);
				if (def == kInvalid) {
					return WRef::Literal(std::move(lit));
				}
				WNode c;
				c.cls = NodeClass::Value;
				c.def = def;
				c.name = std::move(name);
				c.uid = uid;
				WIn in;
				in.name = "value";
				in.type = type;
				in.uniform = GetNodeDef(def).inputs.empty() ? false : GetNodeDef(def).inputs[0].uniform;
				in.ref = WRef::Literal(std::move(lit));
				c.in.push_back(std::move(in));
				c.out.push_back({type, Space::None});
				return WRef::Port(Push(std::move(c)), 0);
			}

			// A uniform input reads a value, never a connection: a constant node's literal is copied in (same token, same slot).
			void UniformLiteral(WIn &in) const {
				if (in.uniform && in.ref.connected && in.ref.node < nodes.size() && IsConstantNode(nodes[in.ref.node])) {
					in.ref = WRef::Literal(nodes[in.ref.node].in[0].ref.lit);
				}
			}

			std::vector<std::vector<WRef>> Expand(uint32_t function, uint64_t path, const std::vector<WRef> &args, uint32_t depth) {
				if (depth > 64) {
					throw std::runtime_error("functions nest deeper than 64 calls");
				}
				const GraphBody &body = g.Body(function);
				std::vector<std::vector<WRef>> refs(body.nodes.size());
				for (NodeId id = 0; id < body.nodes.size(); ++id) {
					const Node &n = body.nodes[id];
					const uint64_t uid = Hasher(path).U(id).Get();
					const std::span<const Input> inputs = g.InputsOf(body, id);
					const std::vector<InputInfo> info = InfoOf(body, id);
					++stats.sourceNodes;
					const auto connected = [&](const Input &in) -> WRef {
						if (in.port.node < refs.size() && in.port.output < refs[in.port.node].size()) {
							return refs[in.port.node][in.port.output];
						}
						return WRef::Literal({});
					};
					if (n.cls == NodeClass::Parameter) {
						refs[id] = {n.def < args.size() ? args[n.def] : WRef::Literal({})};
						continue;
					}
					if (n.cls == NodeClass::Call) {
						const GraphFunction &f = g.functions[n.def];
						functions.insert(f.name + "@" + std::to_string(f.version));
						++stats.inlinedCalls;
						const bool familyCall = plan && function == kInvalid && depth == 0 && id == plan->call;
						std::vector<WRef> callArgs;
						for (uint32_t k = 0; k < inputs.size() && k < info.size(); ++k) {
							if (inputs[k].source == InputSource::Connection) {
								callArgs.push_back(connected(inputs[k]));
								continue;
							}
							const Value &v = g.literals[inputs[k].literal];
							WLit lit;
							lit.value = v;
							lit.cls = Classify(info[k].type, info[k].uniform, false, info[k].name, false, v);
							if (lit.cls == LitClass::Slot && (MarkedStatic(inputs[k].literal) || function != kInvalid)) {
								lit.cls = LitClass::Static;
							}
							lit.token = Hasher(uid).U(k).Get();
							if (familyCall && k < plan->modes.size() && plan->optional[k] >= 0) {
								const FamilyOptionalInput &opt = plan->spec->optional[plan->optional[k]];
								if (plan->modes[k] == ArgMode::Absent) {
									lit.cls = LitClass::Static;
									lit.neutral = v.type == BaseType::Filename;
									lit.neutralTexel = opt.neutralTexel;
								} else if (plan->modes[k] == ArgMode::Placeholder) {
									lit.noEndpoint = true;
									if (v.type == BaseType::Filename) {
										lit.cls = LitClass::Binding;
										lit.neutral = true;
										lit.neutralTexel = opt.neutralTexel;
									}
								}
							}
							if (IsFloatValued(info[k].type) && lit.cls != LitClass::Binding) {
								callArgs.push_back(ConstantRef(std::move(lit), info[k].type, n.name + "." + info[k].name, Hasher(uid).U(k).U(0xa6).Get()));
							} else {
								callArgs.push_back(WRef::Literal(std::move(lit)));
							}
						}
						const std::vector<std::vector<WRef>> inner = Expand(n.def, Hasher(uid).U(0xca11).Get(), callArgs, depth + 1);
						for (const FunctionOutput &o : f.outputs) {
							if (o.port.node < inner.size() && o.port.output < inner[o.port.node].size()) {
								refs[id].push_back(inner[o.port.node][o.port.output]);
							} else {
								refs[id].push_back(WRef::Literal({}));
							}
						}
						continue;
					}
					if (n.cls == NodeClass::Fold) {
						refs[id] = ExpandFold(function, body, id, uid, connected, depth);
						continue;
					}

					WNode w;
					w.cls = n.cls;
					w.def = n.def;
					w.name = n.name;
					w.colorSpace = n.colorSpace;
					w.branch = n.branch;
					w.uid = uid;
					const bool texture = n.cls == NodeClass::Value && GetNodeDef(n.def).cls == NodeDefClass::Texture;
					for (uint32_t k = 0; k < inputs.size(); ++k) {
						WIn in;
						if (k < info.size()) {
							in.name = info[k].name;
							in.type = info[k].type;
							in.uniform = info[k].uniform;
						}
						if (inputs[k].source == InputSource::Connection) {
							in.ref = connected(inputs[k]);
						} else {
							const Value &v = g.literals[inputs[k].literal];
							WLit lit;
							lit.value = v;
							lit.cls = Classify(in.type, in.uniform, k < info.size() && info[k].kindStatic, in.name, texture, v);
							// A literal inside a function body is part of the function's definition: no instance can change it, so it
							// is static, not a material constant (Materials_Compiler.md, "Function-body literals").
							if (lit.cls == LitClass::Slot && (MarkedStatic(inputs[k].literal) || function != kInvalid)) {
								lit.cls = LitClass::Static;
							}
							lit.token = Hasher(uid).U(k).Get();
							in.ref = WRef::Literal(std::move(lit));
						}
						UniformLiteral(in);
						w.in.push_back(std::move(in));
					}
					for (uint32_t k = 0; k < n.outputCount; ++k) {
						w.out.push_back(body.outputTypes[n.firstOutput + k]);
					}

					// Pass-throughs that keep identity.
					if (n.cls == NodeClass::Value && GetNodeDef(n.def).op == Op::Dot && w.in.size() == 1) {
						const WRef r = w.in[0].ref;
						refs[id] = {r.connected ? r : ConstantRef(r.lit, w.out[0].base, w.name, uid)};
						++stats.folded;
						continue;
					}
					if (n.cls == NodeClass::External) {
						w.decl = n.external;
						if (std::optional<WRef> d = UnboundDefault(n, w, uid)) {
							refs[id] = {*d};
							++stats.folded;
							continue;
						}
					}
					if (n.cls == NodeClass::Extension) {
						const WRef surface = w.in.empty() ? WRef::Literal({}) : w.in[0].ref;
						refs[id] = {PushExtension(w, surface)};
						continue;
					}
					const uint32_t index = Push(std::move(w));
					for (uint32_t k = 0; k < n.outputCount; ++k) {
						refs[id].push_back(WRef::Port(index, k));
					}
				}
				return refs;
			}

			// A fold (OP9.3; MaterialGraph.h "Folds") as a loop: a br_fold_index node counting the elements, the body inlined once
			// with its index parameter reading it, and the combining node (br_fold_sum, br_fold_argmax, br_fold_mix) reading the
			// body's outputs. The nodes between the index and the combining node that read the index are the loop's body: the
			// reference and the generated code evaluate them once per element (Materials_Codegen.md, "Folds"). Exact folds were
			// unrolled before the front (MaterialFold.h).
			template <class ConnectedFn>
			std::vector<WRef> ExpandFold(uint32_t function, const GraphBody &body, NodeId id, uint64_t uid, const ConnectedFn &connected, uint32_t depth) {
				const Node &n = body.nodes[id];
				const GraphFunction &f = g.functions[n.def];
				functions.insert(f.name + "@" + std::to_string(f.version));
				++stats.inlinedCalls;
				const std::span<const Input> inputs = g.InputsOf(body, id);
				const std::vector<InputInfo> info = InfoOf(body, id);
				const auto argument = [&](uint32_t k) -> WRef {
					if (inputs[k].source == InputSource::Connection) {
						return connected(inputs[k]);
					}
					const Value &v = g.literals[inputs[k].literal];
					WLit lit;
					lit.value = v;
					lit.cls = Classify(info[k].type, info[k].uniform, info[k].kindStatic, info[k].name, false, v);
					if (lit.cls == LitClass::Slot && (MarkedStatic(inputs[k].literal) || function != kInvalid)) {
						lit.cls = LitClass::Static;
					}
					lit.token = Hasher(uid).U(k).Get();
					if (IsFloatValued(info[k].type) && lit.cls != LitClass::Binding) {
						return ConstantRef(std::move(lit), info[k].type, n.name + "." + info[k].name, Hasher(uid).U(k).U(0xa6).Get());
					}
					return WRef::Literal(std::move(lit));
				};
				const auto literalOf = [&](uint32_t k) -> Value {
					return inputs[k].source == InputSource::Literal ? g.literals[inputs[k].literal] : Value{};
				};
				const std::optional<FoldCombine> combine = ParseFoldCombine(literalOf(kFoldInputCombine).s);
				if (!combine || *combine == FoldCombine::Exact) {
					throw std::runtime_error("fold " + n.name + ": an exact or unknown combine reached the front");
				}
				const int32_t max = std::clamp(literalOf(kFoldInputMax).i, 0, kFoldMaxLimit);

				// The index: count and max, so two folds over one list with one max share it (CSE), and their loops each re-read
				// their own body.
				WNode index;
				index.cls = NodeClass::Value;
				index.def = FindNodeDef("ND_br_fold_index");
				index.name = n.name + ".index";
				index.uid = Hasher(uid).U(0xf01d).Get();
				{
					const NodeDef &def = GetNodeDef(index.def);
					for (const NodeDefInput &d : def.inputs) {
						WIn in;
						in.name = d.name;
						in.type = d.type;
						in.uniform = d.uniform;
						if (d.name == "count") {
							in.ref = argument(kFoldInputCount);
						} else {
							WLit lit;
							lit.value = Value::Integer(max);
							lit.cls = LitClass::Static;
							lit.token = Hasher(uid).U(kFoldInputMax).Get();
							in.ref = WRef::Literal(std::move(lit));
						}
						index.in.push_back(std::move(in));
					}
					index.out.push_back({BaseType::Integer, Space::None});
				}
				const uint32_t indexNode = Push(std::move(index));

				std::vector<WRef> callArgs;
				for (uint32_t p = 0; p < f.parameters.size(); ++p) {
					const uint32_t k = kFoldInputArguments + p;
					callArgs.push_back(f.parameters[p].name == "index" ? WRef::Port(indexNode, 0) : (k < inputs.size() ? argument(k) : WRef::Literal({})));
				}
				const std::vector<std::vector<WRef>> inner = Expand(n.def, Hasher(uid).U(0xca11).Get(), callArgs, depth + 1);
				const auto output = [&](std::string_view name) -> WRef {
					for (const FunctionOutput &o : f.outputs) {
						if (o.name == name && o.port.node < inner.size() && o.port.output < inner[o.port.node].size()) {
							return inner[o.port.node][o.port.output];
						}
					}
					return WRef::Literal({});
				};
				BaseType outType = BaseType::Invalid;
				for (const FunctionOutput &o : f.outputs) {
					if (o.name == "out") {
						outType = o.type.base;
					}
				}
				std::string defName;
				std::string_view auxName;
				switch (*combine) {
				case FoldCombine::Sum: defName = std::string("ND_br_fold_sum_") + TypeName(outType); break;
				case FoldCombine::Argmax:
					defName = std::string("ND_br_fold_argmax_") + TypeName(outType);
					auxName = "key";
					break;
				default:
					defName = "ND_br_fold_mix_brsurface";
					auxName = "weight";
					break;
				}
				WNode c;
				c.cls = NodeClass::Value;
				c.def = FindNodeDef(defName);
				if (c.def == kInvalid) {
					throw std::runtime_error("fold " + n.name + ": no definition " + defName);
				}
				c.name = n.name;
				c.uid = Hasher(uid).U(0xf02d).Get();
				const NodeDef &def = GetNodeDef(c.def);
				for (const NodeDefInput &d : def.inputs) {
					WIn in;
					in.name = d.name;
					in.type = d.type;
					in.uniform = d.uniform;
					if (d.name == "index") {
						in.ref = WRef::Port(indexNode, 0);
					} else if (d.name == "value") {
						in.ref = output("out");
					} else if (d.name == "default") {
						in.ref = argument(kFoldInputDefault);
					} else {
						in.ref = output(d.name);
					}
					c.in.push_back(std::move(in));
				}
				for (const NodeDefOutput &o : def.outputs) {
					c.out.push_back({o.type, Space::None});
				}
				// The combined value is in the body's out space (sums and selections keep it).
				const WRef value = output("out");
				if (value.connected && value.node < nodes.size() && value.output < nodes[value.node].out.size()) {
					c.out[0].space = nodes[value.node].out[value.output].space;
				}
				const uint32_t combined = Push(std::move(c));
				std::vector<WRef> refs;
				for (const FunctionOutput &o : f.outputs) {
					refs.push_back(WRef::Port(combined, o.name == "out" ? 0u : (o.name == auxName ? 1u : 0u)));
				}
				return refs;
			}

			// An extension node over `surface`, pushed through Mix, Weight and Layer to the leaves (OP8.1): each leaf (a closure,
			// an extension node over one, a field or custom surface) gets its own copy of the extension node, and each operator
			// on the way its own copy with the extended operands. Weights and thicknesses are shared, so their identities are kept.
			WRef PushExtension(const WNode &extension, const WRef &surface) {
				if (!surface.connected || surface.node >= nodes.size()) {
					return surface; // the empty surface: nothing to extend
				}
				const WNode &target = nodes[surface.node];
				if (IsSurfaceOperator(target.cls)) {
					WNode copy = target;
					copy.uid = Hasher(target.uid).U(extension.uid).U(0xe7).Get();
					for (WIn &in : copy.in) {
						if (IsSurfaceOperandInput(copy.cls, in.name)) {
							in.ref = PushExtension(extension, in.ref);
						}
					}
					return WRef::Port(Push(std::move(copy)), 0);
				}
				WNode leaf = extension;
				leaf.uid = Hasher(extension.uid).U(target.uid).U(0xe8).Get();
				leaf.in[0].ref = surface;
				return WRef::Port(Push(std::move(leaf)), 0);
			}

			// A declaration no provider binds in any slice that reads it compiles to its default (plan §3.3, the compile row),
			// unless its policy marks or requires it. The reference returns the default with the default's identity, so readers
			// connect to it directly.
			std::optional<WRef> UnboundDefault(const Node &n, const WNode &w, uint64_t uid) {
				if (n.external >= g.externals.size() || n.external >= link.bindings.size()) {
					return std::nullopt;
				}
				const ExternalDecl &decl = g.externals[n.external];
				const Binding &b = link.bindings[n.external];
				bool read = false;
				for (BindingState s : b.slice) {
					if (s == BindingState::Bound || s == BindingState::Deferred) {
						return std::nullopt;
					}
					read = read || s != BindingState::Unread;
				}
				if (!read || b.marker || decl.missing != MissingPolicy::Default) {
					return std::nullopt;
				}
				if (decl.read == ExternalRead::ListField && IsTextureHandle(decl.type.base)) {
					// A texture handle from data (OP9.2) stays a read: folded to a literal, an image's file would become a binding
					// role. Unbound, it generates the null texture, and the image reads its default.
					return std::nullopt;
				}
				const int32_t k = InputIndex(w, "default");
				if (k >= 0) {
					const WRef &r = w.in[k].ref;
					return r.connected ? r : ConstantRef(r.lit, w.out.empty() ? r.lit.value.type : w.out[0].base, w.name, uid);
				}
				WLit lit;
				lit.value = decl.fallback;
				lit.cls = LitClass::Static;
				return ConstantRef(std::move(lit), decl.type.base, w.name, uid);
			}

			// --- Simplify ---

			WRef Resolve(WRef r) const {
				while (r.connected && r.node < nodes.size() && !nodes[r.node].alias.empty()) {
					r = nodes[r.node].alias[std::min<size_t>(r.output, nodes[r.node].alias.size() - 1)];
				}
				return r;
			}

			// The literal behind an input: the input's own, or the literal of the constant node it reads.
			WLit *LiteralBehind(WIn &in) {
				if (!in.ref.connected) {
					return &in.ref.lit;
				}
				if (in.ref.node < nodes.size() && IsConstantNode(nodes[in.ref.node])) {
					return &nodes[in.ref.node].in[0].ref.lit;
				}
				return nullptr;
			}

			void MakeConstant(uint32_t n, WLit lit) {
				WNode &node = nodes[n];
				const BaseType type = node.out.empty() ? lit.value.type : node.out[0].base;
				const NodeDefId def = ConstantDef(type);
				if (def == kInvalid) {
					node.alias = {WRef::Literal(std::move(lit))};
					return;
				}
				WIn in;
				in.name = "value";
				in.type = type;
				in.uniform = GetNodeDef(def).inputs.empty() ? false : GetNodeDef(def).inputs[0].uniform;
				in.ref = WRef::Literal(std::move(lit));
				node.cls = NodeClass::Value;
				node.def = def;
				node.in = {std::move(in)};
				node.out = {{type, Space::None}};
				node.decl = kInvalid;
				node.branch = false;
				node.colorSpace = kWorkingColorSpace;
			}

			// Replaces node n's output 0 by `r`. A literal becomes a constant node in place (one node, one identity).
			void AliasTo(uint32_t n, const WRef &r) {
				if (r.connected) {
					nodes[n].alias = {r};
				} else if (r.IsEmptySurface() || ConstantDef(nodes[n].out.empty() ? r.lit.value.type : nodes[n].out[0].base) == kInvalid) {
					nodes[n].alias = {r};
				} else {
					MakeConstant(n, r.lit);
				}
				++stats.folded;
			}

			static bool IsExactly(const Value &v, double x) {
				if (!IsFloatValued(v.type) || v.Components() == 0) {
					return false;
				}
				for (uint32_t c = 0; c < v.Components(); ++c) {
					if (v.f[c] != x) {
						return false;
					}
				}
				return true;
			}

			// A literal the endpoint rule may read as exact: static, or a slot that is not a family placeholder.
			static bool EndpointEligible(const WLit *l) { return l && (l->cls == LitClass::Static || (l->cls == LitClass::Slot && !l->noEndpoint)); }

			// The endpoint rule read a slot as exact. The node that read it is removed (aliased), so the program's structure records
			// the endpoint; the literal itself is left alone, because a constant node behind it may have other readers, and for them
			// it stays a slot (the canonical graph is then a fixed point of the compiler).
			void MakeStatic(const WLit *l) {
				if (l && l->cls == LitClass::Slot) {
					++stats.endpoints;
				}
			}

			void Simplify() {
				const size_t count = nodes.size();
				// Surface nodes under a Parameter-mode mix: the reference resolves those top-down, so their structure stays as is.
				std::vector<bool> underParameter(count, false);
				// Nodes whose output a surface weight reads directly: folding them onto another node's value would merge identities.
				std::vector<bool> weightRead(count, false);
				for (size_t i = count; i-- > 0;) {
					const WNode &n = nodes[i];
					bool parameterMix = false;
					if (n.cls == NodeClass::Mix) {
						const int32_t mode = InputIndex(n, "mode");
						parameterMix = mode >= 0 && !n.in[mode].ref.connected && n.in[mode].ref.lit.value.s == "parameter";
					}
					const bool foldMix = OpOf(n) == Op::BrFoldMix; // a parameter fold merges its operands as a parameter mix does
					for (const WIn &in : n.in) {
						if (!in.ref.connected || in.ref.node >= count) {
							continue;
						}
						if (foldMix && (in.name == "value" || in.name == "default")) {
							underParameter[in.ref.node] = true;
						}
						if ((parameterMix || underParameter[i]) && IsSurfaceOperandInput(n.cls, in.name)) {
							underParameter[in.ref.node] = true;
						}
						if (IsWeightInput(n.cls, in.name)) {
							weightRead[in.ref.node] = true;
						}
					}
				}

				std::vector<bool> costly(count, false);
				const auto isCostly = [&](const WRef &r) { return r.connected && r.node < costly.size() && costly[r.node]; };
				for (uint32_t i = 0; i < count; ++i) {
					if (!nodes[i].alias.empty()) {
						continue;
					}
					for (WIn &in : nodes[i].in) {
						if (in.ref.connected) {
							in.ref = Resolve(in.ref);
						}
						UniformLiteral(in);
					}
					SimplifyNode(i, underParameter[i], weightRead[i], isCostly);
					const WNode &n = nodes[i];
					if (!n.alias.empty()) {
						continue;
					}
					bool c = n.cls == NodeClass::Closure || n.cls == NodeClass::Extension || IsSurfaceOperator(n.cls) || n.cls == NodeClass::Custom || IsTextureNode(n);
					if (n.cls == NodeClass::External && n.decl < g.externals.size()) {
						c = c || g.externals[n.decl].origin != ExternalOrigin::Geometric;
					}
					for (const WIn &in : n.in) {
						c = c || isCostly(in.ref);
					}
					costly[i] = c;
				}

				// Outputs read through the aliases; a literal value output becomes a constant node.
				for (WOut &o : outputs) {
					if (!o.set) {
						continue;
					}
					o.ref = Resolve(o.ref);
					if (!o.ref.connected && !o.ref.IsEmptySurface()) {
						const BaseType type = o.ref.lit.value.type;
						o.ref = ConstantRef(o.ref.lit, type, o.name, Hasher(0x07).Str(o.name).Get());
					}
				}
			}

			template <class CostlyFn> void SimplifyNode(uint32_t i, bool underParameter, bool weightRead, const CostlyFn &isCostly) {
				WNode &n = nodes[i];
				const Op op = OpOf(n);
				// Surface operators (endpoints that remove a closure or a layer; empty operands).
				if (n.cls == NodeClass::Mix && !underParameter) {
					const int32_t bg = InputIndex(n, "bg"), fg = InputIndex(n, "fg"), m = InputIndex(n, "mix");
					if (bg < 0 || fg < 0 || m < 0) {
						return;
					}
					if (n.in[bg].ref.IsEmptySurface() && n.in[fg].ref.IsEmptySurface()) {
						AliasTo(i, n.in[bg].ref);
						return;
					}
					WLit *w = LiteralBehind(n.in[m]);
					if (EndpointEligible(w) && (IsExactly(w->value, 0.0) || IsExactly(w->value, 1.0))) {
						const bool one = IsExactly(w->value, 1.0);
						const WRef keep = n.in[one ? fg : bg].ref;
						const WRef &drop = n.in[one ? bg : fg].ref;
						if (w->cls == LitClass::Static || !drop.IsEmptySurface()) {
							MakeStatic(w);
							AliasTo(i, keep);
						}
					}
					return;
				}
				if (n.cls == NodeClass::Weight && !underParameter) {
					const int32_t a = InputIndex(n, "in"), wi = InputIndex(n, "weight");
					if (a < 0 || wi < 0) {
						return;
					}
					if (n.in[a].ref.IsEmptySurface()) {
						AliasTo(i, n.in[a].ref);
						return;
					}
					WLit *w = LiteralBehind(n.in[wi]);
					if (EndpointEligible(w) && IsExactly(w->value, 0.0)) {
						MakeStatic(w);
						WLit empty;
						empty.value = Value::EmptySurface();
						AliasTo(i, WRef::Literal(empty));
					}
					return;
				}
				if (n.cls == NodeClass::Layer && !underParameter) {
					const int32_t top = InputIndex(n, "top"), base = InputIndex(n, "base");
					if (top >= 0 && base >= 0 && n.in[top].ref.IsEmptySurface()) {
						AliasTo(i, n.in[base].ref); // the reference lowers a Layer with no top to its base
					}
					return;
				}
				if (n.cls == NodeClass::Extension) {
					if (!n.in.empty() && n.in[0].ref.IsEmptySurface()) {
						AliasTo(i, n.in[0].ref); // an extension of the empty surface is the empty surface
					}
					return;
				}
				if (n.cls != NodeClass::Value) {
					return;
				}
				const NodeDef &def = GetNodeDef(n.def);
				// A family's absent texture samples its neutral texel.
				if (def.cls == NodeDefClass::Texture) {
					const int32_t file = InputIndex(n, "file");
					if (file >= 0 && !n.in[file].ref.connected && n.in[file].ref.lit.neutral && n.in[file].ref.lit.cls == LitClass::Static && !n.out.empty()) {
						const std::array<double, 4> t = n.in[file].ref.lit.neutralTexel;
						Value v = Value::Of(n.out[0].base);
						for (uint32_t c = 0; c < v.Components() && c < 4; ++c) {
							v.f[c] = t[c];
						}
						if ((v.type == BaseType::Color3 || v.type == BaseType::Color4) && !IsIdentityColorSpace(n.colorSpace)) {
							const std::array<double, 3> rgb = DecodeToWorking(n.colorSpace, {v.f[0], v.f[1], v.f[2]});
							v.f[0] = rgb[0], v.f[1] = rgb[1], v.f[2] = rgb[2];
						}
						WLit lit;
						lit.value = v;
						MakeConstant(i, std::move(lit));
						++stats.folded;
					}
					return;
				}
				if (op == Op::BrFoldIndex) {
					return; // never folded: its value is the loop's
				}
				if (IsBrFoldCombineOp(op)) {
					SimplifyFold(i);
					return;
				}
				if (def.cls != NodeDefClass::Primitive || op == Op::Constant) {
					return;
				}
				// A value mix at an exact endpoint that drops a fetch, a closure or a custom node.
				if (op == Op::Mix && !weightRead) {
					const int32_t bg = InputIndex(n, "bg"), fg = InputIndex(n, "fg"), m = InputIndex(n, "mix");
					if (bg >= 0 && fg >= 0 && m >= 0) {
						WLit *w = LiteralBehind(n.in[m]);
						if (EndpointEligible(w) && (IsExactly(w->value, 0.0) || IsExactly(w->value, 1.0))) {
							const bool one = IsExactly(w->value, 1.0);
							const WRef keep = n.in[one ? fg : bg].ref;
							if (w->cls == LitClass::Static || isCostly(n.in[one ? bg : fg].ref)) {
								MakeStatic(w);
								AliasTo(i, keep);
								return;
							}
						}
					}
				}
				// A conditional whose selectors are literals: static when an unselected side is costly (rule 7).
				if ((op == Op::Ifgreater || op == Op::Ifgreatereq || op == Op::Ifequal) && !weightRead) {
					const int32_t v1 = InputIndex(n, "value1"), v2 = InputIndex(n, "value2"), in1 = InputIndex(n, "in1"), in2 = InputIndex(n, "in2");
					if (v1 >= 0 && v2 >= 0 && in1 >= 0 && in2 >= 0) {
						WLit *a = LiteralBehind(n.in[v1]);
						WLit *b = LiteralBehind(n.in[v2]);
						if (EndpointEligible(a) && EndpointEligible(b)) {
							if (std::optional<bool> first = SelectsFirst(def, n, v1, v2, in1, in2, a->value, b->value)) {
								const int32_t keep = *first ? in1 : in2, drop = *first ? in2 : in1;
								if ((a->cls == LitClass::Static && b->cls == LitClass::Static) || isCostly(n.in[drop].ref)) {
									MakeStatic(a);
									MakeStatic(b);
									AliasTo(i, n.in[keep].ref);
									return;
								}
							}
						}
					}
				}
				// Constant folding: every input static.
				if (op == Op::Transformpoint || op == Op::Transformvector || op == Op::Transformnormal || op == Op::Dot || n.out.size() != 1) {
					return;
				}
				std::vector<Value> values;
				for (WIn &in : n.in) {
					WLit *l = LiteralBehind(in);
					if (!l || l->cls != LitClass::Static) {
						return;
					}
					values.push_back(l->value);
				}
				std::string error;
				const std::optional<std::vector<Value>> r = EvaluateValueNode(n.def, values, nullptr, error);
				if (r && r->size() == 1 && (*r)[0].type == n.out[0].base) {
					WLit lit;
					lit.value = (*r)[0];
					MakeConstant(i, std::move(lit));
					++stats.folded;
				}
			}

			// A fold over a count that is statically 0 (an unbound list, a max of 0) is its default and 0 (key or weight). A parameter
			// fold with an empty default keeps its loop: its structure is the body's closure at weight 0.
			void SimplifyFold(uint32_t i) {
				const WNode &n = nodes[i];
				const int32_t index = InputIndex(n, "index"), def = InputIndex(n, "default");
				if (index < 0 || def < 0 || !n.in[index].ref.connected || n.in[index].ref.node >= nodes.size()) {
					return;
				}
				WNode &counter = nodes[n.in[index].ref.node];
				const int32_t count = InputIndex(counter, "count"), max = InputIndex(counter, "max");
				if (count < 0 || max < 0) {
					return;
				}
				const WLit *c = LiteralBehind(counter.in[count]);
				const WLit *m = LiteralBehind(counter.in[max]);
				const bool none = (c && c->cls == LitClass::Static && c->value.i <= 0) || (m && m->value.i <= 0);
				if (!none) {
					return;
				}
				if (OpOf(n) == Op::BrFoldMix && n.in[def].ref.IsEmptySurface()) {
					return;
				}
				WRef out = n.in[def].ref;
				const BaseType outType = n.out[0].base;
				const std::string name = n.name;
				const uint64_t uid = n.uid;
				const size_t outputs = n.out.size();
				if (!out.connected && !out.IsEmptySurface()) {
					out = ConstantRef(out.lit, outType, name + ".default", Hasher(uid).U(0xd0).Get());
				}
				std::vector<WRef> alias{out};
				if (outputs > 1) {
					WLit zero;
					zero.value = Value::Float(0.0);
					alias.push_back(ConstantRef(std::move(zero), BaseType::Float, name + ".none", Hasher(uid).U(0xd1).Get()));
				}
				nodes[i].alias = std::move(alias);
				++stats.folded;
			}

			// Which branch a conditional takes for the given selector values, found by evaluating it on marker branches.
			static std::optional<bool> SelectsFirst(const NodeDef &def, const WNode &n, int32_t v1, int32_t v2, int32_t in1, int32_t in2, const Value &a,
													const Value &b) {
				const BaseType t = n.in[in1].type;
				Value m1, m2;
				if (IsFloatValued(t)) {
					m1 = Value::Splat(t, 1.0);
					m2 = Value::Splat(t, 2.0);
				} else if (t == BaseType::Integer) {
					m1 = Value::Integer(1);
					m2 = Value::Integer(2);
				} else if (t == BaseType::Boolean) {
					m1 = Value::Boolean(true);
					m2 = Value::Boolean(false);
				} else {
					return std::nullopt;
				}
				std::vector<Value> values(n.in.size());
				for (size_t k = 0; k < n.in.size(); ++k) {
					values[k] = Value::Of(n.in[k].type);
				}
				values[v1] = a;
				values[v2] = b;
				values[in1] = m1;
				values[in2] = m2;
				std::string error;
				const std::optional<std::vector<Value>> r = EvaluateValueNode(n.def, values, nullptr, error);
				if (!r || r->empty()) {
					return std::nullopt;
				}
				(void)def;
				if ((*r)[0] == m1) {
					return true;
				}
				if ((*r)[0] == m2) {
					return false;
				}
				return std::nullopt;
			}

			// --- Outputs ---

			void CollectOutputs(const std::vector<std::vector<WRef>> &rootRefs) {
				const MaterialOutputs &o = g.outputs;
				const auto ref = [&](std::string name, Port p) {
					WOut out;
					out.name = std::move(name);
					if (p.Valid() && p.node < rootRefs.size() && p.output < rootRefs[p.node].size()) {
						out.set = true;
						out.ref = rootRefs[p.node][p.output];
					}
					outputs.push_back(std::move(out));
				};
				ref("surface", o.surface);
				ref("coverage", o.coverage);
				ref("alpha_cutoff", o.alphaCutoff);
				ref("displacement", o.displacement);
				ref("occlusion", o.occlusion);
				std::vector<BlendExport> blend = o.blend;
				std::stable_sort(blend.begin(), blend.end(), [](const BlendExport &a, const BlendExport &b) { return a.name < b.name; });
				for (const BlendExport &e : blend) {
					ref("blend." + e.name, e.port);
				}
			}
		};

		// --- Graph walks over the work graph -----------------------------------------------------------------------------------

		// Post-order from the outputs (inputs before their readers): the live nodes.
		std::vector<uint32_t> PostOrder(const std::vector<WNode> &nodes, const std::vector<WOut> &outputs) {
			std::vector<uint8_t> state(nodes.size(), 0);
			std::vector<uint32_t> order;
			std::vector<std::pair<uint32_t, size_t>> stack;
			const auto visit = [&](uint32_t root) {
				if (root >= nodes.size() || state[root]) {
					return;
				}
				stack.push_back({root, 0});
				state[root] = 1;
				while (!stack.empty()) {
					auto &[n, k] = stack.back();
					if (k < nodes[n].in.size()) {
						const WRef &r = nodes[n].in[k++].ref;
						if (r.connected && r.node < nodes.size() && !state[r.node]) {
							state[r.node] = 1;
							stack.push_back({r.node, 0});
						}
						continue;
					}
					order.push_back(n);
					state[n] = 2;
					stack.pop_back();
				}
			};
			for (const WOut &o : outputs) {
				if (o.set && o.ref.connected) {
					visit(o.ref.node);
				}
			}
			return order;
		}

		// --- Program construction ----------------------------------------------------------------------------------------------

		struct Emitted {
			std::shared_ptr<Program> program;
			Instance instance;
			uint64_t structure = 0;
			std::vector<uint64_t> roleTokens; // per role: the token of its first file literal
		};

		// A closure's extensions in the canonical graph (MaterialGraph.h ClosureExtensions), with a warning naming each extension
		// node a closure cannot take.
		ExtensionKindList ResolveClosureExtensions(const MaterialGraph &cg, ClosureKind kind, bool glint, const std::vector<std::pair<ExtensionKind, NodeId>> &pending,
												   NodeId closure, std::vector<Diagnostic> &diagnostics) {
			std::vector<ExtensionKind> applied;
			for (const auto &[e, node] : pending) {
				applied.push_back(e);
			}
			std::vector<uint32_t> skipped;
			const ExtensionKindList list = ClosureExtensions(kind, glint, applied, &skipped);
			for (uint32_t k : skipped) {
				Diagnostic d;
				d.severity = Severity::Warning;
				d.code = DiagnosticCode::Extension;
				d.node = pending[k].second;
				d.nodeName = cg.body.nodes[pending[k].second].name;
				d.message = "closure " + std::to_string(closure) + " (" + cg.body.nodes[closure].name + ") cannot take this extension (" +
							(kind == ClosureKind::Fuzz ? std::string("no specular lobe") : std::string("it already has two, or one of this kind")) + "): skipped";
				diagnostics.push_back(std::move(d));
			}
			return list;
		}

		struct CanonicalBuilder {
			Front &f;
			const ProviderRegistry &registry;
			std::vector<uint32_t> order;				   // canonical order of work nodes
			std::vector<uint32_t> index;				   // work node -> canonical id
			std::vector<std::vector<uint32_t>> inputOrder; // per work node: its inputs in emission order

			CanonicalBuilder(Front &front, const ProviderRegistry &r) : f(front), registry(r) {}

			// Pins, CSE, substitution, canonical order.
			void Canonicalize() {
				std::vector<WNode> &nodes = f.nodes;
				// Pins: nodes a surface weight reads directly keep their own identity.
				std::vector<uint32_t> live = PostOrder(nodes, f.outputs);
				std::vector<bool> pinned(nodes.size(), false);
				for (uint32_t n : live) {
					for (const WIn &in : nodes[n].in) {
						if (in.ref.connected && IsWeightInput(nodes[n].cls, in.name)) {
							pinned[in.ref.node] = true;
						}
					}
				}
				// CSE in post-order.
				std::vector<uint32_t> rep(nodes.size());
				for (uint32_t i = 0; i < rep.size(); ++i) {
					rep[i] = i;
				}
				std::unordered_map<std::string, uint32_t> seen;
				for (uint32_t n : live) {
					WNode &node = nodes[n];
					for (WIn &in : node.in) {
						if (in.ref.connected) {
							in.ref.node = rep[in.ref.node];
						}
					}
					const std::string key = CseKey(node, pinned[n]);
					const auto [it, inserted] = seen.emplace(key, n);
					if (!inserted) {
						rep[n] = it->second;
						++f.stats.merged;
					}
				}
				for (WOut &o : f.outputs) {
					if (o.set && o.ref.connected) {
						o.ref.node = rep[o.ref.node];
					}
				}
				// Constant substitution.
				live = PostOrder(nodes, f.outputs);
				std::vector<uint32_t> uses(nodes.size(), 0), weightUses(nodes.size(), 0);
				for (uint32_t n : live) {
					for (const WIn &in : nodes[n].in) {
						if (in.ref.connected) {
							++uses[in.ref.node];
							if (IsWeightInput(nodes[n].cls, in.name)) {
								++weightUses[in.ref.node];
							}
						}
					}
				}
				for (const WOut &o : f.outputs) {
					if (o.set && o.ref.connected) {
						++uses[o.ref.node];
					}
				}
				for (uint32_t n : live) {
					for (WIn &in : nodes[n].in) {
						if (!in.ref.connected || !IsConstantNode(nodes[in.ref.node])) {
							continue;
						}
						const uint32_t c = in.ref.node;
						const WLit &lit = nodes[c].in[0].ref.lit;
						const bool weight = IsWeightInput(nodes[n].cls, in.name);
						const bool substitute =
							uses[c] == 1 || lit.cls == LitClass::Binding || (lit.cls == LitClass::Static && (!weight || weightUses[c] <= 1));
						if (substitute) {
							in.ref = WRef::Literal(lit);
						}
					}
				}
				live = PostOrder(nodes, f.outputs);
				Order(live);
			}

			std::string CseKey(const WNode &n, bool pinned) const {
				KeyWriter k;
				k.U(static_cast<uint64_t>(n.cls));
				k.U(n.def);
				k.U(static_cast<uint64_t>(n.colorSpace));
				k.U(n.branch ? 1 : 0);
				if (n.cls == NodeClass::External && n.decl < f.g.externals.size()) {
					const ExternalDecl &e = f.g.externals[n.decl];
					k.Str(e.name);
					k.U(static_cast<uint64_t>(e.type.base) | (static_cast<uint64_t>(e.type.space) << 8) | (static_cast<uint64_t>(e.origin) << 16) |
						(static_cast<uint64_t>(e.missing) << 24) | (static_cast<uint64_t>(e.colorSpace) << 32));
					if (n.decl < f.link.bindings.size()) {
						const Binding &b = f.link.bindings[n.decl];
						for (BindingState st : b.slice) {
							k.U(static_cast<uint64_t>(st));
						}
						k.U(b.marker ? 1 : 0);
					}
				}
				if (pinned || (n.cls == NodeClass::Custom && !f.g.customDefs[n.def].pure)) {
					k.U(n.uid); // a mask keeps its identity; an impure node is never shared
				}
				bool ignoreDefault = false;
				if (IsTextureNode(n)) {
					// The default reaches a sample only with constant addressing (outside [0, 1]); a binding always binds a
					// texture, so samples of one texture at one coordinate merge whatever their defaults.
					const int32_t u = InputIndex(n, "uaddressmode"), v = InputIndex(n, "vaddressmode");
					const auto constant = [&](int32_t idx) { return idx >= 0 && !n.in[idx].ref.connected && n.in[idx].ref.lit.value.s == "constant"; };
					ignoreDefault = !constant(u) && !constant(v);
				}
				std::vector<std::string> operands;
				for (const WIn &in : n.in) {
					KeyWriter o;
					if (ignoreDefault && in.name == "default" && !in.ref.connected) {
						o.U(0xdef);
					} else if (in.ref.connected) {
						o.U(1);
						o.U(in.ref.node);
						o.U(in.ref.output);
					} else {
						const WLit &l = in.ref.lit;
						o.U(2 + static_cast<uint64_t>(l.cls));
						if (l.cls == LitClass::Slot || l.neutral) {
							o.U(l.token);
						} else {
							o.Val(l.value);
						}
					}
					operands.push_back(o.Take());
				}
				if (IsCommutative(n)) {
					std::sort(operands.begin(), operands.end());
				}
				for (const std::string &o : operands) {
					k.Str(o);
				}
				return k.Take();
			}

			// --- Structural hashes and the canonical order ---

			std::vector<uint64_t> down, up;

			uint64_t LiteralStructure(const WLit &l) const {
				Hasher h(0x11);
				h.U(static_cast<uint64_t>(l.cls));
				h.U(static_cast<uint64_t>(l.value.type));
				if (l.cls == LitClass::Static) {
					h.Val(l.value);
					h.U(l.neutral ? 1 : 0);
				}
				// A binding's neutral flag (a family's placeholder texture) is binding data, not structure: the maximal program must
				// order its nodes, and so number its roles, the same whichever optional textures the member that built it binds.
				return h.Get();
			}

			uint64_t NodeStructure(const WNode &n) const {
				Hasher h(0x22);
				h.U(static_cast<uint64_t>(n.cls));
				switch (n.cls) {
				case NodeClass::Closure: {
					const KindSchema &s = GetKindSchema(n.def);
					h.Str(s.node).U(s.version);
					break;
				}
				case NodeClass::Extension: {
					const ExtensionSchema &s = GetExtensionSchema(n.def);
					h.Str(s.node).U(s.version).U(static_cast<uint64_t>(s.kind));
					break;
				}
				case NodeClass::Custom: {
					const CustomNodeDef &c = f.g.customDefs[n.def];
					h.Str(c.name).U(c.version);
					HashSurfaceShape(h, c.surface);
					break;
				}
				default: {
					const NodeDef &d = GetNodeDef(n.def);
					h.Str(d.name).Str(d.version);
					break;
				}
				}
				h.U(static_cast<uint64_t>(n.colorSpace)).U(n.branch ? 1 : 0);
				if (n.cls == NodeClass::External && n.decl < f.g.externals.size()) {
					const ExternalDecl &e = f.g.externals[n.decl];
					h.Str(e.name).U(static_cast<uint64_t>(e.type.base)).U(static_cast<uint64_t>(e.type.space)).U(static_cast<uint64_t>(e.origin));
					h.U(static_cast<uint64_t>(e.missing));
				}
				return h.Get();
			}

			uint64_t OperandDown(const WIn &in) const {
				if (in.ref.connected) {
					return Hasher(0x33).U(down[in.ref.node]).U(in.ref.output).Get();
				}
				return LiteralStructure(in.ref.lit);
			}
			uint64_t OperandUp(const WIn &in) const { return in.ref.connected ? Hasher(0x44).U(up[in.ref.node]).U(in.ref.output).Get() : 0; }

			void Order(const std::vector<uint32_t> &live) {
				const std::vector<WNode> &nodes = f.nodes;
				down.assign(nodes.size(), 0);
				up.assign(nodes.size(), 0);
				for (uint32_t n : live) {
					const WNode &node = nodes[n];
					Hasher h(NodeStructure(node));
					std::vector<uint64_t> operands;
					for (const WIn &in : node.in) {
						operands.push_back(OperandDown(in));
					}
					if (IsCommutative(node)) {
						std::sort(operands.begin(), operands.end());
					}
					for (uint64_t o : operands) {
						h.U(o);
					}
					down[n] = h.Get();
				}
				std::vector<std::vector<uint64_t>> contributions(nodes.size());
				for (const WOut &o : f.outputs) {
					if (o.set && o.ref.connected) {
						contributions[o.ref.node].push_back(Hasher(0x55).Str(o.name).U(o.ref.output).Get());
					}
				}
				for (size_t i = live.size(); i-- > 0;) {
					const uint32_t n = live[i];
					std::vector<uint64_t> &c = contributions[n];
					std::sort(c.begin(), c.end());
					Hasher h(0x66);
					for (uint64_t x : c) {
						h.U(x);
					}
					up[n] = h.Get();
					const bool commutative = IsCommutative(nodes[n]);
					for (uint32_t k = 0; k < nodes[n].in.size(); ++k) {
						const WRef &r = nodes[n].in[k].ref;
						if (r.connected) {
							contributions[r.node].push_back(Hasher(0x77).U(down[n]).U(up[n]).U(commutative ? 0xC0u : k).U(r.output).Get());
						}
					}
				}
				// Emission order of each node's inputs: commutative operands by (down, up).
				inputOrder.assign(nodes.size(), {});
				for (uint32_t n : live) {
					std::vector<uint32_t> &io = inputOrder[n];
					for (uint32_t k = 0; k < nodes[n].in.size(); ++k) {
						io.push_back(k);
					}
					if (IsCommutative(nodes[n])) {
						const auto key = [&](uint32_t k) { return std::make_pair(OperandDown(nodes[n].in[k]), OperandUp(nodes[n].in[k])); };
						if (key(1) < key(0)) {
							std::swap(io[0], io[1]);
						}
					}
				}
				// Canonical post-order from the outputs.
				index.assign(nodes.size(), kInvalid);
				std::vector<uint8_t> state(nodes.size(), 0);
				std::vector<std::pair<uint32_t, size_t>> stack;
				const auto visit = [&](uint32_t root) {
					if (state[root]) {
						return;
					}
					stack.push_back({root, 0});
					state[root] = 1;
					while (!stack.empty()) {
						auto &[n, k] = stack.back();
						if (k < inputOrder[n].size()) {
							const WRef &r = nodes[n].in[inputOrder[n][k++]].ref;
							if (r.connected && !state[r.node]) {
								state[r.node] = 1;
								stack.push_back({r.node, 0});
							}
							continue;
						}
						index[n] = static_cast<uint32_t>(order.size());
						order.push_back(n);
						stack.pop_back();
					}
				};
				// The displacement output first (OP6.4): its slice's nodes, constant slots and texture roles take the lowest indices,
				// so two programs with the same displacement subgraph generate the same EvaluateDisplacement text whatever their
				// other outputs read, and share one displacement case (GeneratedProgram::displacementKey). The order of the rest
				// is unchanged, and so is a program without displacement.
				for (const WOut &o : f.outputs) {
					if (o.set && o.ref.connected && o.name == "displacement") {
						visit(o.ref.node);
					}
				}
				for (const WOut &o : f.outputs) {
					if (o.set && o.ref.connected) {
						visit(o.ref.node);
					}
				}
			}

			// --- Emission ---

			Emitted Emit() {
				Emitted e;
				auto program = std::make_shared<Program>();
				Program &p = *program;
				MaterialGraph &cg = p.canonical;
				cg.name = f.g.name;
				cg.customDefs = f.g.customDefs;
				const std::vector<WNode> &nodes = f.nodes;

				std::unordered_map<uint64_t, uint32_t> slotOfToken;
				std::vector<ConstantSlot> slots;
				std::vector<Value> slotValues;
				std::map<std::string, uint32_t> roleOfKey;
				std::vector<RoleBinding> bindings;
				std::vector<uint32_t> literalRole; // per canonical literal: its role, or kInvalid
				std::vector<uint32_t> literalSlot; // per canonical literal: its slot, or kInvalid

				const auto addRole = [&](const std::string &key, RoleBinding binding, uint64_t token) {
					const auto [it, inserted] = roleOfKey.emplace(key, static_cast<uint32_t>(p.roles.size()));
					if (inserted) {
						BindingRole role;
						role.type = BaseType::Filename;
						p.roles.push_back(role);
						bindings.push_back(std::move(binding));
						e.roleTokens.push_back(token);
					}
					return it->second;
				};

				for (uint32_t cid = 0; cid < order.size(); ++cid) {
					const WNode &w = nodes[order[cid]];
					Node n;
					n.cls = w.cls;
					n.def = w.def;
					n.name = w.name;
					n.colorSpace = w.colorSpace;
					n.branch = w.branch;
					n.firstInput = static_cast<uint32_t>(cg.body.inputs.size());
					n.inputCount = static_cast<uint32_t>(w.in.size());
					n.firstOutput = static_cast<uint32_t>(cg.body.outputTypes.size());
					n.outputCount = static_cast<uint32_t>(w.out.size());
					// Texture nodes: their binding role (file and sampler state).
					uint32_t role = kInvalid;
					if (IsTextureNode(w)) {
						const auto lit = [&](std::string_view name) -> const WLit * {
							const int32_t k = InputIndex(w, name);
							return k >= 0 && !w.in[k].ref.connected ? &w.in[k].ref.lit : nullptr;
						};
						const WLit *file = lit("file");
						if (file && file->cls == LitClass::Binding) {
							RoleBinding b;
							b.file = file->value.s;
							b.neutral = file->neutral;
							b.neutralTexel = file->neutralTexel;
							std::string key = "T|" + b.file;
							for (const char *s : {"uaddressmode", "vaddressmode", "filtertype"}) {
								const WLit *l = lit(s);
								const std::string v = l ? l->value.s : std::string();
								key += "|" + v;
								if (std::string_view(s) == "uaddressmode") {
									b.uaddressmode = v;
								} else if (std::string_view(s) == "vaddressmode") {
									b.vaddressmode = v;
								} else {
									b.filtertype = v;
								}
							}
							// A role is a texture view: the decode (colour space) is part of it, so one file read raw and as sRGB is two roles.
							key += "|cs" + std::to_string(static_cast<uint32_t>(w.colorSpace));
							if (file->neutral) {
								key += "|neutral" + std::to_string(file->token);
							}
							role = addRole(key, std::move(b), file->token);
						}
					}
					for (uint32_t k : inputOrder[order[cid]]) {
						const WIn &in = w.in[k];
						Input input;
						if (in.ref.connected) {
							input.source = InputSource::Connection;
							input.port = {index[in.ref.node], in.ref.output};
						} else {
							const WLit &l = in.ref.lit;
							input.source = InputSource::Literal;
							input.literal = static_cast<uint32_t>(cg.literals.size());
							literalRole.push_back(kInvalid);
							literalSlot.push_back(kInvalid);
							switch (l.cls) {
							case LitClass::Static:
								cg.literals.push_back(l.value);
								if (IsFloatValued(l.value.type) || l.value.type == BaseType::Integer || l.value.type == BaseType::Boolean) {
									cg.staticLiterals.push_back(input.literal); // so a recompile of the canonical graph keeps it static
								}
								break;
							case LitClass::Slot: {
								Value zero = Value::Of(l.value.type);
								cg.literals.push_back(zero);
								const auto [it, inserted] = slotOfToken.emplace(l.token, static_cast<uint32_t>(slots.size()));
								if (inserted) {
									ConstantSlot s;
									s.name = w.name + "." + in.name;
									s.type = l.value.type;
									s.source = l.token;
									slots.push_back(std::move(s));
									slotValues.push_back(l.value);
								}
								slots[it->second].literals.push_back(input.literal);
								literalSlot.back() = it->second;
								break;
							}
							case LitClass::Binding: {
								Value blank = l.value;
								blank.s.clear();
								cg.literals.push_back(blank);
								RoleUse use;
								use.literal = input.literal;
								uint32_t r = role;
								if (in.name == "uaddressmode") {
									use.field = RoleUse::Field::UAddressMode;
								} else if (in.name == "vaddressmode") {
									use.field = RoleUse::Field::VAddressMode;
								} else if (in.name == "filtertype") {
									use.field = RoleUse::Field::FilterType;
								} else if (r == kInvalid || in.name != "file") {
									// A filename read outside an image's file input (a custom node, a constant): a role of its own.
									RoleBinding b;
									b.file = l.value.s;
									b.neutral = l.neutral;
									b.neutralTexel = l.neutralTexel;
									r = addRole("F|" + l.value.s + (l.neutral ? "|neutral" + std::to_string(l.token) : std::string()), std::move(b), l.token);
								}
								if (r != kInvalid) {
									p.roles[r].uses.push_back(use);
									literalRole.back() = r;
								}
								break;
							}
							}
						}
						cg.body.inputs.push_back(input);
					}
					for (const ValueType &t : w.out) {
						cg.body.outputTypes.push_back(t);
					}
					if (w.cls == NodeClass::External && w.decl < f.g.externals.size()) {
						ExternalDecl d = f.g.externals[w.decl];
						d.function = kInvalid;
						d.node = cid;
						n.external = static_cast<uint32_t>(cg.externals.size());
						cg.externals.push_back(std::move(d));
					}
					cg.body.nodes.push_back(std::move(n));
				}
				// Spaces, as the builder infers them.
				for (NodeId id = 0; id < cg.body.nodes.size(); ++id) {
					std::vector<ValueType> inferred;
					std::string error;
					InferOutputTypes(cg, cg.body, id, inferred, error);
					const Node &n = cg.body.nodes[id];
					for (uint32_t k = 0; k < inferred.size() && k < n.outputCount; ++k) {
						if (inferred[k].base == cg.body.outputTypes[n.firstOutput + k].base) {
							cg.body.outputTypes[n.firstOutput + k] = inferred[k];
						}
					}
				}
				// Outputs.
				const MaterialOutputs &so = f.g.outputs;
				// A specular transmission renders blended (RenderedAlphaMode, D160), as the material's row does.
				const AlphaMode renderedAlphaMode = RenderedAlphaMode(f.g);
				cg.outputs.alphaMode = renderedAlphaMode;
				cg.outputs.twoSided = so.twoSided;
				const auto port = [&](const WOut &o) -> Port {
					if (!o.set || !o.ref.connected || index[o.ref.node] == kInvalid) {
						return {};
					}
					return {index[o.ref.node], o.ref.output};
				};
				for (const WOut &o : f.outputs) {
					if (o.name == "surface") {
						cg.outputs.surface = port(o);
					} else if (o.name == "coverage") {
						cg.outputs.coverage = port(o);
					} else if (o.name == "alpha_cutoff") {
						cg.outputs.alphaCutoff = port(o);
					} else if (o.name == "displacement") {
						cg.outputs.displacement = port(o);
					} else if (o.name == "occlusion") {
						cg.outputs.occlusion = port(o);
					} else if (o.name.rfind("blend.", 0) == 0) {
						cg.outputs.blend.push_back({o.name.substr(6), port(o)});
					}
				}
				p.alphaMode = renderedAlphaMode;
				p.twoSided = so.twoSided;

				// Slices and slot classes.
				const SliceAnalysis slices = AnalyzeSlices(cg);
				const LinkResult link = Link(cg, registry);
				for (NodeId id = 0; id < cg.body.nodes.size(); ++id) {
					const Node &n = cg.body.nodes[id];
					for (uint32_t k = 0; k < n.inputCount; ++k) {
						const Input &in = cg.body.inputs[n.firstInput + k];
						if (in.source != InputSource::Literal) {
							continue;
						}
						if (literalSlot[in.literal] != kInvalid) {
							slots[literalSlot[in.literal]].slices |= slices.nodeSlices[id];
						}
						if (literalRole[in.literal] != kInvalid) {
							p.roles[literalRole[in.literal]].slices |= slices.nodeSlices[id];
						}
					}
				}
				// Material constants.
				{
					ConstantLayout &l = p.layouts[static_cast<uint32_t>(ConstantClass::MaterialConstant)];
					std::vector<BaseType> types;
					for (const ConstantSlot &s : slots) {
						types.push_back(s.type);
					}
					const std::vector<uint32_t> offsets = PackConstantLayout(types, l.size);
					for (size_t s = 0; s < slots.size(); ++s) {
						slots[s].offset = offsets[s];
						slots[s].size = ConstantSlotSize(slots[s].type);
					}
					l.slots = std::move(slots);
				}
				// Per-frame dynamic and per-instance values: bound declarations whose provider has that slot class.
				{
					std::array<std::vector<ConstantSlot>, kConstantClassCount> dynamic;
					std::array<std::set<std::string>, kConstantClassCount> names;
					for (uint32_t d = 0; d < cg.externals.size() && d < link.bindings.size(); ++d) {
						const Binding &b = link.bindings[d];
						if (!b.provider || b.provider->timeDependent || b.provider->slotClass == SlotClass::None) {
							continue;
						}
						const ConstantClass cls = b.provider->slotClass == SlotClass::PerInstance ? ConstantClass::PerInstance : ConstantClass::PerFrameDynamic;
						const ExternalDecl &decl = cg.externals[d];
						const uint32_t c = static_cast<uint32_t>(cls);
						if (!names[c].insert(decl.name).second) {
							for (ConstantSlot &s : dynamic[c]) {
								if (s.name == decl.name) {
									s.slices |= slices.nodeSlices[decl.node];
								}
							}
							continue;
						}
						ConstantSlot s;
						s.name = decl.name;
						s.type = decl.type.base;
						s.slices = slices.nodeSlices[decl.node];
						if (ConstantSlotSize(s.type) == 0) {
							continue;
						}
						dynamic[c].push_back(std::move(s));
					}
					for (uint32_t c = 1; c < kConstantClassCount; ++c) {
						ConstantLayout &l = p.layouts[c];
						std::vector<BaseType> types;
						for (const ConstantSlot &s : dynamic[c]) {
							types.push_back(s.type);
						}
						const std::vector<uint32_t> offsets = PackConstantLayout(types, l.size);
						for (size_t s = 0; s < dynamic[c].size(); ++s) {
							dynamic[c][s].offset = offsets[s];
							dynamic[c][s].size = ConstantSlotSize(dynamic[c][s].type);
						}
						l.slots = std::move(dynamic[c]);
					}
				}

				// The providers the program reads: the canonical graph's link, not the source's (a provider whose reads were folded away,
				// such as a fold's body over an empty list, is not part of the program).
				p.providerVersions = link.boundVersions;
				p.unboundProviders = link.unboundNames;
				p.statistics = f.stats;
				p.statistics.canonicalNodes = static_cast<uint32_t>(cg.body.nodes.size());
				BuildSlices(p, slices, link, literalSlot, literalRole);
				ClassifyCoverage(p, slices, link);
				ShapeSurface(p);
				p.derivatives = AnalyzeDerivatives(cg, &link);

				e.structure = StructureHash(p, link, literalSlot, literalRole);
				e.instance.values = std::move(slotValues);
				e.instance.bindings = std::move(bindings);
				e.program = std::move(program);
				return e;
			}

			// --- Identity ---

			uint64_t StructureHash(const Program &p, const LinkResult &link, const std::vector<uint32_t> &literalSlot,
								   const std::vector<uint32_t> &literalRole) const {
				const MaterialGraph &cg = p.canonical;
				Hasher h(0x5eed);
				h.U(kMaterialCompilerVersion).U(kConstantLayoutVersion).U(slab::kRecordLayoutVersion);
				for (NodeId id = 0; id < cg.body.nodes.size(); ++id) {
					const Node &n = cg.body.nodes[id];
					h.U(0xA0).U(static_cast<uint64_t>(n.cls));
					switch (n.cls) {
					case NodeClass::Closure: {
						const KindSchema &s = GetKindSchema(n.def);
						h.Str(s.node).U(s.version).U(static_cast<uint64_t>(s.kind));
						break;
					}
					case NodeClass::Extension: {
						const ExtensionSchema &s = GetExtensionSchema(n.def);
						h.Str(s.node).U(s.version).U(static_cast<uint64_t>(s.kind));
						break;
					}
					case NodeClass::Custom: {
						const CustomNodeDef &c = cg.customDefs.size() > n.def ? cg.customDefs[n.def] : f.g.customDefs[n.def];
						h.Str(c.name).U(c.version).Str(c.hlslFile).Str(c.hlslFunction).U(c.pure ? 1 : 0).U(static_cast<uint64_t>(c.derivative));
						h.Str(c.derivativeInput).U(c.stages);
						for (const std::string &r : c.requirements) {
							h.Str(r);
						}
						HashSurfaceShape(h, c.surface); // a custom surface node's declared shape (OP7.2) is its record's and fit's
						if (n.def < link.customProviders.size() && link.customProviders[n.def]) {
							h.Str(link.customProviders[n.def]->name).U(link.customProviders[n.def]->version);
						}
						break;
					}
					default: {
						const NodeDef &d = GetNodeDef(n.def);
						h.Str(d.name).Str(d.version);
						break;
					}
					}
					h.U(static_cast<uint64_t>(n.colorSpace)).U(n.branch ? 1 : 0).U(n.outputCount);
					for (uint32_t k = 0; k < n.outputCount; ++k) {
						const ValueType &t = cg.body.outputTypes[n.firstOutput + k];
						h.U(static_cast<uint64_t>(t.base)).U(static_cast<uint64_t>(t.space));
					}
					for (uint32_t k = 0; k < n.inputCount; ++k) {
						const Input &in = cg.body.inputs[n.firstInput + k];
						if (in.source == InputSource::Connection) {
							h.U(1).U(in.port.node).U(in.port.output);
						} else if (literalSlot[in.literal] != kInvalid) {
							h.U(2).U(static_cast<uint64_t>(cg.literals[in.literal].type)).U(literalSlot[in.literal]);
						} else if (literalRole[in.literal] != kInvalid) {
							h.U(3).U(static_cast<uint64_t>(cg.literals[in.literal].type)).U(literalRole[in.literal]);
						} else {
							h.U(4).Val(cg.literals[in.literal]);
						}
					}
					if (n.cls == NodeClass::External && n.external < cg.externals.size()) {
						const ExternalDecl &e = cg.externals[n.external];
						h.Str(e.name).U(static_cast<uint64_t>(e.type.base)).U(static_cast<uint64_t>(e.type.space)).U(static_cast<uint64_t>(e.origin));
						h.U(static_cast<uint64_t>(e.missing)).U(static_cast<uint64_t>(e.colorSpace));
						if (n.external < link.bindings.size()) {
							const Binding &b = link.bindings[n.external];
							for (BindingState s : b.slice) {
								h.U(static_cast<uint64_t>(s));
							}
							h.U(b.marker ? 1 : 0).U(static_cast<uint64_t>(b.sourceColorSpace));
							if (b.provider) {
								h.Str(b.provider->name).U(b.provider->version).U(static_cast<uint64_t>(b.provider->slotClass));
							}
						}
					}
				}
				h.U(p.roles.size());
				for (const BindingRole &r : p.roles) {
					h.U(static_cast<uint64_t>(r.type));
				}
				const MaterialOutputs &o = cg.outputs;
				for (Port port : {o.surface, o.coverage, o.alphaCutoff, o.displacement, o.occlusion}) {
					h.U(port.node).U(port.output);
				}
				h.U(static_cast<uint64_t>(o.alphaMode)).U(o.twoSided ? 1 : 0);
				for (const BlendExport &b : o.blend) {
					h.Str(b.name).U(b.port.node).U(b.port.output);
				}
				for (const auto &[name, version] : p.providerVersions) {
					h.Str(name).U(version);
				}
				return h.Get();
			}

			// --- Slices ---

			std::vector<bool> Cone(const MaterialGraph &cg, Port port) const {
				std::vector<bool> in(cg.body.nodes.size(), false);
				if (!port.Valid() || port.node >= in.size()) {
					return in;
				}
				in[port.node] = true;
				for (size_t i = port.node + 1; i-- > 0;) {
					if (!in[i]) {
						continue;
					}
					for (const Input &x : cg.InputsOf(cg.body, static_cast<NodeId>(i))) {
						if (x.source == InputSource::Connection && x.port.node < in.size()) {
							in[x.port.node] = true;
						}
					}
				}
				return in;
			}

			void BuildSlices(Program &p, const SliceAnalysis &analysis, const LinkResult &link, const std::vector<uint32_t> &literalSlot,
							 const std::vector<uint32_t> &literalRole) const {
				const MaterialGraph &cg = p.canonical;
				const size_t count = cg.body.nodes.size();
				const auto bySlice = [&](uint32_t bit) {
					std::vector<bool> s(count, false);
					for (size_t i = 0; i < count; ++i) {
						s[i] = (analysis.nodeSlices[i] & bit) != 0;
					}
					return s;
				};
				struct Spec {
					SliceOutput output;
					std::string name;
					Slice irSlice;
					std::vector<bool> nodes;
					bool present;
				};
				std::vector<Spec> specs;
				const MaterialOutputs &o = cg.outputs;
				specs.push_back({SliceOutput::Surface, "surface", Slice::Surface, Cone(cg, o.surface), o.surface.Valid()});
				// SurfaceLite: the same graph fitted to one closure (Program::surfaceLite), so it reads what the surface reads.
				specs.push_back({SliceOutput::SurfaceLite, "surfacelite", Slice::Surface, Cone(cg, o.surface), o.surface.Valid()});
				const std::vector<bool> coverage = bySlice(kSliceCoverage);
				specs.push_back({SliceOutput::Coverage, "coverage", Slice::Coverage, coverage,
								 o.alphaMode != AlphaMode::Opaque || std::find(coverage.begin(), coverage.end(), true) != coverage.end()});
				specs.push_back({SliceOutput::Displacement, "displacement", Slice::Displacement, bySlice(kSliceDisplacement), o.displacement.Valid()});
				specs.push_back({SliceOutput::Occlusion, "occlusion", Slice::Surface, Cone(cg, o.occlusion), o.occlusion.Valid()});
				for (const BlendExport &b : o.blend) {
					specs.push_back({SliceOutput::Blend, "blend." + b.name, Slice::Surface, Cone(cg, b.port), b.port.Valid()});
				}
				for (const Spec &spec : specs) {
					ProgramSlice s;
					s.output = spec.output;
					s.name = spec.name;
					s.present = spec.present;
					std::set<std::string> providers, dynamicNames;
					std::set<uint32_t> roles, slotSet;
					for (NodeId id = 0; id < count; ++id) {
						if (!spec.nodes[id]) {
							continue;
						}
						++s.nodes;
						const Node &n = cg.body.nodes[id];
						for (const Input &in : cg.InputsOf(cg.body, id)) {
							if (in.source != InputSource::Literal) {
								continue;
							}
							if (literalSlot[in.literal] != kInvalid) {
								slotSet.insert(literalSlot[in.literal]);
							}
							if (literalRole[in.literal] != kInvalid) {
								roles.insert(literalRole[in.literal]);
							}
						}
						if (n.cls == NodeClass::External && n.external < link.bindings.size()) {
							const Binding &b = link.bindings[n.external];
							const ExternalDecl &decl = cg.externals[n.external];
							const BindingState state = b.State(spec.irSlice);
							if (state == BindingState::Bound && b.provider) {
								s.requirements.Add(b.provider->requirements);
								providers.insert(b.provider->name);
								if (b.provider->slotClass != SlotClass::None && !b.provider->timeDependent) {
									dynamicNames.insert(decl.name);
								}
							} else if (state == BindingState::Deferred) {
								s.requirements.AddStream(decl.name);
							}
						} else if (n.cls == NodeClass::Custom && n.def < cg.customDefs.size()) {
							const CustomNodeDef &def = cg.customDefs[n.def];
							for (const std::string &r : def.requirements) {
								if (const std::optional<uint32_t> bit = ParseRequirement(r)) {
									s.requirements.bits |= *bit;
								}
							}
							if (n.def < link.customProviders.size() && link.customProviders[n.def]) {
								s.requirements.Add(link.customProviders[n.def]->requirements);
								providers.insert(link.customProviders[n.def]->name);
							}
							if (def.derivative == DerivativeRule::Passthrough || def.derivative == DerivativeRule::Provided) {
								s.requirements.bits |= kRequireGradients;
							}
						} else if (n.cls == NodeClass::Value) {
							const NodeDef &def = GetNodeDef(n.def);
							if (def.cls == NodeDefClass::Texture) {
								++s.samples;
								s.requirements.bits |= kRequireGradients;
							} else if (def.op == Op::Splitlr || def.op == Op::Splittb) {
								s.requirements.bits |= kRequireGradients;
							}
						}
					}
					s.providers.assign(providers.begin(), providers.end());
					s.dynamicValues.assign(dynamicNames.begin(), dynamicNames.end());
					s.roles.assign(roles.begin(), roles.end());
					s.slots.assign(slotSet.begin(), slotSet.end());
					p.slices.push_back(std::move(s));
				}
			}

			// --- Coverage class (plan §5.4) ---

			struct Dep {
				bool uniform = false; // constant within a draw: static, material constants, per-frame and per-instance values
				bool affine = false;  // an affine function of one UV set (uniform coefficients)
				int32_t uvSet = -1;
				bool bakeable = false; // a function of UV-space material constants and textures only
				uint32_t classes = 0;  // ConstantClass bits of the uniform values read
				std::string why;	   // why not bakeable
			};

			// The UV set a declaration reads, or -1: uvN by name, or a bound alias (USD's `st`): a host vector2 provider that requires a
			// texcoord. Its set is its stream's (uvN), else 0.
			static int32_t TexcoordSet(const ExternalDecl &decl, const Binding *b) {
				const auto parse = [](const std::string &name) -> int32_t {
					if (name.size() >= 3 && name.rfind("uv", 0) == 0 && std::all_of(name.begin() + 2, name.end(), [](char c) { return c >= '0' && c <= '9'; })) {
						return std::atoi(name.c_str() + 2);
					}
					return -1;
				};
				if (const int32_t set = parse(decl.name); set >= 0) {
					return set;
				}
				if (b && b->provider && b->provider->shape == ProviderShape::Host && b->provider->type.base == BaseType::Vector2 &&
					(b->provider->requirements.bits & kRequireTexcoord) && b->provider->slotClass == SlotClass::None) {
					const std::vector<std::string> &streams = b->provider->requirements.streams;
					if (streams.empty()) {
						return 0;
					}
					return streams.size() == 1 ? parse(streams[0]) : -1;
				}
				return -1;
			}

			static Dep LiteralDep(const Value &v, bool slot) {
				Dep d;
				d.uniform = true;
				d.bakeable = true;
				d.classes = slot ? 1u << static_cast<uint32_t>(ConstantClass::MaterialConstant) : 0u;
				(void)v;
				return d;
			}

			Dep InputDep(const MaterialGraph &cg, const Input &in, std::vector<std::optional<Dep>> &memo, const LinkResult &link,
						 const std::vector<uint32_t> &literalSlot) const {
				if (in.source == InputSource::Literal) {
					return LiteralDep(cg.literals[in.literal], literalSlot.size() > in.literal && literalSlot[in.literal] != kInvalid);
				}
				return NodeDep(cg, in.port.node, memo, link, literalSlot);
			}

			Dep NodeDep(const MaterialGraph &cg, NodeId id, std::vector<std::optional<Dep>> &memo, const LinkResult &link,
						const std::vector<uint32_t> &literalSlot) const {
				if (memo[id]) {
					return *memo[id];
				}
				const Node &n = cg.body.nodes[id];
				const std::span<const Input> inputs = cg.InputsOf(cg.body, id);
				std::vector<Dep> in;
				for (const Input &x : inputs) {
					in.push_back(InputDep(cg, x, memo, link, literalSlot));
				}
				Dep d;
				const auto all = [&](auto pred) { return std::all_of(in.begin(), in.end(), pred); };
				const auto orClasses = [&]() {
					uint32_t c = 0;
					for (const Dep &x : in) {
						c |= x.classes;
					}
					return c;
				};
				const auto firstWhy = [&]() {
					for (const Dep &x : in) {
						if (!x.bakeable) {
							return x.why;
						}
					}
					return std::string();
				};
				switch (n.cls) {
				case NodeClass::External: {
					const ExternalDecl &decl = cg.externals[n.external];
					const Binding *b = n.external < link.bindings.size() ? &link.bindings[n.external] : nullptr;
					const int32_t uvSet = TexcoordSet(decl, b);
					if (uvSet >= 0) {
						d.affine = true;
						d.uvSet = uvSet;
						d.bakeable = true;
					} else if (b && b->provider && b->provider->slotClass != SlotClass::None && !b->provider->timeDependent) {
						d.uniform = true;
						d.classes = 1u << static_cast<uint32_t>(b->provider->slotClass == SlotClass::PerInstance ? ConstantClass::PerInstance
																												 : ConstantClass::PerFrameDynamic);
						d.why = "reads " + decl.name + " (" + (b->provider->slotClass == SlotClass::PerInstance ? "per-instance" : "per-frame") + ")";
					} else {
						d.why = "reads " + decl.name;
					}
					break;
				}
				case NodeClass::Custom: {
					const CustomNodeDef &def = cg.customDefs[n.def];
					d.bakeable = def.pure && def.requirements.empty() && all([](const Dep &x) { return x.bakeable; });
					d.why = d.bakeable ? std::string() : (def.pure && def.requirements.empty() ? firstWhy() : "custom node " + def.name);
					break;
				}
				case NodeClass::Value: {
					const NodeDef &def = GetNodeDef(n.def);
					d.classes = orClasses();
					if (def.cls == NodeDefClass::Texture) {
						d.bakeable = all([](const Dep &x) { return x.bakeable; });
						d.why = firstWhy();
						break;
					}
					if (def.op == Op::Transformpoint || def.op == Op::Transformvector || def.op == Op::Transformnormal) {
						d.why = "a space transform (object matrices)";
						break;
					}
					d.uniform = all([](const Dep &x) { return x.uniform; });
					d.bakeable = all([](const Dep &x) { return x.bakeable; });
					d.why = firstWhy();
					if (d.uniform) {
						break;
					}
					// Affine in one UV set.
					const auto named = [&](std::string_view name) -> const Dep * {
						const uint32_t k = def.InputIndex(name);
						return k < in.size() ? &in[k] : nullptr;
					};
					const auto affineOrUniform = [](const Dep *x) { return x && (x->uniform || x->affine); };
					int32_t uv = -1;
					bool consistent = true;
					for (const Dep &x : in) {
						if (x.affine) {
							consistent = consistent && (uv < 0 || uv == x.uvSet);
							uv = x.uvSet;
						}
					}
					bool affine = false;
					switch (def.op) {
					case Op::Add:
					case Op::Subtract:
					case Op::Combine2:
					case Op::Combine3:
					case Op::Combine4:
					case Op::Extract:
					case Op::Convert:
						affine = all([](const Dep &x) { return x.uniform || x.affine; });
						break;
					case Op::Multiply: {
						const Dep *a = named("in1"), *b = named("in2");
						affine = a && b && ((a->affine && b->uniform) || (a->uniform && b->affine));
						break;
					}
					case Op::Divide: {
						const Dep *a = named("in1"), *b = named("in2");
						affine = a && b && a->affine && b->uniform;
						break;
					}
					case Op::Rotate2d:
						affine = named("in") && named("in")->affine && named("amount") && named("amount")->uniform;
						break;
					case Op::Transformmatrix:
						affine = named("in") && named("in")->affine && named("mat") && named("mat")->uniform;
						break;
					case Op::Ifgreater:
					case Op::Ifgreatereq:
					case Op::Ifequal: {
						const Dep *v1 = named("value1"), *v2 = named("value2");
						affine = v1 && v2 && v1->uniform && v2->uniform && affineOrUniform(named("in1")) && affineOrUniform(named("in2"));
						break;
					}
					default:
						break;
					}
					d.affine = affine && consistent && uv >= 0;
					d.uvSet = d.affine ? uv : -1;
					break;
				}
				default:
					d.why = std::string("a ") + NodeClassName(n.cls) + " node";
					break;
				}
				memo[id] = d;
				return d;
			}

			void ClassifyCoverage(Program &p, const SliceAnalysis &analysis, const LinkResult &link) const {
				const MaterialGraph &cg = p.canonical;
				CoverageInfo &c = p.coverage;
				c = {};
				const MaterialOutputs &o = cg.outputs;
				if (o.alphaMode == AlphaMode::Opaque) {
					c.cls = CoverageClass::Opaque;
					return;
				}
				std::vector<uint32_t> literalSlot(cg.literals.size(), kInvalid);
				for (uint32_t s = 0; s < p.Constants().slots.size(); ++s) {
					for (uint32_t l : p.Constants().slots[s].literals) {
						literalSlot[l] = s;
					}
				}
				std::vector<std::optional<Dep>> memo(cg.body.nodes.size());
				Dep cutoff = LiteralDep({}, false);
				if (o.alphaCutoff.Valid()) {
					cutoff = NodeDep(cg, o.alphaCutoff.node, memo, link, literalSlot);
				}
				const auto staticLiteral = [&](const Input &in, double &v) {
					if (in.source == InputSource::Literal && literalSlot[in.literal] == kInvalid && IsFloatValued(cg.literals[in.literal].type)) {
						v = cg.literals[in.literal].f[0];
						return true;
					}
					return false;
				};
				const auto staticPort = [&](Port port, double &v) {
					const Node &n = cg.body.nodes[port.node];
					if (n.cls == NodeClass::Value && GetNodeDef(n.def).op == Op::Constant) {
						return staticLiteral(cg.InputsOf(cg.body, port.node)[0], v);
					}
					return false;
				};

				// The coverage expression: the coverage output, or the root coverage of the surface.
				Port expression;
				if (o.coverage.Valid()) {
					expression = o.coverage;
				} else {
					// Structural coverage 1: closures, and Mix of full sides. A root Weight(full, w) has coverage w.
					std::function<bool(const Input &)> full = [&](const Input &in) -> bool {
						if (in.source == InputSource::Literal) {
							return false; // the empty surface
						}
						const Node &n = cg.body.nodes[in.port.node];
						const std::span<const Input> x = cg.InputsOf(cg.body, in.port.node);
						switch (n.cls) {
						case NodeClass::Closure:
							return true;
						case NodeClass::Extension:
							return full(x[0]); // an extension does not change coverage
						case NodeClass::Custom:
							// A custom surface node has no coverage slice (OP7.2, LS2 open): coverage 1.
							return n.def < cg.customDefs.size() && cg.customDefs[n.def].IsSurface();
						case NodeClass::Mix: {
							const NodeDef &def = GetNodeDef(n.def);
							return full(x[def.InputIndex("fg")]) && full(x[def.InputIndex("bg")]);
						}
						case NodeClass::Layer:
							return full(x[GetNodeDef(n.def).InputIndex("base")]);
						case NodeClass::Weight: {
							const NodeDef &def = GetNodeDef(n.def);
							double w = 0.0;
							const Input &wi = x[def.InputIndex("weight")];
							const bool one = (staticLiteral(wi, w) || (wi.source == InputSource::Connection && staticPort(wi.port, w))) && w >= 1.0;
							return one && full(x[def.InputIndex("in")]);
						}
						default:
							return false;
						}
					};
					Input root;
					root.source = o.surface.Valid() ? InputSource::Connection : InputSource::Literal;
					root.port = o.surface;
					if (o.surface.Valid() && full(root)) {
						c.cls = CoverageClass::Opaque;
						c.reason = "every closure is fully present";
						return;
					}
					if (o.surface.Valid() && cg.body.nodes[o.surface.node].cls == NodeClass::Weight) {
						const NodeDef &def = GetNodeDef(cg.body.nodes[o.surface.node].def);
						const std::span<const Input> x = cg.InputsOf(cg.body, o.surface.node);
						if (full(x[def.InputIndex("in")])) {
							const Input &wi = x[def.InputIndex("weight")];
							if (wi.source == InputSource::Connection) {
								expression = wi.port;
							} else {
								c.cls = CoverageClass::Canonical;
								c.factor = true;
								c.constantClasses = (literalSlot[wi.literal] != kInvalid ? 1u : 0u) | cutoff.classes;
								c.reason = "a uniform coverage";
								return;
							}
						}
					}
					if (!expression.Valid()) {
						// Several weights: uniform, bakeable or programmable by what the coverage slice reads.
						bool uniform = true, bakeable = true;
						std::string why;
						uint32_t classes = 0;
						for (NodeId id = 0; id < cg.body.nodes.size(); ++id) {
							if (!(analysis.nodeSlices[id] & kSliceCoverage) || o.alphaCutoff.node == id) {
								continue;
							}
							const Node &n = cg.body.nodes[id];
							if (n.cls == NodeClass::Closure || n.cls == NodeClass::Extension || IsSurfaceOperator(n.cls)) {
								continue;
							}
							const Dep d = NodeDep(cg, id, memo, link, literalSlot);
							uniform = uniform && d.uniform;
							bakeable = bakeable && d.bakeable;
							classes |= d.classes;
							if (why.empty() && !d.bakeable) {
								why = d.why;
							}
						}
						if (uniform && cutoff.uniform) {
							c.cls = CoverageClass::Canonical;
							c.factor = true;
							c.constantClasses = classes | cutoff.classes;
							c.reason = "uniform surface weights";
						} else if (bakeable && cutoff.uniform) {
							c.cls = CoverageClass::Bakeable;
							c.reason = "surface weights from UV-space values";
						} else {
							c.cls = CoverageClass::Programmable;
							c.reason = why.empty() ? std::string("the cutoff is not uniform") : why;
						}
						return;
					}
				}

				double constantValue = 0.0;
				if (staticPort(expression, constantValue) && constantValue >= 1.0) {
					c.cls = CoverageClass::Opaque;
					c.reason = "coverage is the constant 1";
					return;
				}
				if (!cutoff.uniform) {
					const Dep e = NodeDep(cg, expression.node, memo, link, literalSlot);
					c.cls = CoverageClass::Programmable;
					c.reason = "the cutoff is not uniform";
					(void)e;
					return;
				}
				// Class 1: [uniform x] channel of image(affine(uv)) [x uniform].
				uint32_t classes = cutoff.classes;
				Port e = expression;
				bool factor = false;
				for (int guard = 0; guard < 16; ++guard) {
					const Node &n = cg.body.nodes[e.node];
					if (n.cls != NodeClass::Value || GetNodeDef(n.def).op != Op::Multiply) {
						break;
					}
					const NodeDef &def = GetNodeDef(n.def);
					const std::span<const Input> x = cg.InputsOf(cg.body, e.node);
					const Input &a = x[def.InputIndex("in1")];
					const Input &b = x[def.InputIndex("in2")];
					const Dep da = InputDep(cg, a, memo, link, literalSlot), db = InputDep(cg, b, memo, link, literalSlot);
					if (da.uniform && b.source == InputSource::Connection && !db.uniform) {
						classes |= da.classes;
						e = b.port;
					} else if (db.uniform && a.source == InputSource::Connection && !da.uniform) {
						classes |= db.classes;
						e = a.port;
					} else {
						break;
					}
					factor = true;
				}
				const Dep whole = NodeDep(cg, expression.node, memo, link, literalSlot);
				if (whole.uniform) {
					c.cls = CoverageClass::Canonical;
					c.factor = true;
					c.constantClasses = whole.classes | cutoff.classes;
					c.reason = "a uniform coverage";
					return;
				}
				uint32_t channel = 0;
				Port image = e;
				{
					const Node &n = cg.body.nodes[e.node];
					if (n.cls == NodeClass::Value && GetNodeDef(n.def).op == Op::Extract) {
						const NodeDef &def = GetNodeDef(n.def);
						const std::span<const Input> x = cg.InputsOf(cg.body, e.node);
						const Input &src = x[def.InputIndex("in")];
						const Input &idx = x[def.InputIndex("index")];
						if (src.source == InputSource::Connection && idx.source == InputSource::Literal && literalSlot[idx.literal] == kInvalid) {
							channel = static_cast<uint32_t>(std::max(0, cg.literals[idx.literal].i));
							image = src.port;
						}
					}
				}
				const Node &in = cg.body.nodes[image.node];
				bool canonical = false;
				if (in.cls == NodeClass::Value && GetNodeDef(in.def).op == Op::Image &&
					(image.node != e.node || cg.body.outputTypes[in.firstOutput].base == BaseType::Float)) {
					const NodeDef &def = GetNodeDef(in.def);
					const std::span<const Input> x = cg.InputsOf(cg.body, image.node);
					const auto addressConstant = [&](std::string_view name) {
						const uint32_t k = def.InputIndex(name);
						return k < x.size() && x[k].source == InputSource::Literal && cg.literals[x[k].literal].s == "constant";
					};
					const Input &file = x[def.InputIndex("file")];
					const Input &uv = x[def.InputIndex("texcoord")];
					const Dep duv = InputDep(cg, uv, memo, link, literalSlot);
					if (file.source == InputSource::Literal && !addressConstant("uaddressmode") && !addressConstant("vaddressmode") && duv.affine) {
						canonical = true;
						c.role = kInvalid;
						for (uint32_t r = 0; r < p.roles.size(); ++r) {
							for (const RoleUse &use : p.roles[r].uses) {
								if (use.literal == file.literal) {
									c.role = r;
								}
							}
						}
						c.channel = channel;
						c.uvSet = static_cast<uint32_t>(duv.uvSet);
						c.transformed = !(uv.source == InputSource::Connection && cg.body.nodes[uv.port.node].cls == NodeClass::External);
						c.factor = factor;
						c.constantClasses = classes | duv.classes;
					}
				}
				if (canonical) {
					c.cls = CoverageClass::Canonical;
					c.reason.clear();
					return;
				}
				if (whole.bakeable) {
					c.cls = CoverageClass::Bakeable;
					c.reason = "not one texture channel times a factor at an affine UV";
					return;
				}
				c.cls = CoverageClass::Programmable;
				c.reason = whole.why.empty() ? std::string("not UV-space") : whole.why;
			}

			// --- Surface shape (Materials_Storage_Layout.md §7) ---

			void ShapeSurface(Program &p) const {
				const MaterialGraph &cg = p.canonical;
				SurfaceShape &s = p.surface;
				s = {};
				std::set<std::pair<uint64_t, uint64_t>> normals;
				uint32_t payload = 0;
				bool f90Connected = false;
				uint32_t slabs = 0;
				// A closure's extensions (OP8.1): its glint first, then the extension nodes above it, inner to outer
				// (ResolveClosureExtensions), counted into the shape's extension totals. Any extension that is not a glint, or a
				// closure with two, makes the record's extension table.
				const auto extend = [&](ClosureKind kind, bool hasGlint, const std::vector<std::pair<ExtensionKind, NodeId>> &pending, NodeId closure) {
					const ExtensionKindList list = ResolveClosureExtensions(cg, kind, hasGlint, pending, closure, f.diagnostics);
					for (ExtensionKind e : list) {
						s.glints += e == ExtensionKind::Glint ? 1 : 0;
						++s.extensions;
						s.extensionUnits += RecordExtensionWords(e) / 4u;
						s.extensionTable = s.extensionTable || e != ExtensionKind::Glint;
					}
					s.extensionTable = s.extensionTable || list.Size() > 1;
				};
				using Pending = std::vector<std::pair<ExtensionKind, NodeId>>;
				std::function<void(Port, bool, const Pending &)> walk = [&](Port port, bool inTop, const Pending &pending) {
					if (!port.Valid() || port.node >= cg.body.nodes.size()) {
						return;
					}
					const Node &n = cg.body.nodes[port.node];
					const std::span<const Input> x = cg.InputsOf(cg.body, port.node);
					const auto operand = [&](std::string_view name, bool top) {
						const uint32_t k = GetNodeDef(n.def).InputIndex(name);
						if (k < x.size() && x[k].source == InputSource::Connection) {
							walk(x[k].port, top, pending);
						}
					};
					switch (n.cls) {
					case NodeClass::Closure: {
						const KindSchema &schema = GetKindSchema(n.def);
						++s.closures;
						s.covers += inTop ? 1 : 0;
						const uint32_t kind = static_cast<uint32_t>(schema.kind);
						s.kinds |= kind < 32 ? 1u << kind : 0u;
						if (schema.kind == ClosureKind::Slab) {
							payload += kRecordSlabWords * 4;
							++slabs;
						} else if (schema.kind == ClosureKind::Fuzz) {
							payload += kRecordFuzzWords * 4;
						} else {
							payload += RecordClosureWords(schema.kind) * 4;
						}
						bool hasGlint = false;
						for (uint32_t k = 0; k < schema.inputs.size() && k < x.size(); ++k) {
							const KindSchemaInput &si = schema.inputs[k];
							if (si.role == KindInputRole::Glint && x[k].source == InputSource::Literal && cg.literals[x[k].literal].b) {
								hasGlint = true;
							}
							// F90 is free unless it is the literal 1 (the default), which is derived as saturate(50 F0).
							if (si.role == KindInputRole::F90) {
								const bool derived = x[k].source == InputSource::Literal && cg.literals[x[k].literal].Components() >= 3 &&
									cg.literals[x[k].literal].f[0] == 1.0 && cg.literals[x[k].literal].f[1] == 1.0 && cg.literals[x[k].literal].f[2] == 1.0;
								f90Connected |= !derived;
							}
							if (si.role == KindInputRole::Normal) {
								normals.insert(x[k].source == InputSource::Connection ? std::make_pair(uint64_t(x[k].port.node), uint64_t(x[k].port.output))
																					  : std::make_pair(uint64_t(0xffffffffu) + x[k].literal, uint64_t(0)));
							}
						}
						extend(schema.kind, hasGlint, pending, port.node);
						break;
					}
					case NodeClass::Extension: {
						// Seen outer first: an inner extension goes before it on the closure.
						Pending inner = pending;
						inner.insert(inner.begin(), {GetExtensionSchema(n.def).kind, port.node});
						if (!x.empty() && x[0].source == InputSource::Connection) {
							walk(x[0].port, inTop, inner);
						}
						break;
					}
					case NodeClass::Mix:
						++s.mixes;
						operand("bg", inTop);
						operand("fg", inTop);
						break;
					case NodeClass::Weight:
						operand("in", inTop);
						break;
					case NodeClass::Layer:
						++s.layers;
						operand("top", true);
						operand("base", inTop);
						break;
					case NodeClass::Custom:
						// A custom surface node: its declared shape (OP7.2; validation admits one Slab, with or without a glint, W28).
						if (n.def < cg.customDefs.size()) {
							for (const DeclaredClosure &c : cg.customDefs[n.def].surface.closures) {
								++s.closures;
								s.covers += inTop ? 1 : 0;
								const uint32_t kind = static_cast<uint32_t>(c.kind);
								s.kinds |= kind < 32 ? 1u << kind : 0u;
								payload += RecordClosureWords(c.kind) * 4;
								extend(c.kind, c.glint, pending, port.node);
								// Its own normal (an extra basis) and an F90 of its own: never the simple pixel.
								normals.insert({0xFFFF0000ull + port.node, 2});
								f90Connected = true;
							}
						}
						++s.customSurfaces;
						break;
					default:
						// A field surface (an external value): one closure, a Slab.
						++s.closures;
						++s.fieldSurfaces;
						s.covers += inTop ? 1 : 0;
						s.kinds |= 1u;
						payload += kRecordSlabWords * 4;
						extend(ClosureKind::Slab, false, pending, port.node);
						break;
					}
				};
				walk(cg.outputs.surface, false, {});
				s.extraBases = normals.size() > 1 ? static_cast<uint32_t>(normals.size() - 1) : 0u;
				s.maySimple = s.closures == 1 && slabs == 1 && s.extensions == 0 && !f90Connected;
				s.recordBytes = s.closures == 0 ? 0u
												: 4u * s.closures + payload + 4u * kRecordBasisWords * s.extraBases + 16u * s.extensionUnits +
													  (s.extensionTable ? 4u * kRecordExtensionTableWords : 0u);
				s.exceedsRecord = s.closures > kRecordMaxClosures || s.extraBases > kRecordMaxExtraBases || s.extensions > kRecordMaxExtensions;
			}
		};

		// --- Compile ------------------------------------------------------------------------------------------------------------

		struct FrontResult {
			Emitted emitted;
			std::vector<Diagnostic> diagnostics;
			std::vector<std::string> functions; // inlined, name@version
		};

		FrontResult RunFront(const MaterialGraph &graph, const LinkResult &link, const ProviderRegistry &registry, const FamilyPlan *plan) {
			Front f(graph, link, plan);
			const std::vector<std::vector<WRef>> root = f.Expand(kInvalid, 0x7007, {}, 0);
			f.CollectOutputs(root);
			f.Simplify();
			CanonicalBuilder b(f, registry);
			b.Canonicalize();
			FrontResult r;
			r.emitted = b.Emit();
			r.diagnostics = std::move(f.diagnostics);
			r.functions.assign(f.functions.begin(), f.functions.end());
			return r;
		}

		void HashOverlayShapes(Hasher &h, const std::vector<OverlayShape> &overlays) {
			h.U(overlays.size());
			for (const OverlayShape &o : overlays) {
				h.Str(o.name).U(static_cast<uint64_t>(o.op)).U(o.shape.closures.size()).U(o.shape.splits.size());
				for (const NormalFormSplit &sp : o.shape.splits) {
					h.U(static_cast<uint64_t>(sp.kind));
				}
				for (const NormalFormClosure &c : o.shape.closures) {
					h.U(static_cast<uint64_t>(c.parameters.kind)).U(c.parameters.hasMedium ? 1 : 0).U(c.basis).U(c.extensions.Size());
					for (ExtensionKind kind : c.extensions) {
						h.U(static_cast<uint64_t>(kind));
					}
					h.U(c.path.size());
					for (const NormalFormStep &st : c.path) {
						h.U(st.split).U(st.side);
					}
				}
			}
		}

		uint64_t FinalHash(uint64_t structure, const Program &p, const CompileOptions &options) {
			Hasher h(structure);
			// The fit's presets and the overlay shapes: the plans they give are code the kernel runs (plan §5.1's Fit step).
			h.U(0xF17).U(options.budgets.size());
			for (const BudgetPreset &b : options.budgets) {
				h.Str(b.name).U(b.budget.closures).U(b.budget.covers).U(b.budget.recordBytes);
			}
			HashOverlayShapes(h, options.overlays);
			for (const ConstantLayout &l : p.layouts) {
				h.U(0xB0).U(l.size).U(l.slots.size());
				for (const ConstantSlot &s : l.slots) {
					h.U(s.offset).U(static_cast<uint64_t>(s.type));
				}
			}
			for (const BindingRole &r : p.roles) {
				h.U(r.familyRole);
			}
			if (p.family.valid) {
				h.U(0xFA).U(p.family.id).U(p.family.presentMask);
			}
			return h.Get();
		}

		// The family call: the one root-body call of a spec's function.
		std::optional<FamilyPlan> FindFamily(const MaterialGraph &graph, const CompileOptions &options) {
			for (const FamilySpec &spec : options.families) {
				std::vector<NodeId> calls;
				for (NodeId id = 0; id < graph.body.nodes.size(); ++id) {
					const Node &n = graph.body.nodes[id];
					if (n.cls != NodeClass::Call || n.def >= graph.functions.size()) {
						continue;
					}
					const GraphFunction &f = graph.functions[n.def];
					if ((f.name == spec.function || f.node == spec.function) && f.version == spec.version) {
						calls.push_back(id);
					}
				}
				if (calls.size() != 1) {
					continue;
				}
				FamilyPlan plan;
				plan.spec = &spec;
				plan.call = calls[0];
				const GraphFunction &f = graph.functions[graph.body.nodes[plan.call].def];
				const std::span<const Input> inputs = graph.InputsOf(graph.body, plan.call);
				plan.modes.assign(f.parameters.size(), ArgMode::AsIs);
				plan.optional.assign(f.parameters.size(), -1);
				for (uint32_t o = 0; o < spec.optional.size(); ++o) {
					for (uint32_t k = 0; k < f.parameters.size() && k < inputs.size(); ++k) {
						if (f.parameters[k].name != spec.optional[o].parameter) {
							continue;
						}
						plan.optional[k] = static_cast<int32_t>(o);
						plan.declaredMask |= 1u << o;
						const Input &in = inputs[k];
						bool absent = false;
						if (in.source == InputSource::Literal) {
							const Value &v = graph.literals[in.literal];
							const Value &neutral = spec.optional[o].neutral;
							absent = (v.type == BaseType::Filename || v.type == BaseType::String) ? v.s == neutral.s : v == neutral;
						}
						if (absent) {
							plan.modes[k] = ArgMode::Absent;
						} else {
							plan.presentMask |= 1u << o;
						}
					}
				}
				return plan;
			}
			return std::nullopt;
		}

		// Moves a family member's slots and roles onto the family's maximal layout (Materials_Fit.md §9). False when a slot or
		// role of the member has no counterpart in the maximal program (the layouts would not nest).
		bool ApplyFamilyLayout(Program &child, Instance &childInstance, const std::vector<uint64_t> &childRoleTokens, const Program &maximal,
							   const std::vector<uint64_t> &maximalRoleTokens) {
			const ConstantLayout &ml = maximal.Constants();
			ConstantLayout &cl = child.layouts[0];
			uint32_t end = 0;
			for (ConstantSlot &s : cl.slots) {
				const auto it = std::find_if(ml.slots.begin(), ml.slots.end(), [&](const ConstantSlot &m) { return m.source == s.source && m.type == s.type; });
				if (it == ml.slots.end()) {
					return false;
				}
				s.offset = it->offset;
				end = std::max(end, s.offset + s.size);
			}
			cl.size = (end + 15u) / 16u * 16u;
			for (uint32_t c = 1; c < kConstantClassCount; ++c) {
				ConstantLayout &l = child.layouts[c];
				uint32_t e = 0;
				for (ConstantSlot &s : l.slots) {
					const auto it =
						std::find_if(maximal.layouts[c].slots.begin(), maximal.layouts[c].slots.end(), [&](const ConstantSlot &m) { return m.name == s.name; });
					if (it == maximal.layouts[c].slots.end()) {
						return false;
					}
					s.offset = it->offset;
					e = std::max(e, s.offset + s.size);
				}
				l.size = (e + 15u) / 16u * 16u;
			}
			for (uint32_t r = 0; r < child.roles.size(); ++r) {
				const auto it = std::find(maximalRoleTokens.begin(), maximalRoleTokens.end(), childRoleTokens[r]);
				if (it == maximalRoleTokens.end()) {
					return false;
				}
				child.roles[r].familyRole = static_cast<uint32_t>(it - maximalRoleTokens.begin());
			}
			childInstance.block = EncodeConstantBlock(cl, childInstance.values);
			return true;
		}

	} // namespace

	CompileResult CompileMaterial(const MaterialGraph &source, const ProviderRegistry &registry, const CompileOptions &options) {
		CompileResult result;
		result.diagnostics = ValidateGraph(source);
		if (HasErrors(result.diagnostics)) {
			return result;
		}
		// Exact folds are their unrolled chains (MaterialFold.h); the other folds are loops (the front's ExpandFold).
		std::optional<MaterialGraph> unrolled;
		try {
			if (HasFolds(source)) {
				unrolled = ExpandFolds(source, FoldExpansion::Exact);
			}
		} catch (const std::exception &e) {
			Diagnostic d;
			d.code = DiagnosticCode::InvalidReference;
			d.message = std::string("the compiler failed: ") + e.what();
			result.diagnostics.push_back(std::move(d));
			return result;
		}
		const MaterialGraph &graph = unrolled ? *unrolled : source;
		const LinkResult link = Link(graph, registry);
		result.diagnostics.insert(result.diagnostics.end(), link.diagnostics.begin(), link.diagnostics.end());
		result.proxy = link.proxy;

		std::optional<FamilyPlan> plan = FindFamily(graph, options);
		// CompileOptions::familyMaximal: every absent optional input a placeholder (in a material that is not opaque, those the
		// coverage slice reads stay absent), so this compiles the member's largest superset (the internal maximal plan below, with
		// this member's values, when the material is opaque).
		if (plan && options.familyMaximal) {
			const bool keepCoverage = graph.outputs.alphaMode != AlphaMode::Opaque;
			for (uint32_t k = 0; k < plan->modes.size(); ++k) {
				if (plan->modes[k] != ArgMode::Absent || plan->optional[k] < 0) {
					continue;
				}
				const FamilyOptionalInput &o = plan->spec->optional[plan->optional[k]];
				if (keepCoverage && o.coverage) {
					continue;
				}
				plan->modes[k] = ArgMode::Placeholder;
				plan->presentMask |= 1u << plan->optional[k];
			}
		}
		FrontResult front;
		try {
			front = RunFront(graph, link, registry, plan ? &*plan : nullptr);
		} catch (const std::exception &e) {
			Diagnostic d;
			d.code = DiagnosticCode::InvalidReference;
			d.message = std::string("the compiler failed: ") + e.what();
			result.diagnostics.push_back(std::move(d));
			return result;
		}
		result.diagnostics.insert(result.diagnostics.end(), front.diagnostics.begin(), front.diagnostics.end());
		result.unboundNames = link.unboundNames;
		result.functions = front.functions;
		std::shared_ptr<Program> program = front.emitted.program;
		Instance instance = std::move(front.emitted.instance);
		instance.block = EncodeConstantBlock(program->Constants(), instance.values);

		if (plan) {
			FamilyPlan maximalPlan = *plan;
			maximalPlan.maximal = true;
			for (uint32_t k = 0; k < maximalPlan.modes.size(); ++k) {
				if (maximalPlan.modes[k] == ArgMode::Absent) {
					maximalPlan.modes[k] = ArgMode::Placeholder;
				}
			}
			const FrontResult maxFront = RunFront(graph, link, registry, &maximalPlan);
			Program &maximal = *maxFront.emitted.program;
			Instance maximalInstance = maxFront.emitted.instance;
			maximalInstance.block = EncodeConstantBlock(maximal.Constants(), maximalInstance.values);
			ProgramFamily &family = program->family;
			family.function = plan->spec->function;
			family.version = plan->spec->version;
			for (const FamilyOptionalInput &o : plan->spec->optional) {
				family.optionalInputs.push_back(o.parameter);
			}
			family.presentMask = plan->presentMask;
			// The family id names the function, its version and the maximal program's structure; the maximal program is then a
			// member like any other (every optional input present, its own role numbering), so a member with every input present
			// compiles to exactly the maximal program.
			family.id = Hasher(0xFA).Str(family.function).U(family.version).U(FinalHash(maxFront.emitted.structure, maximal, options)).Get();
			family.blockSize = maximal.Constants().size;
			family.roleCount = static_cast<uint32_t>(maximal.roles.size());
			maximal.family = family;
			maximal.family.valid = true;
			// Every optional input the function has (a spec may list inputs a structural variant of the function leaves out), so a
			// member with all of them present is the maximal program.
			maximal.family.presentMask = plan->declaredMask;
			for (uint32_t r = 0; r < maximal.roles.size(); ++r) {
				maximal.roles[r].familyRole = r;
			}
			maximal.hash.value = FinalHash(maxFront.emitted.structure, maximal, options);
			family.maximal = maximal.hash;
			if (ApplyFamilyLayout(*program, instance, front.emitted.roleTokens, maximal, maxFront.emitted.roleTokens)) {
				family.valid = true;
				instance.familyBlock = maximalInstance.block;
				instance.familyBindings = maximalInstance.bindings;
			} else {
				Diagnostic d;
				d.severity = Severity::Note;
				d.code = DiagnosticCode::NotImplemented;
				d.message = "family " + family.function + ": the program's slots or roles do not nest in the maximal program's; it keeps its own layout";
				result.diagnostics.push_back(std::move(d));
				family = {};
			}
		}
		// Stage 6's plan reports an impure node whose gradient is read; validation rejects those first, so this is a backstop.
		result.diagnostics.insert(result.diagnostics.end(), program->derivatives.diagnostics.begin(), program->derivatives.diagnostics.end());
		if (HasErrors(program->derivatives.diagnostics)) {
			result.proxy = true;
		}
		// Stage 7: the budget fit (shape-only plans; their presets are in the hash below).
		FitProgram(*program, instance, registry, options, result.diagnostics);
		program->hash.value = FinalHash(front.emitted.structure, *program, options);
		instance.program = program->hash;
		if (options.tables && program->fitted) {
			result.fitErrors = MeasureFitErrors(*program, instance, registry, *options.tables, options.fitInputs);
		}
		result.program = std::move(program);
		result.instance = std::move(instance);
		return result;
	}

	std::optional<Instance> RebuildInstance(const Program &program, const MaterialGraph &graph, const ProviderRegistry &registry, const CompileOptions &options,
											std::vector<Diagnostic> *diagnostics) {
		CompileResult r = CompileMaterial(graph, registry, options);
		if (diagnostics) {
			*diagnostics = r.diagnostics;
		}
		if (!r.Ok()) {
			return std::nullopt;
		}
		if (r.program->hash != program.hash) {
			if (diagnostics) {
				Diagnostic d;
				d.severity = Severity::Note;
				d.code = DiagnosticCode::InvalidReference;
				d.message = "the graph compiles to program " + r.program->hash.Hex() + ", not " + program.hash.Hex() + ": a structural edit";
				diagnostics->push_back(std::move(d));
			}
			return std::nullopt;
		}
		return std::move(r.instance);
	}

	// --- The compile-evaluate check -------------------------------------------------------------------------------------------

	namespace {
		struct Comparer {
			const EquivalenceOptions &options;
			EquivalenceReport &report;
			void Scalar(const std::string &what, double a, double b) {
				++report.compared;
				const bool bothNan = std::isnan(a) && std::isnan(b);
				const double d = bothNan ? 0.0 : std::abs(a - b) / (1.0 + std::abs(b));
				const double rel = std::isfinite(d) ? d : 1e300;
				report.worst = std::max(report.worst, rel);
				if (rel > options.tolerance && report.equal) {
					report.equal = false;
					report.mismatch = what + ": program " + std::to_string(a) + ", source " + std::to_string(b);
				}
			}
			void Values(const std::string &what, const Value &a, const Value &b) {
				if (a.type != b.type) {
					if (report.equal) {
						report.equal = false;
						report.mismatch = what + ": types differ";
					}
					return;
				}
				if (IsFloatValued(a.type)) {
					for (uint32_t c = 0; c < a.Components(); ++c) {
						Scalar(what + "[" + std::to_string(c) + "]", a.f[c], b.f[c]);
					}
				} else if (a.type == BaseType::Integer) {
					Scalar(what, a.i, b.i);
				} else if (a.type == BaseType::Boolean) {
					Scalar(what, a.b, b.b);
				}
			}
			void Vec(const std::string &what, Vec3 a, Vec3 b) {
				Scalar(what + ".x", a.x, b.x);
				Scalar(what + ".y", a.y, b.y);
				Scalar(what + ".z", a.z, b.z);
			}
		};

		Vec3 Direction(double theta, double phi) { return {std::sin(theta) * std::cos(phi), std::sin(theta) * std::sin(phi), std::cos(theta)}; }
	} // namespace

	EquivalenceReport CheckEquivalence(const MaterialGraph &source, const Program &program, const Instance &instance, const ProviderRegistry &registry,
									   const ReferenceInputs &inputs, const EquivalenceOptions &options) {
		EquivalenceReport report;
		Comparer cmp{options, report};
		const LinkResult sourceLink = Link(source, registry);
		MaterialReference sourceRef(source, sourceLink, inputs, options.tables);
		const ReferenceMaterial a = sourceRef.EvaluateMaterial();
		const MaterialGraph compiled = InstantiateProgram(program, instance, options.values);
		const LinkResult compiledLink = Link(compiled, registry);
		MaterialReference compiledRef(compiled, compiledLink, inputs, options.tables);
		const ReferenceMaterial b = compiledRef.EvaluateMaterial();

		if (a.proxy != b.proxy) {
			report.equal = false;
			report.mismatch =
				std::string("proxy: program ") + (b.proxy ? "yes" : "no") + ", source " + (a.proxy ? "yes" : "no") + "\n" + FormatDiagnostics(b.diagnostics);
			return report;
		}
		cmp.Scalar("coverage", b.coverage, a.coverage);
		cmp.Scalar("alpha_cutoff", b.alphaCutoff, a.alphaCutoff);
		cmp.Scalar("occlusion", b.occlusion, a.occlusion);
		cmp.Scalar("root coverage", b.rootStatistics.coverage, a.rootStatistics.coverage);
		cmp.Vec("root occupied", b.rootStatistics.occupied, a.rootStatistics.occupied);
		if (a.displacement.has_value() != b.displacement.has_value()) {
			if (report.equal) {
				report.equal = false;
				report.mismatch = "displacement present in one only";
			}
		} else if (a.displacement) {
			cmp.Values("displacement", *b.displacement, *a.displacement);
		}
		if (a.blend.size() != b.blend.size()) {
			if (report.equal) {
				report.equal = false;
				report.mismatch = "blend export counts differ";
			}
		} else {
			std::map<std::string, Value> sourceBlend(a.blend.begin(), a.blend.end());
			for (const auto &[name, value] : b.blend) {
				const auto it = sourceBlend.find(name);
				if (it == sourceBlend.end()) {
					if (report.equal) {
						report.equal = false;
						report.mismatch = "blend." + name + " missing in the source";
					}
					continue;
				}
				cmp.Values("blend." + name, value, it->second);
			}
		}
		// The extensions the closures carry (OP8.1): the same kinds and payloads, in any closure order.
		const auto extensionsOf = [](const ReferenceMaterial &m) {
			std::vector<std::pair<uint32_t, KindPayload>> out;
			for (const ReferenceClosure &c : m.closures) {
				for (const SurfaceExtension &e : c.extensions) {
					out.emplace_back(static_cast<uint32_t>(e.kind), e.payload);
				}
			}
			std::sort(out.begin(), out.end());
			return out;
		};
		const auto ea = extensionsOf(a), eb = extensionsOf(b);
		if (ea.size() != eb.size()) {
			if (report.equal) {
				report.equal = false;
				report.mismatch = "extension counts differ: program " + std::to_string(eb.size()) + ", source " + std::to_string(ea.size());
			}
		} else {
			for (size_t k = 0; k < ea.size(); ++k) {
				cmp.Scalar("extension kind " + std::to_string(k), eb[k].first, ea[k].first);
				for (size_t c = 0; c < ea[k].second.size(); ++c) {
					cmp.Scalar("extension payload " + std::to_string(k) + "." + std::to_string(c), eb[k].second[c], ea[k].second[c]);
				}
			}
		}
		const bool aSurface = !a.form.closures.empty(), bSurface = !b.form.closures.empty();
		if (aSurface || bSurface) {
			const NormalForm empty;
			const NormalFormModel ma(aSurface ? a.form : empty), mb(bSurface ? b.form : empty);
			std::vector<Vec3> dirs;
			for (double theta : {0.1, 0.6, 1.0, 1.35}) {
				for (double phi : {0.0, 1.3, 2.9, 4.4}) {
					dirs.push_back(Direction(theta, phi));
				}
			}
			for (size_t vi = 0; vi < dirs.size(); ++vi) {
				const Vec3 v = dirs[vi];
				cmp.Vec("emission v" + std::to_string(vi), bSurface ? mb.Emission(v) : Splat(0.0), aSurface ? ma.Emission(v) : Splat(0.0));
				for (size_t li = 0; li < dirs.size(); ++li) {
					const Vec3 l = dirs[li];
					cmp.Vec("response v" + std::to_string(vi) + " l" + std::to_string(li), bSurface ? mb.Evaluate(l, v) : Splat(0.0),
							aSurface ? ma.Evaluate(l, v) : Splat(0.0));
				}
			}
		}
		return report;
	}

} // namespace slab::mg
