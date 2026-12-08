#include "SlabCore/SlabCompiler.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>

#include "SlabCore/SlabCompose.h"

namespace slab {

	namespace {

		bool SameTransform(const UvTransform& a, const UvTransform& b) {
			return a.offset[0] == b.offset[0] && a.offset[1] == b.offset[1] && a.scale[0] == b.scale[0] && a.scale[1] == b.scale[1] &&
				a.rotation == b.rotation;
		}

		bool SameNormal(const NormalInput& a, const NormalInput& b) {
			if (a.texture != b.texture) {
				return false;
			}
			if (!a.HasMap()) {
				return true;
			}
			return a.channels == b.channels && a.reconstructZ == b.reconstructZ && a.invertGreen == b.invertGreen && a.negate == b.negate &&
				a.scale == b.scale && a.uvSet == b.uvSet && SameTransform(a.uvTransform, b.uvTransform) && a.space == b.space;
		}

		bool SameSlab(const SlabDesc& a, const SlabDesc& b) {
			return a.kind == b.kind && a.kindRecord == b.kindRecord && a.Inputs() == b.Inputs() && SameNormal(a.normal, b.normal);
		}

		std::array<double, 4> Expanded(const ValueNode& v) {
			std::array<double, 4> r = v.constant;
			if (v.components == 1) {
				r = { v.constant[0], v.constant[0], v.constant[0], v.constant[0] };
			}
			return r;
		}

		std::string Fmt(const char* format, ...) {
			char buffer[512];
			va_list args;
			va_start(args, format);
			std::vsnprintf(buffer, sizeof(buffer), format, args);
			va_end(args);
			return buffer;
		}

		std::string NodeName(const SlabGraph& g, NodeId id) {
			std::string name = "n" + std::to_string(id);
			if (id < g.nodes.size() && !g.nodes[id].sourceLabel.empty()) {
				name += " \"" + g.nodes[id].sourceLabel + "\"";
			}
			return name;
		}

		// Per source graph: where its values and textures went in the writer.
		struct ImportMemo {
			std::vector<ValueId> values;
			std::vector<uint32_t> textures;
		};

		// Builds a graph with shared values (hash-consed, all-constant operations folded), merged texture bindings,
		// shared slabs, and optionally shared surface nodes. Everything is appended in topological order.
		class Writer {
		public:
			explicit Writer(bool shareNodes) : m_shareNodes(shareNodes) {}

			Writer(SlabGraph graph, bool shareNodes) : g(std::move(graph)), m_shareNodes(shareNodes) {
				for (ValueId i = 0; i < g.values.size(); ++i) {
					m_values.emplace(ValueKey(g.values[i]), i);
				}
			}

			SlabGraph g;

			ValueId Intern(ValueNode v) {
				const uint32_t arity = ValueOpArity(v.op);
				for (uint32_t i = arity; i < 3; ++i) {
					v.args[i] = kInvalidId;
				}
				if (v.op == ValueOp::Constant) {
					for (uint32_t c = v.components; c < 4; ++c) {
						v.constant[c] = 0.0;
					}
				} else {
					v.constant = { 0.0, 0.0, 0.0, 0.0 };
				}
				if (v.op != ValueOp::Texture) {
					v.texture = kInvalidId;
					v.channels = { 0, 1, 2, 3 };
					v.uvSet = 0;
					v.uvTransform = {};
				}
				const std::string key = ValueKey(v);
				const auto found = m_values.find(key);
				if (found != m_values.end()) {
					return found->second;
				}
				g.values.push_back(v);
				const ValueId id = static_cast<ValueId>(g.values.size() - 1);
				m_values.emplace(key, id);
				return id;
			}

			ValueId Scalar(double x) {
				ValueNode v;
				v.op = ValueOp::Constant;
				v.components = 1;
				v.constant[0] = x;
				return Intern(v);
			}

			bool Constant(ValueId id, std::array<double, 4>& out) const {
				if (id >= g.values.size() || g.values[id].op != ValueOp::Constant) {
					return false;
				}
				out = Expanded(g.values[id]);
				return true;
			}

			// The value when it is a constant with every component equal.
			std::optional<double> Uniform(ValueId id) const {
				std::array<double, 4> c;
				if (!Constant(id, c)) {
					return std::nullopt;
				}
				const uint8_t n = g.values[id].components;
				for (uint32_t i = 1; i < n; ++i) {
					if (c[i] != c[0]) {
						return std::nullopt;
					}
				}
				return c[0];
			}

			ValueId Op(ValueOp op, ValueId a, ValueId b = kInvalidId, ValueId t = kInvalidId) {
				const std::array<ValueId, 3> args = { a, b, t };
				const uint32_t arity = ValueOpArity(op);
				uint8_t components = g.values[a].components;
				if (op == ValueOp::Multiply || op == ValueOp::Add || op == ValueOp::Divide || op == ValueOp::Lerp) {
					const uint8_t cb = g.values[b].components;
					components = components == 1 ? cb : (cb == 1 ? components : (std::max)(components, cb));
				}
				std::array<std::array<double, 4>, 3> values{};
				bool folded = true;
				for (uint32_t i = 0; i < arity; ++i) {
					folded = folded && Constant(args[i], values[i]);
				}
				ValueNode v;
				v.components = components;
				if (folded) {
					v.op = ValueOp::Constant;
					v.constant = ApplyValueOp(op, values[0], values[1], values[2]);
					return Intern(v);
				}
				v.op = op;
				v.args = args;
				return Intern(v);
			}

			ValueId Mul(ValueId a, ValueId b) { return Op(ValueOp::Multiply, a, b); }
			ValueId Add(ValueId a, ValueId b) { return Op(ValueOp::Add, a, b); }
			ValueId Div(ValueId a, ValueId b) { return Op(ValueOp::Divide, a, b); }
			ValueId Lerp(ValueId a, ValueId b, ValueId t) { return Op(ValueOp::Lerp, a, b, t); }
			ValueId OneMinus(ValueId a) { return Op(ValueOp::OneMinus, a); }
			ValueId Sqrt(ValueId a) { return Op(ValueOp::Sqrt, a); }
			ValueId Pow(ValueId a, ValueId e) { return Op(ValueOp::Pow, a, e); }
			ValueId Clamp01(ValueId a) { return Op(ValueOp::Clamp01, a); }

			uint32_t ImportTexture(const SlabGraph& src, uint32_t texture, ImportMemo& memo) {
				if (texture >= src.textures.size()) {
					return kInvalidId;
				}
				memo.textures.resize(src.textures.size(), kInvalidId);
				if (memo.textures[texture] != kInvalidId) {
					return memo.textures[texture];
				}
				const TextureBinding& t = src.textures[texture];
				uint32_t id = kInvalidId;
				for (uint32_t i = 0; i < g.textures.size(); ++i) {
					const TextureBinding& o = g.textures[i];
					if (o.sourcePath == t.sourcePath && o.hostHandle == t.hostHandle && o.colorSpace == t.colorSpace && o.usage == t.usage) {
						id = i;
						break;
					}
				}
				if (id == kInvalidId) {
					g.textures.push_back(t);
					id = static_cast<uint32_t>(g.textures.size() - 1);
				}
				memo.textures[texture] = id;
				return id;
			}

			ValueId ImportValue(const SlabGraph& src, ValueId id, ImportMemo& memo) {
				if (id >= src.values.size()) {
					return kInvalidId;
				}
				memo.values.resize(src.values.size(), kInvalidId);
				if (memo.values[id] != kInvalidId) {
					return memo.values[id];
				}
				const ValueNode& v = src.values[id];
				ValueId result;
				if (v.op == ValueOp::Constant) {
					result = Intern(v);
				} else if (v.op == ValueOp::Texture) {
					ValueNode copy = v;
					copy.texture = ImportTexture(src, v.texture, memo);
					result = Intern(copy);
				} else {
					std::array<ValueId, 3> args = { kInvalidId, kInvalidId, kInvalidId };
					for (uint32_t i = 0; i < ValueOpArity(v.op); ++i) {
						args[i] = ImportValue(src, v.args[i], memo);
					}
					result = Op(v.op, args[0], args[1], args[2]);
				}
				memo.values[id] = result;
				return result;
			}

			SlabDesc ImportSlab(const SlabGraph& src, uint32_t slab, ImportMemo& memo) {
				SlabDesc d = src.slabs[slab];
				for (ValueId* input : d.MutableInputs()) {
					*input = ImportValue(src, *input, memo);
				}
				if (d.normal.HasMap()) {
					d.normal.texture = ImportTexture(src, d.normal.texture, memo);
				}
				return d;
			}

			uint32_t AddSlab(const SlabDesc& d) {
				for (uint32_t i = 0; i < g.slabs.size(); ++i) {
					if (SameSlab(g.slabs[i], d)) {
						return i;
					}
				}
				g.slabs.push_back(d);
				return static_cast<uint32_t>(g.slabs.size() - 1);
			}

			NodeId Node(SurfaceNode n) {
				if (m_shareNodes) {
					const auto key = std::make_tuple(uint32_t(n.kind), n.slab, n.a, n.b, n.weight, n.thickness);
					const auto found = m_nodes.find(key);
					if (found != m_nodes.end()) {
						return found->second;
					}
					g.nodes.push_back(std::move(n));
					const NodeId id = static_cast<NodeId>(g.nodes.size() - 1);
					m_nodes.emplace(key, id);
					return id;
				}
				g.nodes.push_back(std::move(n));
				return static_cast<NodeId>(g.nodes.size() - 1);
			}

			NodeId SlabNode(uint32_t slab, std::string label) {
				SurfaceNode n;
				n.kind = NodeKind::Slab;
				n.slab = slab;
				n.sourceLabel = std::move(label);
				return Node(std::move(n));
			}

			NodeId WeightNode(NodeId a, ValueId weight, std::string label) {
				SurfaceNode n;
				n.kind = NodeKind::Weight;
				n.a = a;
				n.weight = weight;
				n.sourceLabel = std::move(label);
				return Node(std::move(n));
			}

			// Static facts about a node of this graph.
			std::optional<double> StaticCoverage(NodeId id) const {
				const SurfaceNode& n = g.nodes[id];
				switch (n.kind) {
				case NodeKind::Slab: return 1.0;
				case NodeKind::Weight: {
					const auto w = Uniform(n.weight);
					const auto c = StaticCoverage(n.a);
					if ((w && *w == 0.0) || (c && *c == 0.0)) {
						return 0.0;
					}
					if (w && c) {
						return *w * *c;
					}
					return std::nullopt;
				}
				case NodeKind::Mix: {
					const auto a = StaticCoverage(n.a);
					const auto b = StaticCoverage(n.b);
					if (a && b && *a == *b) {
						return *a;
					}
					const auto m = Uniform(n.weight);
					if (a && b && m) {
						return *a + (*b - *a) * *m;
					}
					return std::nullopt;
				}
				case NodeKind::Layer: {
					const auto t = StaticCoverage(n.a);
					const auto b = StaticCoverage(n.b);
					if ((t && *t == 1.0) || (b && *b == 1.0)) {
						return 1.0;
					}
					if (t && b) {
						return *t + *b * (1.0 - *t);
					}
					return std::nullopt;
				}
				}
				return std::nullopt;
			}

			// True when the subtree's occupied transmission U is zero: nothing crosses it.
			bool TransmitsNothing(NodeId id) const {
				const SurfaceNode& n = g.nodes[id];
				switch (n.kind) {
				// A fuzz layer passes what its fibres do not reflect.
				// Registered kinds are opaque slabs (SlabGraph.h).
				case NodeKind::Slab: return g.slabs[n.slab].kind != ClosureKind::Fuzz && !g.slabs[n.slab].HasMedium();
				case NodeKind::Weight: return TransmitsNothing(n.a);
				case NodeKind::Mix: return TransmitsNothing(n.a) && TransmitsNothing(n.b);
				case NodeKind::Layer: {
					// U = U_t (1 - C_b) + (1 - C_t) U_b + U_t U_b.
					const auto cb = StaticCoverage(n.b);
					return TransmitsNothing(n.b) && (TransmitsNothing(n.a) || (cb && *cb == 1.0));
				}
				}
				return false;
			}

		private:
			static std::string ValueKey(const ValueNode& v) {
				std::string key;
				const auto put = [&](const void* data, size_t size) { key.append(static_cast<const char*>(data), size); };
				put(&v.op, sizeof(v.op));
				put(&v.components, sizeof(v.components));
				if (v.op == ValueOp::Constant) {
					for (uint32_t c = 0; c < v.components; ++c) {
						const double x = v.constant[c] == 0.0 ? 0.0 : v.constant[c];
						put(&x, sizeof(x));
					}
				}
				if (v.op == ValueOp::Texture) {
					put(&v.texture, sizeof(v.texture));
					put(v.channels.data(), v.components);
					put(&v.uvSet, sizeof(v.uvSet));
					put(v.uvTransform.offset, sizeof(v.uvTransform.offset));
					put(v.uvTransform.scale, sizeof(v.uvTransform.scale));
					put(&v.uvTransform.rotation, sizeof(v.uvTransform.rotation));
				}
				put(v.args.data(), sizeof(ValueId) * ValueOpArity(v.op));
				return key;
			}

			bool m_shareNodes = false;
			std::map<std::string, ValueId> m_values;
			std::map<std::tuple<uint32_t, uint32_t, NodeId, NodeId, ValueId, ValueId>, NodeId> m_nodes;
		};

		void CopyGraphAttributes(const SlabGraph& src, Writer& w, ImportMemo& memo) {
			w.g.visibility = src.visibility;
			w.g.sourceIdentity = src.sourceIdentity;
			w.g.sourceName = src.sourceName;
			w.g.ambientOcclusion = w.ImportValue(src, src.ambientOcclusion, memo);
		}

		// Re-emits the part of `src` reachable from its root. expand: one node per path (a tree); otherwise shared nodes
		// stay shared. replace, when it returns a node, stands in for a source node and its subtree.
		using Replacement = std::function<std::optional<NodeId>(NodeId source, Writer& w, ImportMemo& memo)>;

		SlabGraph Reemit(const SlabGraph& src, bool expand, const Replacement& replace = {}) {
			Writer w(false);
			ImportMemo memo;
			std::vector<NodeId> done(src.nodes.size(), kInvalidId);
			std::function<NodeId(NodeId)> emit = [&](NodeId id) -> NodeId {
				if (!expand && done[id] != kInvalidId) {
					return done[id];
				}
				NodeId result = kInvalidId;
				if (replace) {
					if (const auto r = replace(id, w, memo)) {
						result = *r;
					}
				}
				if (result == kInvalidId) {
					const SurfaceNode& n = src.nodes[id];
					SurfaceNode copy;
					copy.kind = n.kind;
					copy.sourceLabel = n.sourceLabel;
					if (n.kind == NodeKind::Slab) {
						copy.slab = w.AddSlab(w.ImportSlab(src, n.slab, memo));
					} else {
						copy.a = emit(n.a);
						if (n.kind == NodeKind::Mix || n.kind == NodeKind::Layer) {
							copy.b = emit(n.b);
						}
						copy.weight = w.ImportValue(src, n.weight, memo);
						copy.thickness = w.ImportValue(src, n.thickness, memo);
					}
					result = w.Node(std::move(copy));
				}
				done[id] = result;
				return result;
			};
			w.g.root = emit(src.root);
			CopyGraphAttributes(src, w, memo);
			return std::move(w.g);
		}

		class Optimizer {
		public:
			Optimizer(const SlabGraph& src, bool prune, std::vector<std::string>* notes) : m_src(src), m_prune(prune), m_notes(notes) {}

			SlabGraph Run() {
				m_done.assign(m_src.nodes.size(), false);
				m_result.assign(m_src.nodes.size(), kInvalidId);
				const NodeId root = Visit(m_src.root);
				if (root == kInvalidId) {
					return {};
				}
				m_w.g.root = root;
				CopyGraphAttributes(m_src, m_w, m_memo);
				return std::move(m_w.g);
			}

		private:
			void Note(std::string text) {
				if (m_notes) {
					m_notes->push_back(std::move(text));
				}
			}

			// Weight(a, w) with nested weights collapsed and exact endpoints pruned.
			NodeId MakeWeight(NodeId a, ValueId weight, const std::string& label, NodeId source) {
				if (a == kInvalidId) {
					return kInvalidId;
				}
				if (m_prune) {
					if (const auto w = m_w.Uniform(weight)) {
						if (*w == 1.0) {
							Note("pruned " + NodeName(m_src, source) + ": weight 1");
							return a;
						}
						if (*w == 0.0) {
							Note("pruned " + NodeName(m_src, source) + ": weight 0 removes its subtree");
							return kInvalidId;
						}
					}
				}
				const SurfaceNode inner = m_w.g.nodes[a];
				if (inner.kind == NodeKind::Weight) {
					Note("collapsed nested weights at " + NodeName(m_src, source));
					return MakeWeight(inner.a, m_w.Mul(inner.weight, weight), label, source);
				}
				return m_w.WeightNode(a, weight, label);
			}

			// The weight a node applies, when it is a Weight node.
			ValueId WeightOf(NodeId id) const { return m_w.g.nodes[id].kind == NodeKind::Weight ? m_w.g.nodes[id].weight : kInvalidId; }

			NodeId Visit(NodeId id) {
				if (m_done[id]) {
					return m_result[id];
				}
				const SurfaceNode& n = m_src.nodes[id];
				NodeId result = kInvalidId;
				switch (n.kind) {
				case NodeKind::Slab:
					result = m_w.SlabNode(m_w.AddSlab(m_w.ImportSlab(m_src, n.slab, m_memo)), n.sourceLabel);
					break;
				case NodeKind::Weight:
					result = MakeWeight(Visit(n.a), m_w.ImportValue(m_src, n.weight, m_memo), n.sourceLabel, id);
					break;
				case NodeKind::Mix:
					result = VisitMix(id, n);
					break;
				case NodeKind::Layer:
					result = VisitLayer(id, n);
					break;
				}
				m_done[id] = true;
				m_result[id] = result;
				return result;
			}

			NodeId VisitMix(NodeId id, const SurfaceNode& n) {
				const ValueId m = m_w.ImportValue(m_src, n.weight, m_memo);
				if (m_prune) {
					if (const auto u = m_w.Uniform(m)) {
						if (*u == 0.0 || *u == 1.0) {
							Note("pruned " + NodeName(m_src, id) + Fmt(": mix weight %g selects one input", *u));
							return Visit(*u == 0.0 ? n.a : n.b);
						}
					}
				}
				const NodeId a = Visit(n.a);
				const NodeId b = Visit(n.b);
				if (a == kInvalidId && b == kInvalidId) {
					return kInvalidId;
				}
				if (a == kInvalidId) {
					return MakeWeight(b, m, n.sourceLabel, id);
				}
				if (b == kInvalidId) {
					return MakeWeight(a, m_w.OneMinus(m), n.sourceLabel, id);
				}
				if (a == b) {
					Note("merged " + NodeName(m_src, id) + ": both inputs are the same surface");
					return a;
				}
				const ValueId wa = WeightOf(a);
				if (wa != kInvalidId && wa == WeightOf(b)) {
					Note("rewrote " + NodeName(m_src, id) + ": both inputs share one mask, Mix(W(X,w), W(Y,w)) = W(Mix(X,Y), w)");
					SurfaceNode mix;
					mix.kind = NodeKind::Mix;
					mix.a = m_w.g.nodes[a].a;
					mix.b = m_w.g.nodes[b].a;
					mix.weight = m;
					mix.sourceLabel = n.sourceLabel;
					return MakeWeight(m_w.Node(std::move(mix)), wa, n.sourceLabel, id);
				}
				SurfaceNode mix;
				mix.kind = NodeKind::Mix;
				mix.a = a;
				mix.b = b;
				mix.weight = m;
				mix.sourceLabel = n.sourceLabel;
				return m_w.Node(std::move(mix));
			}

			NodeId VisitLayer(NodeId id, const SurfaceNode& n) {
				const NodeId top = Visit(n.a);
				const NodeId bottom = Visit(n.b);
				if (top == kInvalidId) {
					return bottom;
				}
				if (bottom == kInvalidId) {
					return top;
				}
				if (m_prune) {
					const auto coverage = m_w.StaticCoverage(top);
					if (coverage && *coverage == 1.0 && m_w.TransmitsNothing(top)) {
						Note("pruned " + NodeName(m_src, id) + ": its top covers fully and transmits nothing, hiding the bottom");
						return top;
					}
				}
				const ValueId thickness = m_w.ImportValue(m_src, n.thickness, m_memo);
				const ValueId wt = WeightOf(top);
				if (wt != kInvalidId && wt == WeightOf(bottom)) {
					Note("rewrote " + NodeName(m_src, id) + ": top and bottom share one mask, Layer(W(X,w), W(Y,w)) = W(Layer(X,Y), w)");
					SurfaceNode layer;
					layer.kind = NodeKind::Layer;
					layer.a = m_w.g.nodes[top].a;
					layer.b = m_w.g.nodes[bottom].a;
					layer.thickness = thickness;
					layer.sourceLabel = n.sourceLabel;
					return MakeWeight(m_w.Node(std::move(layer)), wt, n.sourceLabel, id);
				}
				SurfaceNode layer;
				layer.kind = NodeKind::Layer;
				layer.a = top;
				layer.b = bottom;
				layer.thickness = thickness;
				layer.sourceLabel = n.sourceLabel;
				return m_w.Node(std::move(layer));
			}

			const SlabGraph& m_src;
			bool m_prune;
			std::vector<std::string>* m_notes;
			Writer m_w{ true };
			ImportMemo m_memo;
			std::vector<bool> m_done;
			std::vector<NodeId> m_result;
		};

		// Instances a node expands to, saturating.
		uint64_t ExpandedCount(const SlabGraph& g, NodeId id, std::vector<uint64_t>& memo) {
			if (memo[id] != 0) {
				return memo[id];
			}
			const SurfaceNode& n = g.nodes[id];
			uint64_t count = 1;
			if (n.kind != NodeKind::Slab) {
				count += ExpandedCount(g, n.a, memo);
				if (n.kind == NodeKind::Mix || n.kind == NodeKind::Layer) {
					count += ExpandedCount(g, n.b, memo);
				}
			}
			memo[id] = (std::min)(count, uint64_t(1) << 40);
			return memo[id];
		}

		// --- Tier simplification ------------------------------------------------------------------------------------

		// A child seen through at most one Weight: the slab it reaches and the weight, if any.
		struct WeightedSlab {
			bool isSlab = false;
			uint32_t slab = kInvalidId;
			ValueId weight = kInvalidId;
			NodeId slabNode = kInvalidId;
		};

		WeightedSlab StripToSlab(const SlabGraph& g, NodeId id) {
			WeightedSlab r;
			const SurfaceNode* n = &g.nodes[id];
			if (n->kind == NodeKind::Weight) {
				r.weight = n->weight;
				id = n->a;
				n = &g.nodes[id];
			}
			if (n->kind == NodeKind::Slab) {
				r.isSlab = true;
				r.slab = n->slab;
				r.slabNode = id;
			}
			return r;
		}

		class Merger {
		public:
			Merger(const SlabGraph& src, Writer& w, ImportMemo& memo, TierResult& tier) : m_src(src), m_w(w), m_memo(memo), m_tier(tier) {}

			// Parameters of A and B blended at t (B's share), roughness in alpha^2 space.
			SlabDesc Blend(const SlabDesc& a, const SlabDesc& b, ValueId t, const std::string& where) {
				SlabDesc d = a;
				d.diffuseAlbedo = m_w.Lerp(a.diffuseAlbedo, b.diffuseAlbedo, t);
				d.f0 = m_w.Lerp(a.f0, b.f0, t);
				d.f90 = m_w.Lerp(a.f90, b.f90, t);
				d.diffuseRoughness = m_w.Lerp(a.diffuseRoughness, b.diffuseRoughness, t);
				d.emission = m_w.Lerp(a.emission, b.emission, t);
				const auto alpha2 = [&](ValueId r) {
					const ValueId r2 = m_w.Mul(r, r);
					return m_w.Mul(r2, r2);
				};
				d.roughness = m_w.Sqrt(m_w.Sqrt(m_w.Lerp(alpha2(a.roughness), alpha2(b.roughness), t)));
				const auto share = m_w.Uniform(t);
				const bool preferB = share && *share > 0.5;
				if (a.HasMedium() && b.HasMedium()) {
					d.mediumTransmittance = m_w.Lerp(a.mediumTransmittance, b.mediumTransmittance, t);
					d.mediumDistance = m_w.Lerp(a.mediumDistance, b.mediumDistance, t);
				} else if (a.HasMedium() != b.HasMedium()) {
					const SlabDesc& kept = preferB ? b : a;
					d.mediumTransmittance = kept.mediumTransmittance;
					d.mediumDistance = kept.mediumDistance;
					m_tier.lost.push_back(where + ": one input transmits and the other is opaque; kept the " +
						std::string(kept.HasMedium() ? "transmitting" : "opaque") + " one's medium");
				}
				if (!SameNormal(a.normal, b.normal)) {
					d.normal = preferB ? b.normal : a.normal;
					m_tier.lost.push_back(where + ": inputs have different shading normals; kept the " + std::string(preferB ? "second" : "first") + " input's");
				}
				return d;
			}

			NodeId Finish(const SlabDesc& d, ValueId coverage, std::string label) {
				const NodeId slab = m_w.SlabNode(m_w.AddSlab(d), label);
				const auto c = m_w.Uniform(coverage);
				if (coverage == kInvalidId || (c && *c == 1.0)) {
					return slab;
				}
				return m_w.WeightNode(slab, coverage, std::move(label));
			}

			ValueId Weight(const WeightedSlab& s) { return s.weight == kInvalidId ? kInvalidId : m_w.ImportValue(m_src, s.weight, m_memo); }

			NodeId MergeMix(NodeId id) {
				const SurfaceNode& n = m_src.nodes[id];
				const WeightedSlab sa = StripToSlab(m_src, n.a);
				const WeightedSlab sb = StripToSlab(m_src, n.b);
				const SlabDesc a = m_w.ImportSlab(m_src, sa.slab, m_memo);
				const SlabDesc b = m_w.ImportSlab(m_src, sb.slab, m_memo);
				const ValueId m = m_w.ImportValue(m_src, n.weight, m_memo);
				const ValueId one = m_w.Scalar(1.0);
				const ValueId wa = Weight(sa);
				const ValueId wb = Weight(sb);
				ValueId coverage = kInvalidId;
				ValueId t = m;
				if (wa != kInvalidId || wb != kInvalidId) {
					const ValueId ca = m_w.Mul(m_w.OneMinus(m), wa == kInvalidId ? one : wa);
					const ValueId cb = m_w.Mul(m, wb == kInvalidId ? one : wb);
					coverage = m_w.Add(ca, cb);
					t = m_w.Div(cb, coverage);
				}
				const std::string where = NodeName(m_src, id);
				m_tier.merges.push_back("merged mix " + where + Fmt(" of slabs %u and %u into one slab (area-blended, roughness in alpha^2)", sa.slab, sb.slab));
				return Finish(Blend(a, b, t, where), coverage, "merged " + n.sourceLabel);
			}

			NodeId FitLayer(NodeId id) {
				const SurfaceNode& n = m_src.nodes[id];
				const WeightedSlab st = StripToSlab(m_src, n.a);
				const WeightedSlab sb = StripToSlab(m_src, n.b);
				const SlabDesc c = m_w.ImportSlab(m_src, st.slab, m_memo);
				const SlabDesc b = m_w.ImportSlab(m_src, sb.slab, m_memo);
				const std::string where = NodeName(m_src, id);
				if (c.kind == ClosureKind::Fuzz) {
					// The fuzz is no interface to fit: one slab cannot carry a sheen, so the fitted surface is what lies beneath.
					ValueId coverage = kInvalidId;
					if (const ValueId wb = Weight(sb); wb != kInvalidId) {
						const ValueId wc = Weight(st);
						const ValueId top = wc == kInvalidId ? m_w.Scalar(1.0) : wc;
						coverage = m_w.Add(top, m_w.Mul(wb, m_w.OneMinus(top)));
						m_tier.lost.push_back(where + ": the base covers partially; the fuzz-only area is shaded as the base");
					}
					m_tier.lost.push_back(where + ": the fuzz layer (its sheen, and its veil over what lies beneath)");
					m_tier.merges.push_back("fitted layer " + where + Fmt(" (fuzz slab %u over slab %u) to the slab beneath", st.slab, sb.slab));
					return Finish(b, coverage, "fitted " + n.sourceLabel);
				}
				SlabDesc coated = c;
				if (c.HasMedium()) {
					const ValueId thickness = m_w.ImportValue(m_src, n.thickness, m_memo);
					const ValueId transmittance = m_w.Pow(c.mediumTransmittance, m_w.Div(thickness, c.mediumDistance));
					const ValueId once = m_w.Mul(m_w.OneMinus(c.f0), transmittance);
					const ValueId twice = m_w.Mul(once, once);
					// The cover's interreflection (SlabCompose.h CoverInterreflection) with the coat's mean albedo taken as F0_c
					// and the base's averages as albedo_b (1 - F0_b) and F0_b.
					const ValueId s = m_w.Sqrt(c.f0);
					const ValueId inverseEta = m_w.Div(m_w.OneMinus(s), m_w.Add(m_w.Scalar(1.0), s));
					const ValueId inverseEta2 = m_w.Mul(inverseEta, inverseEta);
					const ValueId internal = m_w.OneMinus(m_w.Mul(m_w.OneMinus(c.f0), inverseEta2));
					const ValueId t2 = m_w.Mul(transmittance, transmittance);
					const ValueId belowDiffuse = m_w.Mul(b.diffuseAlbedo, m_w.OneMinus(b.f0));
					const ValueId diffuseEscape = m_w.Mul(belowDiffuse, m_w.OneMinus(internal));
					const ValueId specularEscape = m_w.Mul(b.f0, m_w.OneMinus(c.f0));
					const ValueId returned = m_w.Add(m_w.Mul(belowDiffuse, internal), m_w.Mul(b.f0, c.f0));
					const ValueId r = m_w.Mul(m_w.Clamp01(m_w.Mul(returned, m_w.Mul(t2, t2))), m_w.Scalar(kCoverMaxReturn));
					const ValueId later = m_w.Div(m_w.Mul(r, m_w.Add(diffuseEscape, specularEscape)), m_w.OneMinus(r));
					const ValueId toDiffuse = m_w.Div(belowDiffuse, m_w.Add(belowDiffuse, m_w.Scalar(kCoverDiffuseRoute)));
					const ValueId diffuseScale =
						m_w.Mul(inverseEta2, m_w.Add(m_w.Scalar(1.0), m_w.Div(m_w.Mul(toDiffuse, later), diffuseEscape)));
					const ValueId specularScale = m_w.Add(m_w.Scalar(1.0), m_w.Div(m_w.Mul(m_w.OneMinus(toDiffuse), later), specularEscape));
					coated = b;
					coated.diffuseAlbedo = m_w.Mul(b.diffuseAlbedo, m_w.Mul(twice, diffuseScale));
					coated.f0 = m_w.Clamp01(m_w.Add(c.f0, m_w.Mul(b.f0, m_w.Mul(twice, specularScale))));
					coated.f90 = m_w.Clamp01(m_w.Add(c.f90, m_w.Mul(b.f90, m_w.Mul(twice, specularScale))));
					coated.roughness = c.roughness;
					coated.emission = m_w.Add(c.emission, m_w.Mul(b.emission, once));
					if (!b.normal.HasMap()) {
						coated.normal = c.normal;
					} else if (c.normal.HasMap() && !SameNormal(c.normal, b.normal)) {
						m_tier.lost.push_back(where + ": the coat's normal map (the base's is kept)");
					}
					m_tier.lost.push_back(where + ": the base's specular lobe takes the coat's roughness (its energy is kept in F0)");
				}
				const ValueId wc = Weight(st);
				const ValueId wb = Weight(sb);
				SlabDesc merged = wc == kInvalidId ? coated : Blend(b, coated, wc, where);
				ValueId coverage = kInvalidId;
				if (wb != kInvalidId) {
					const ValueId top = wc == kInvalidId ? m_w.Scalar(1.0) : wc;
					coverage = m_w.Add(top, m_w.Mul(wb, m_w.OneMinus(top)));
					m_tier.lost.push_back(where + ": the base covers partially; the coat-only area is shaded as coated base");
				}
				m_tier.merges.push_back("fitted layer " + where + Fmt(" (slab %u over slab %u) to one slab", st.slab, sb.slab));
				return Finish(merged, coverage, "fitted " + n.sourceLabel);
			}

		private:
			const SlabGraph& m_src;
			Writer& m_w;
			ImportMemo& m_memo;
			TierResult& m_tier;
		};

		// The next node to simplify: the deepest Mix of two compatible slabs, else the deepest Layer of two slabs, else
		// the deepest Mix of two slabs. Returns kInvalidId when none qualifies.
		NodeId PickMerge(const SlabGraph& g, bool& isLayer) {
			NodeId best[3] = { kInvalidId, kInvalidId, kInvalidId };
			uint32_t bestDepth[3] = { 0, 0, 0 };
			std::function<void(NodeId, uint32_t)> walk = [&](NodeId id, uint32_t depth) {
				const SurfaceNode& n = g.nodes[id];
				if (n.kind == NodeKind::Slab) {
					return;
				}
				walk(n.a, depth + 1);
				if (n.kind == NodeKind::Weight) {
					return;
				}
				walk(n.b, depth + 1);
				const WeightedSlab a = StripToSlab(g, n.a);
				const WeightedSlab b = StripToSlab(g, n.b);
				if (!a.isSlab || !b.isSlab) {
					return;
				}
				// Slabs of different kinds do not blend; a fuzz top fits only as a Layer's (FitLayer).
				if (n.kind == NodeKind::Mix && (g.slabs[a.slab].kind != ClosureKind::Slab || g.slabs[b.slab].kind != ClosureKind::Slab)) {
					return;
				}
				int category = 2;
				if (n.kind == NodeKind::Layer) {
					category = 1;
				} else if (g.slabs[a.slab].HasMedium() == g.slabs[b.slab].HasMedium()) {
					category = 0;
				}
				if (best[category] == kInvalidId || depth > bestDepth[category]) {
					best[category] = id;
					bestDepth[category] = depth;
				}
			};
			walk(g.root, 0);
			for (int c = 0; c < 3; ++c) {
				if (best[c] != kInvalidId) {
					isLayer = c == 1;
					return best[c];
				}
			}
			return kInvalidId;
		}

		uint32_t CountClosuresFrom(const SlabGraph& g, NodeId id) {
			const SurfaceNode& n = g.nodes[id];
			switch (n.kind) {
			case NodeKind::Slab: return 1;
			case NodeKind::Weight: return CountClosuresFrom(g, n.a);
			default: return CountClosuresFrom(g, n.a) + CountClosuresFrom(g, n.b);
			}
		}

		void CollectSlabs(const SlabGraph& g, NodeId id, std::vector<uint32_t>& out) {
			const SurfaceNode& n = g.nodes[id];
			if (n.kind == NodeKind::Slab) {
				out.push_back(n.slab);
				return;
			}
			CollectSlabs(g, n.a, out);
			if (n.kind == NodeKind::Mix || n.kind == NodeKind::Layer) {
				CollectSlabs(g, n.b, out);
			}
		}

		std::array<double, 4> GreyTexel(const SlabGraph&, const ValueNode&) {
			return { 0.5, 0.5, 0.5, 1.0 };
		}

		const char* AlphaModeName(AlphaMode mode) {
			switch (mode) {
			case AlphaMode::Opaque: return "opaque";
			case AlphaMode::Mask: return "mask";
			case AlphaMode::Blend: return "blend";
			}
			return "?";
		}

	} // namespace

	SlabGraph OptimizeGraph(const SlabGraph& graph, bool pruneEndpoints, std::vector<std::string>* notes) {
		SlabGraph optimized = Optimizer(graph, pruneEndpoints, notes).Run();
		if (optimized.root == kInvalidId) {
			// Everything had zero weight: keep the endpoints so a valid (fully transparent) surface remains.
			if (notes) {
				notes->push_back("the surface has zero coverage everywhere; kept its endpoints");
			}
			optimized = Optimizer(graph, false, notes).Run();
		}
		// Drop values and slabs the simplified surface no longer reads.
		return Reemit(optimized, false);
	}

	SlabGraph ExpandToTree(const SlabGraph& graph, uint32_t* addedInstances) {
		SlabGraph tree = Reemit(graph, true);
		if (addedInstances) {
			const SlabGraph dag = Reemit(graph, false);
			*addedInstances = static_cast<uint32_t>(tree.nodes.size() - dag.nodes.size());
		}
		return tree;
	}

	ValueId AppendCoverageValue(SlabGraph& graph) {
		Writer w(std::move(graph), false);
		std::function<ValueId(NodeId)> coverage = [&](NodeId id) -> ValueId {
			const SurfaceNode n = w.g.nodes[id];
			switch (n.kind) {
			case NodeKind::Slab: return w.Scalar(1.0);
			case NodeKind::Weight: return w.Mul(n.weight, coverage(n.a));
			case NodeKind::Mix: return w.Lerp(coverage(n.a), coverage(n.b), n.weight);
			case NodeKind::Layer: {
				const ValueId top = coverage(n.a);
				return w.Add(top, w.Mul(coverage(n.b), w.OneMinus(top)));
			}
			}
			return kInvalidId;
		};
		const ValueId result = coverage(w.g.root);
		graph = std::move(w.g);
		return result;
	}

	uint32_t CountClosures(const SlabGraph& graph) {
		return graph.root < graph.nodes.size() ? CountClosuresFrom(graph, graph.root) : 0u;
	}

	uint32_t CountBases(const SlabGraph& graph) {
		if (graph.root >= graph.nodes.size()) {
			return 0;
		}
		std::vector<uint32_t> slabs;
		CollectSlabs(graph, graph.root, slabs);
		std::vector<const NormalInput*> bases;
		for (uint32_t s : slabs) {
			const NormalInput& n = graph.slabs[s].normal;
			if (std::none_of(bases.begin(), bases.end(), [&](const NormalInput* b) { return SameNormal(*b, n); })) {
				bases.push_back(&n);
			}
		}
		return static_cast<uint32_t>(bases.size());
	}

	uint32_t CountTextureSamples(const SlabGraph& graph, ValueId value) {
		std::set<std::tuple<uint32_t, uint32_t, double, double, double, double, double>> samples;
		std::vector<bool> seen(graph.values.size(), false);
		std::function<void(ValueId)> visit = [&](ValueId id) {
			if (id >= graph.values.size() || seen[id]) {
				return;
			}
			seen[id] = true;
			const ValueNode& v = graph.values[id];
			if (v.op == ValueOp::Texture) {
				const UvTransform& t = v.uvTransform;
				samples.insert({ v.texture, v.uvSet, t.offset[0], t.offset[1], t.scale[0], t.scale[1], t.rotation });
			}
			for (uint32_t i = 0; i < ValueOpArity(v.op); ++i) {
				visit(v.args[i]);
			}
		};
		visit(value);
		return static_cast<uint32_t>(samples.size());
	}

	TierResult SimplifyToTier(const SlabGraph& tree, uint32_t maxClosures) {
		TierResult tier;
		tier.maxClosures = maxClosures;
		SlabGraph g = tree;
		for (uint32_t guard = 0; guard < kMaxExpandedSurfaceNodes && CountClosures(g) > maxClosures; ++guard) {
			bool isLayer = false;
			const NodeId target = PickMerge(g, isLayer);
			if (target == kInvalidId) {
				break;
			}
			g = Reemit(g, true, [&](NodeId source, Writer& w, ImportMemo& memo) -> std::optional<NodeId> {
				if (source != target) {
					return std::nullopt;
				}
				Merger merger(g, w, memo, tier);
				return isLayer ? merger.FitLayer(source) : merger.MergeMix(source);
			});
		}
		tier.graph = std::move(g);
		tier.closureCount = CountClosures(tier.graph);
		tier.bytesPerPixel = kSlabHeaderBytes + kSlabExtraClosureBytes * (tier.closureCount > 0 ? tier.closureCount - 1 : 0);
		tier.program = AnalyzeProgram(tier.graph);
		return tier;
	}

	CompileResult CompileSurface(const SlabGraph& graph, const CompileOptions& options) {
		CompileResult r;
		r.diagnostics = Validate(graph);
		if (HasErrors(r.diagnostics)) {
			return r;
		}
		const SlabGraph optimized = OptimizeGraph(graph, options.pruneEndpoints, &r.notes);

		std::vector<uint64_t> counts(optimized.nodes.size(), 0);
		const uint64_t expanded = ExpandedCount(optimized, optimized.root, counts);
		if (expanded > kMaxExpandedSurfaceNodes) {
			r.diagnostics.push_back({ Severity::Error, DiagnosticCode::UnboundedExpansion, DiagnosticSubject::Graph, kInvalidId,
				Fmt("the surface expands to %llu contextual instances (%zu shared nodes); the limit is %u. A node reached through "
					"several parents is one instance per path.",
					static_cast<unsigned long long>(expanded), optimized.nodes.size(), kMaxExpandedSurfaceNodes) });
			return r;
		}
		r.surface = ExpandToTree(optimized, &r.contextualInstances);
		r.valid = true;
		if (r.contextualInstances > 0) {
			r.notes.push_back(Fmt("expanded shared nodes into %u contextual instances", r.contextualInstances));
		}

		// Visibility slice.
		SlabGraph withCoverage = r.surface;
		r.visibilityCoverage = AppendCoverageValue(withCoverage);
		r.visibilityTextureSamples = CountTextureSamples(withCoverage, r.visibilityCoverage);
		const ValueNode& coverage = withCoverage.values[r.visibilityCoverage];
		const bool fullCoverage = coverage.op == ValueOp::Constant && coverage.constant[0] == 1.0;
		const AlphaMode mode = graph.visibility.alphaMode;
		if (mode != AlphaMode::Opaque && r.visibilityTextureSamples > kMaxVisibilityTextureSamples) {
			r.diagnostics.push_back({ Severity::Error, DiagnosticCode::UnsupportedVisibilityInput, DiagnosticSubject::Graph, kInvalidId,
				Fmt("alpha %s reads the root coverage, which samples %u textures; the visibility slice samples at most %u", AlphaModeName(mode),
					r.visibilityTextureSamples, kMaxVisibilityTextureSamples) });
		}
		if (mode == AlphaMode::Mask && fullCoverage) {
			r.diagnostics.push_back({ Severity::Warning, DiagnosticCode::UnsupportedVisibilityInput, DiagnosticSubject::Graph, kInvalidId,
				"alpha mask on a surface whose coverage is 1 everywhere: the test never discards" });
		}
		if (mode == AlphaMode::Opaque && !fullCoverage) {
			r.diagnostics.push_back({ Severity::Warning, DiagnosticCode::UnsupportedVisibilityInput, DiagnosticSubject::Graph, kInvalidId,
				"opaque surface with root coverage below 1: visibility keeps every sample, so the uncovered fraction has no background" });
		}
		if (coverage.op == ValueOp::Constant && coverage.constant[0] == 0.0) {
			r.diagnostics.push_back({ Severity::Warning, DiagnosticCode::EmptySurface, DiagnosticSubject::Graph, kInvalidId,
				"the surface has zero coverage everywhere" });
		}
		r.basisCount = CountBases(r.surface);

		// Tiers, each measured against the full surface.
		const TexelSampler sampler = options.errorSampler ? options.errorSampler : TexelSampler(GreyTexel);
		const ComposedSurface fullComposed = ComposeSurface(r.surface, sampler);
		const SurfaceReference full(fullComposed);
		constexpr double kErrorMu[] = { 1.0, 0.5, 0.2 };
		std::array<Vec3, 3> fullAlbedo;
		for (int i = 0; i < 3; ++i) {
			fullAlbedo[i] = full.DirectionalAlbedo(DirectionFromCosine(kErrorMu[i]), 64);
		}
		for (uint32_t budget : kClosureTiers) {
			if (budget > options.maxClosures) {
				break;
			}
			TierResult tier = SimplifyToTier(r.surface, budget);
			if (tier.closureCount == CountClosures(r.surface)) {
				tier.albedoError = 0.0;
				tier.coverageError = 0.0;
			} else {
				const ComposedSurface composed = ComposeSurface(tier.graph, sampler);
				const SurfaceReference reference(composed);
				for (int i = 0; i < 3; ++i) {
					const Vec3 albedo = reference.DirectionalAlbedo(DirectionFromCosine(kErrorMu[i]), 64);
					const Vec3 f = fullAlbedo[i];
					const double channels[3][2] = { { albedo.x, f.x }, { albedo.y, f.y }, { albedo.z, f.z } };
					for (const auto& ch : channels) {
						tier.albedoError = (std::max)(tier.albedoError, std::abs(ch[0] - ch[1]) / (std::max)(ch[1], 0.02));
					}
				}
				tier.coverageError = std::abs(composed.root.coverage - fullComposed.root.coverage);
			}
			tier.acceptable = tier.closureCount <= budget && tier.program.programTemplate != ProgramTemplate::Unsupported &&
				tier.albedoError <= options.acceptableError;
			r.tiers.push_back(std::move(tier));
		}
		for (int i = static_cast<int>(r.tiers.size()); i-- > 0;) {
			if (r.tiers[i].acceptable) {
				r.selectedTier = i;
				break;
			}
		}
		if (r.selectedTier < 0) {
			r.diagnostics.push_back({ Severity::Warning, DiagnosticCode::FallbackTaken, DiagnosticSubject::Graph, kInvalidId,
				"no tier represents this surface acceptably (template and error budget); the material takes its declared fallback" });
		}
		return r;
	}

	std::string FormatCompileReport(const SlabGraph& source, const CompileResult& r, const std::function<uint32_t(ProgramTemplate)>& templateInstructions) {
		std::ostringstream out;
		char identity[32];
		std::snprintf(identity, sizeof(identity), "0x%016llx", static_cast<unsigned long long>(source.sourceIdentity));
		out << "material \"" << source.sourceName << "\" " << identity << "\n";
		std::snprintf(identity, sizeof(identity), "0x%016llx", static_cast<unsigned long long>(TopologyHash(source)));
		out << "  source: " << source.nodes.size() << " surface nodes, " << source.slabs.size() << " slabs, " << source.values.size() << " values, "
			<< source.textures.size() << " textures; topology " << identity << "; alpha " << AlphaModeName(source.visibility.alphaMode)
			<< (source.visibility.twoSided ? ", two-sided" : "") << "\n";
		if (r.valid) {
			out << "  compiled: " << r.surface.nodes.size() << " nodes (" << r.contextualInstances << " contextual instances added), "
				<< CountClosures(r.surface) << " closures, " << r.basisCount << " shading bases, visibility coverage reads "
				<< r.visibilityTextureSamples << " texture samples\n";
		}
		for (const std::string& note : r.notes) {
			out << "  optimizer: " << note << "\n";
		}
		for (size_t i = 0; i < r.tiers.size(); ++i) {
			const TierResult& t = r.tiers[i];
			out << "  tier " << t.maxClosures << ": template " << ProgramTemplateName(t.program.programTemplate) << ", " << t.closureCount << " closures, "
				<< t.bytesPerPixel << " B/pixel beyond V1, " << t.program.textureSampleCount << " texture samples";
			if (templateInstructions) {
				const uint32_t instructions = templateInstructions(t.program.programTemplate);
				if (instructions > 0) {
					out << ", " << instructions << " instructions";
				}
			}
			out << Fmt(", albedo error %.3g, coverage error %.3g", t.albedoError, t.coverageError) << (t.acceptable ? "" : " (not acceptable)")
				<< (static_cast<int>(i) == r.selectedTier ? " [selected]" : "") << "\n";
			for (const std::string& m : t.merges) {
				out << "    merge: " << m << "\n";
			}
			for (const std::string& l : t.lost) {
				out << "    lost: " << l << "\n";
			}
		}
		if (r.valid && r.selectedTier < 0) {
			out << "  fallback: no tier is acceptable\n";
		}
		if (!r.diagnostics.empty()) {
			std::istringstream lines(FormatDiagnostics(source, r.diagnostics));
			for (std::string line; std::getline(lines, line);) {
				out << "  " << line << "\n";
			}
		}
		return out.str();
	}

} // namespace slab
