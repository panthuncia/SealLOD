#include "SlabCore/SlabNormalForm.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabTables.h"

namespace slab {

	namespace {

		// The fuzz kinds read only the fuzz table (as in SlabCompose.cpp).
		const SlabTables& FuzzTables() {
			static const SlabTables tables = [] {
				SlabTables t;
				t.fuzz = BuildFuzzTable(t.fuzzRoughnessCount, t.fuzzMuCount);
				return t;
			}();
			return tables;
		}

		FuzzParameters FuzzOf(const SlabParameters& p) { return { Clamp01(p.diffuseAlbedo), std::clamp(p.roughness, 0.0, 1.0) }; }

		Vec3 PowVec(Vec3 base, double exponent) {
			const auto p = [&](double b) { return std::pow(std::clamp(b, 0.0, 1.0), exponent); };
			return { p(base.x), p(base.y), p(base.z) };
		}

		// As SlabCompose.cpp: a medium slab's normal-incidence transmittance through `thickness` meters; opaque transmits nothing.
		Vec3 MediumTransmittance(const SlabParameters& p, double thickness) {
			if (!p.hasMedium) {
				return Splat(0.0);
			}
			if (thickness <= 0.0) {
				return Splat(1.0);
			}
			return PowVec(p.mediumTransmittance, thickness / (std::max)(p.mediumDistance, 1.0e-12));
		}

		LobeValues Scale(const LobeValues& a, Vec3 s) { return { a.diffuse * s, a.specular * s }; }
		LobeValues Scale(const LobeValues& a, double s) { return { a.diffuse * s, a.specular * s }; }
		LobeValues Add(const LobeValues& a, const LobeValues& b) { return { a.diffuse + b.diffuse, a.specular + b.specular }; }

		// A closure's interface as a cover, given it is present (SlabCompose.cpp MakeCover for a one-slab top).
		CoverSummary LeafCover(const NormalFormClosure& closure) {
			CoverSummary cover;
			cover.coverage = 1.0;
			cover.weight = closure.weight;
			const SlabParameters& p = closure.parameters;
			if (p.kind == ClosureKind::Fuzz) {
				cover.kind = CoverKind::Fuzz;
				cover.transmittance = Splat(1.0);
				cover.top.kind = ClosureKind::Fuzz;
				cover.top.diffuseAlbedo = p.diffuseAlbedo;
				cover.top.roughness = p.roughness;
				cover.top.f0 = Splat(0.0);
				cover.top.f90 = Splat(0.0);
				return cover;
			}
			cover.transmittance = MediumTransmittance(p, (std::max)(closure.crossing, 0.0));
			SlabParameters interface;
			interface.diffuseAlbedo = Splat(0.0);
			interface.f0 = p.f0;
			interface.f90 = p.f90;
			interface.roughness = p.roughness;
			cover.top = interface;
			return cover;
		}

		// One-way normal-incidence transmittance of a leaf, given it is present (SlabCompose.cpp Statistics of a slab).
		Vec3 LeafTransmittance(const NormalFormClosure& closure) {
			if (closure.parameters.kind == ClosureKind::Fuzz) {
				const SurfaceCover fuzz = MakeFuzzCover(FuzzOf(closure.parameters), 1.0);
				return KindOf(fuzz).Transmission(FuzzTables(), fuzz, 1.0);
			}
			return MediumTransmittance(closure.parameters, (std::max)(closure.crossing, 0.0));
		}

		// The form read back as a binary tree: nodes 0..C-1 are the closures, C + s is split s.
		struct SplitTree {
			size_t closures = 0;
			std::vector<int> parent;
			std::vector<uint8_t> side;
			std::vector<std::array<int, 2>> child;
			std::vector<double> weight;
			std::vector<int8_t> kind; // -1 closure, else SplitKind
			int root = -1;

			explicit SplitTree(const NormalForm& form) {
				closures = form.closures.size();
				const size_t n = closures + form.splits.size();
				parent.assign(n, -1);
				side.assign(n, 0);
				child.assign(n, { -1, -1 });
				weight.assign(n, 0.0);
				kind.assign(n, -1);
				for (size_t s = 0; s < form.splits.size(); ++s) {
					weight[closures + s] = form.splits[s].weight;
					kind[closures + s] = static_cast<int8_t>(form.splits[s].kind);
				}
				for (size_t i = 0; i < closures; ++i) {
					const NormalFormClosure& c = form.closures[i];
					weight[i] = c.weight;
					for (size_t k = 0; k < c.path.size(); ++k) {
						const int node = static_cast<int>(closures + c.path[k].split);
						const int next = k + 1 < c.path.size() ? static_cast<int>(closures + c.path[k + 1].split) : static_cast<int>(i);
						child[node][c.path[k].side] = next;
						parent[next] = node;
						side[next] = c.path[k].side;
					}
				}
				if (closures > 0) {
					const NormalFormClosure& first = form.closures[0];
					root = first.path.empty() ? 0 : static_cast<int>(closures + first.path[0].split);
				}
			}

			bool IsLeaf(int n) const { return n >= 0 && static_cast<size_t>(n) < closures; }
			// P(n present | its parent present); for the root, its presence in the pixel.
			double Fraction(int n) const {
				const double denominator = parent[n] < 0 ? 1.0 : weight[parent[n]];
				return denominator > 0.0 ? std::clamp(weight[n] / denominator, 0.0, 1.0) : 0.0;
			}
		};

		CoverageStatistics Statistics(const NormalForm& form, const SplitTree& tree, int n) {
			if (tree.IsLeaf(n)) {
				return { 1.0, LeafTransmittance(form.closures[n]) };
			}
			const int a = tree.child[n][0];
			const int b = tree.child[n][1];
			CoverageStatistics sa = Statistics(form, tree, a);
			CoverageStatistics sb = Statistics(form, tree, b);
			const double fa = tree.Fraction(a);
			const double fb = tree.Fraction(b);
			sa = { sa.coverage * fa, sa.occupied * fa };
			sb = { sb.coverage * fb, sb.occupied * fb };
			if (tree.kind[n] == static_cast<int8_t>(SplitKind::Mix)) {
				return { sa.coverage + sb.coverage, sa.occupied + sb.occupied };
			}
			CoverageStatistics r;
			r.coverage = sa.coverage + sb.coverage * (1.0 - sa.coverage);
			r.occupied = sa.occupied * (1.0 - sb.coverage) + sb.occupied * (1.0 - sa.coverage) + sa.occupied * sb.occupied;
			return r;
		}

		// --- Flattening ---------------------------------------------------------------------------------------------

		// The surface tree after DAG expansion, values evaluated. A Weight with `inverted` reads 1 - its value (a Mix whose b
		// side vanished under Shannon expansion keeps its variable that way).
		struct TreeNode {
			NodeKind kind = NodeKind::Slab;
			uint32_t slab = kInvalidId;
			int a = -1;
			int b = -1; // a Layer may have no bottom (it vanished): its top keeps the Layer's thickness
			double weight = 1.0;
			ValueId weightId = kInvalidId;
			bool inverted = false;
			double thickness = 0.0;
		};

		class Flattener {
		public:
			Flattener(const SlabGraph& graph, const TexelSampler& sampler) : m_graph(graph), m_sampler(sampler) {
				m_slabs.reserve(graph.slabs.size());
				for (uint32_t i = 0; i < graph.slabs.size(); ++i) {
					m_slabs.push_back(ResolveSlabParameters(graph, i, sampler));
				}
			}

			int Expand(NodeId id) {
				const SurfaceNode& n = m_graph.nodes[id];
				TreeNode t;
				t.kind = n.kind;
				switch (n.kind) {
				case NodeKind::Slab:
					t.slab = n.slab;
					break;
				case NodeKind::Mix:
				case NodeKind::Weight:
					t.weight = WeightOf(n.weight);
					t.weightId = n.weight;
					t.a = Expand(n.a);
					if (n.kind == NodeKind::Mix) {
						t.b = Expand(n.b);
					}
					break;
				case NodeKind::Layer:
					t.thickness = n.thickness == kInvalidId ? 0.0 : (std::max)(EvaluateValue(m_graph, n.thickness, m_sampler)[0], 0.0);
					t.a = Expand(n.a);
					t.b = Expand(n.b);
					break;
				}
				return Push(t);
			}

			// Shannon expansion on every weight value two co-present operators read: tree = Mix(tree|v=0, tree|v=1, P(v)).
			int ExpandCorrelated(int root) {
				for (int guard = 0; guard < 16 && root >= 0; ++guard) {
					const ValueId v = FindCorrelated(root);
					if (v == kInvalidId) {
						break;
					}
					const double p = WeightOf(v);
					const int off = Substitute(root, v, false);
					const int on = Substitute(root, v, true);
					root = MakeMix(off, on, p, v);
				}
				return root;
			}

			void Emit(int id, double w, double crossing, std::vector<NormalFormStep>& path, NormalForm& out) {
				if (id < 0 || w <= 0.0) {
					return;
				}
				const TreeNode n = m_nodes[id];
				switch (n.kind) {
				case NodeKind::Slab: {
					NormalFormClosure c;
					c.parameters = m_slabs[n.slab];
					if (c.parameters.hasMedium) {
						c.parameters.diffuseAlbedo = Splat(0.0);
					}
					if (c.parameters.kind == ClosureKind::Fuzz) {
						c.parameters.emission = Splat(0.0);
					}
					c.weight = w;
					c.crossing = crossing;
					c.path = path;
					out.closures.push_back(std::move(c));
					break;
				}
				case NodeKind::Weight:
					Emit(n.a, w * (n.inverted ? 1.0 - n.weight : n.weight), crossing, path, out);
					break;
				case NodeKind::Mix: {
					const uint32_t s = PushSplit(out, SplitKind::Mix, w);
					path.push_back({ s, 0 });
					Emit(n.a, w * (1.0 - n.weight), crossing, path, out);
					path.back().side = 1;
					Emit(n.b, w * n.weight, crossing, path, out);
					path.pop_back();
					break;
				}
				case NodeKind::Layer: {
					const uint32_t s = PushSplit(out, SplitKind::Layer, w);
					path.push_back({ s, 0 });
					Emit(n.a, w, n.thickness, path, out);
					path.back().side = 1;
					Emit(n.b, w, crossing, path, out);
					path.pop_back();
					break;
				}
				}
			}

		private:
			double WeightOf(ValueId id) const { return id == kInvalidId ? 1.0 : std::clamp(EvaluateValue(m_graph, id, m_sampler)[0], 0.0, 1.0); }

			int Push(const TreeNode& t) {
				m_nodes.push_back(t);
				return static_cast<int>(m_nodes.size() - 1);
			}

			static uint32_t PushSplit(NormalForm& out, SplitKind kind, double w) {
				out.splits.push_back({ kind, w });
				return static_cast<uint32_t>(out.splits.size() - 1);
			}

			int MakeWeight(int a, double weight, ValueId id, bool inverted) {
				if (a < 0) {
					return -1;
				}
				TreeNode t;
				t.kind = NodeKind::Weight;
				t.a = a;
				t.weight = weight;
				t.weightId = id;
				t.inverted = inverted;
				return Push(t);
			}

			int MakeMix(int a, int b, double weight, ValueId id) {
				if (a < 0 && b < 0) {
					return -1;
				}
				if (a < 0) {
					return MakeWeight(b, weight, id, false);
				}
				if (b < 0) {
					return MakeWeight(a, weight, id, true);
				}
				TreeNode t;
				t.kind = NodeKind::Mix;
				t.a = a;
				t.b = b;
				t.weight = weight;
				t.weightId = id;
				return Push(t);
			}

			// The tree with variable v fixed; -1 is nothing.
			int Substitute(int id, ValueId v, bool value) {
				if (id < 0) {
					return -1;
				}
				const TreeNode n = m_nodes[id];
				switch (n.kind) {
				case NodeKind::Slab:
					return id;
				case NodeKind::Weight:
					if (n.weightId == v) {
						return value != n.inverted ? Substitute(n.a, v, value) : -1;
					}
					return MakeWeight(Substitute(n.a, v, value), n.weight, n.weightId, n.inverted);
				case NodeKind::Mix:
					if (n.weightId == v) {
						return Substitute(value ? n.b : n.a, v, value);
					}
					return MakeMix(Substitute(n.a, v, value), Substitute(n.b, v, value), n.weight, n.weightId);
				case NodeKind::Layer: {
					const int top = Substitute(n.a, v, value);
					const int bottom = Substitute(n.b, v, value);
					if (top < 0) {
						return bottom;
					}
					TreeNode t = n;
					t.a = top;
					t.b = bottom;
					return Push(t);
				}
				}
				return -1;
			}

			// A weight value read by two operators that are not exclusive alternatives: one is an ancestor of the other, or
			// they part at a Layer.
			ValueId FindCorrelated(int root) const {
				struct Occurrence {
					std::vector<std::pair<int, uint8_t>> path; // nodes above, with the side taken
				};
				std::map<ValueId, std::vector<Occurrence>> occurrences;
				std::vector<std::pair<int, uint8_t>> path;
				const auto walk = [&](auto&& self, int id) -> void {
					if (id < 0) {
						return;
					}
					const TreeNode& n = m_nodes[id];
					if ((n.kind == NodeKind::Mix || n.kind == NodeKind::Weight) && n.weightId != kInvalidId) {
						occurrences[n.weightId].push_back({ path });
					}
					if (n.kind == NodeKind::Slab) {
						return;
					}
					path.push_back({ id, 0 });
					self(self, n.a);
					path.back().second = 1;
					self(self, n.b);
					path.pop_back();
				};
				walk(walk, root);
				for (const auto& [value, list] : occurrences) {
					for (size_t i = 0; i < list.size(); ++i) {
						for (size_t j = i + 1; j < list.size(); ++j) {
							const auto& p = list[i].path;
							const auto& q = list[j].path;
							size_t k = 0;
							while (k < p.size() && k < q.size() && p[k] == q[k]) {
								++k;
							}
							if (k == p.size() || k == q.size()) {
								return value; // one lies on the other's path
							}
							if (m_nodes[p[k].first].kind == NodeKind::Layer) {
								return value;
							}
						}
					}
				}
				return kInvalidId;
			}

			const SlabGraph& m_graph;
			const TexelSampler& m_sampler;
			std::vector<SlabParameters> m_slabs;
			std::vector<TreeNode> m_nodes;
		};

		// Drops splits with an empty side (a Mix side or a Layer bottom that vanished) and renumbers the rest.
		void CompactSplits(NormalForm& form) {
			std::vector<std::array<bool, 2>> populated(form.splits.size(), { false, false });
			for (const NormalFormClosure& c : form.closures) {
				for (const NormalFormStep& step : c.path) {
					populated[step.split][step.side] = true;
				}
			}
			std::vector<int> remap(form.splits.size(), -1);
			std::vector<NormalFormSplit> kept;
			for (size_t s = 0; s < form.splits.size(); ++s) {
				if (populated[s][0] && populated[s][1]) {
					remap[s] = static_cast<int>(kept.size());
					kept.push_back(form.splits[s]);
				}
			}
			for (NormalFormClosure& c : form.closures) {
				std::vector<NormalFormStep> path;
				for (const NormalFormStep& step : c.path) {
					if (remap[step.split] >= 0) {
						path.push_back({ static_cast<uint32_t>(remap[step.split]), step.side });
					}
				}
				c.path = std::move(path);
			}
			form.splits = std::move(kept);
		}

		void AppendScaled(NormalForm& out, const NormalForm& source, double scale, const NormalFormStep* prefix, double crossing) {
			const uint32_t offset = static_cast<uint32_t>(out.splits.size());
			for (const NormalFormSplit& s : source.splits) {
				out.splits.push_back({ s.kind, s.weight * scale });
			}
			for (const NormalFormClosure& c : source.closures) {
				NormalFormClosure copy = c;
				copy.weight *= scale;
				copy.path.clear();
				if (prefix != nullptr) {
					copy.path.push_back(*prefix);
				}
				for (const NormalFormStep& step : c.path) {
					copy.path.push_back({ step.split + offset, step.side });
				}
				if (copy.crossing < 0.0 && crossing >= 0.0) {
					copy.crossing = crossing;
				}
				out.closures.push_back(std::move(copy));
			}
		}

		// --- Configurations of a top -----------------------------------------------------------------------------------

		struct Config {
			double probability = 1.0;
			std::vector<std::pair<int, bool>> assign; // node, present
		};

		std::vector<Config> Product(const std::vector<Config>& a, const std::vector<Config>& b) {
			std::vector<Config> out;
			for (const Config& x : a) {
				for (const Config& y : b) {
					Config c = x;
					c.probability *= y.probability;
					c.assign.insert(c.assign.end(), y.assign.begin(), y.assign.end());
					out.push_back(std::move(c));
				}
			}
			return out;
		}

		std::vector<Config> EnumAny(const SplitTree& tree, int n);

		// The states of the subtree at n given n present.
		std::vector<Config> EnumPresent(const SplitTree& tree, int n) {
			if (tree.IsLeaf(n)) {
				return { Config{} };
			}
			const int a = tree.child[n][0];
			const int b = tree.child[n][1];
			if (tree.kind[n] == static_cast<int8_t>(SplitKind::Layer)) {
				return Product(EnumAny(tree, a), EnumAny(tree, b));
			}
			std::vector<Config> out;
			const double fa = tree.Fraction(a);
			const double fb = tree.Fraction(b);
			for (int k = 0; k < 2; ++k) {
				const int chosen = k == 0 ? a : b;
				const int other = k == 0 ? b : a;
				const double f = k == 0 ? fa : fb;
				if (f <= 0.0) {
					continue;
				}
				for (Config c : EnumPresent(tree, chosen)) {
					c.probability *= f;
					c.assign.insert(c.assign.begin(), { { chosen, true }, { other, false } });
					out.push_back(std::move(c));
				}
			}
			const double none = 1.0 - fa - fb;
			if (none > 1.0e-15) {
				out.push_back(Config{ none, { { a, false }, { b, false } } });
			}
			return out;
		}

		std::vector<Config> EnumAny(const SplitTree& tree, int n) {
			const double f = tree.Fraction(n);
			std::vector<Config> out;
			if (f < 1.0) {
				out.push_back(Config{ 1.0 - f, { { n, false } } });
			}
			if (f > 0.0) {
				for (Config c : EnumPresent(tree, n)) {
					c.probability *= f;
					c.assign.insert(c.assign.begin(), { n, true });
					out.push_back(std::move(c));
				}
			}
			return out;
		}

		// What lies beneath a cover, under a condition on which nodes are present (the doc's rule N4).
		class Context {
		public:
			Context(const SplitTree& tree, const std::vector<CoverModel>& covers, const std::vector<LobeValues>& albedo)
				: m_tree(tree), m_covers(covers), m_albedo(albedo), m_state(tree.parent.size(), -1) {
			}

			void Reset() { std::fill(m_state.begin(), m_state.end(), int8_t(-1)); }

			// n and its ancestors present; a Mix ancestor's other side absent.
			void MarkPresent(int n) {
				while (n >= 0) {
					m_state[n] = 1;
					const int p = m_tree.parent[n];
					if (p >= 0 && m_tree.kind[p] == static_cast<int8_t>(SplitKind::Mix)) {
						const int other = m_tree.child[p][1 - m_tree.side[n]];
						if (other >= 0 && m_state[other] != 1) {
							m_state[other] = 0;
						}
					}
					n = p;
				}
			}
			void MarkAbsent(int n) { m_state[n] = 0; }

			// The albedo per lobe beneath node n (its interface excluded), conditioned on the marks.
			LobeValues Beneath(int n) const {
				const int p = m_tree.parent[n];
				if (p < 0) {
					return {};
				}
				if (m_tree.kind[p] == static_cast<int8_t>(SplitKind::Layer) && m_tree.side[n] == 0) {
					const int bottom = m_tree.child[p][1];
					return Add(ReflectedF(bottom), Scale(Beneath(p), RoundTripF(bottom)));
				}
				return Beneath(p);
			}

		private:
			double F(int n) const { return m_state[n] == 1 ? 1.0 : (m_state[n] == 0 ? 0.0 : m_tree.Fraction(n)); }

			// Given n present: the albedo its closures reflect up through its own interfaces, and the mean round trip of light
			// crossing it to what lies beneath (both without interreflection).
			LobeValues Reflected(int n) const {
				if (m_tree.IsLeaf(n)) {
					return m_albedo[n];
				}
				const int a = m_tree.child[n][0];
				const int b = m_tree.child[n][1];
				if (m_tree.kind[n] == static_cast<int8_t>(SplitKind::Mix)) {
					return Add(ReflectedF(a), ReflectedF(b));
				}
				return Add(ReflectedF(a), Scale(ReflectedF(b), RoundTripF(a)));
			}
			Vec3 RoundTrip(int n) const {
				if (m_tree.IsLeaf(n)) {
					return m_covers[n].MeanRoundTrip();
				}
				const int a = m_tree.child[n][0];
				const int b = m_tree.child[n][1];
				if (m_tree.kind[n] == static_cast<int8_t>(SplitKind::Mix)) {
					const double fa = F(a);
					const double fb = F(b);
					return RoundTrip(a) * fa + RoundTrip(b) * fb + Splat(1.0 - fa - fb);
				}
				return RoundTripF(a) * RoundTripF(b);
			}
			LobeValues ReflectedF(int n) const {
				const double f = F(n);
				return f > 0.0 ? Scale(Reflected(n), f) : LobeValues{};
			}
			Vec3 RoundTripF(int n) const {
				const double f = F(n);
				return f > 0.0 ? Splat(1.0 - f) + RoundTrip(n) * f : Splat(1.0);
			}

			const SplitTree& m_tree;
			const std::vector<CoverModel>& m_covers;
			const std::vector<LobeValues>& m_albedo;
			std::vector<int8_t> m_state;
		};

		SurfaceClosure KindClosureOf(const SlabParameters& p) {
			if (p.kind == ClosureKind::Fuzz) {
				return MakeFuzzClosure(FuzzOf(p));
			}
			return KindOf(p.kind).FromBase(MakeSlabClosure(p), p.kindRecord);
		}

		// The Layer splits closure i lies beneath, outermost first, as split-tree node ids.
		std::vector<int> ChainOf(const NormalForm& form, size_t i) {
			std::vector<int> chain;
			for (const NormalFormStep& step : form.closures[i].path) {
				if (form.splits[step.split].kind == SplitKind::Layer && step.side == 1) {
					chain.push_back(static_cast<int>(form.closures.size() + step.split));
				}
			}
			return chain;
		}

		uint32_t CountLeaves(const SplitTree& tree, int n) {
			if (n < 0) {
				return 0;
			}
			if (tree.IsLeaf(n)) {
				return 1;
			}
			return CountLeaves(tree, tree.child[n][0]) + CountLeaves(tree, tree.child[n][1]);
		}

	} // namespace

	NormalForm FlattenSurface(const SlabGraph& graph, const TexelSampler& sampler, const FlattenOptions& options) {
		NormalForm form;
		if (graph.ambientOcclusion != kInvalidId) {
			form.occlusion = std::clamp(EvaluateValue(graph, graph.ambientOcclusion, sampler)[0], 0.0, 1.0);
		}
		if (graph.root >= graph.nodes.size()) {
			return form;
		}
		Flattener flattener(graph, sampler);
		int root = flattener.Expand(graph.root);
		if (options.expandCorrelatedMasks) {
			root = flattener.ExpandCorrelated(root);
		}
		std::vector<NormalFormStep> path;
		flattener.Emit(root, 1.0, -1.0, path, form);
		CompactSplits(form);
		return form;
	}

	NormalForm MixOver(const NormalForm& base, const NormalForm& other, double w) {
		if (w <= 0.0) {
			return base;
		}
		if (w >= 1.0) {
			return other;
		}
		NormalForm out;
		out.occlusion = base.occlusion * (1.0 - w) + other.occlusion * w;
		if (base.closures.empty() || other.closures.empty()) {
			AppendScaled(out, base.closures.empty() ? other : base, base.closures.empty() ? w : 1.0 - w, nullptr, -1.0);
			return out;
		}
		out.splits.push_back({ SplitKind::Mix, 1.0 });
		const NormalFormStep a{ 0, 0 };
		const NormalFormStep b{ 0, 1 };
		AppendScaled(out, base, 1.0 - w, &a, -1.0);
		AppendScaled(out, other, w, &b, -1.0);
		return out;
	}

	NormalForm LayerOver(const NormalForm& base, const NormalForm& top, double coverage, double thickness) {
		if (coverage <= 0.0 || top.closures.empty()) {
			return base;
		}
		const double c = (std::min)(coverage, 1.0);
		const double d = (std::max)(thickness, 0.0);
		NormalForm out;
		out.occlusion = base.occlusion;
		if (base.closures.empty()) {
			AppendScaled(out, top, c, nullptr, d);
			return out;
		}
		out.splits.push_back({ SplitKind::Layer, 1.0 });
		const NormalFormStep t{ 0, 0 };
		const NormalFormStep b{ 0, 1 };
		AppendScaled(out, top, c, &t, d);
		AppendScaled(out, base, 1.0, &b, -1.0);
		return out;
	}

	CoverageStatistics NormalFormStatistics(const NormalForm& form) {
		const SplitTree tree(form);
		if (tree.root < 0) {
			return {};
		}
		const CoverageStatistics s = Statistics(form, tree, tree.root);
		const double f = tree.Fraction(tree.root);
		return { s.coverage * f, s.occupied * f };
	}

	NormalFormCounts CountNormalForm(const NormalForm& form) {
		NormalFormCounts counts;
		const SplitTree tree(form);
		counts.closures = static_cast<uint32_t>(form.closures.size());
		counts.splits = static_cast<uint32_t>(form.splits.size());
		for (size_t s = 0; s < form.splits.size(); ++s) {
			if (form.splits[s].kind == SplitKind::Layer) {
				++counts.groups;
				counts.coverReferences += CountLeaves(tree, tree.child[form.closures.size() + s][0]);
			}
		}
		for (size_t i = 0; i < form.closures.size(); ++i) {
			const std::vector<int> chain = ChainOf(form, i);
			counts.maxChain = (std::max)(counts.maxChain, static_cast<uint32_t>(chain.size()));
			std::vector<Config> joint{ Config{} };
			for (int g : chain) {
				joint = Product(joint, EnumAny(tree, tree.child[g][0]));
			}
			counts.chainStates += static_cast<uint32_t>(joint.size());
			for (const Config& c : joint) {
				for (const auto& [node, present] : c.assign) {
					counts.interreflections += present && tree.IsLeaf(node) ? 1u : 0u;
				}
			}
		}
		return counts;
	}

	NormalFormModel::NormalFormModel(NormalForm form, InterreflectionContext context) : m_form(std::move(form)) {
		const size_t count = m_form.closures.size();
		m_models.reserve(count);
		m_covers.reserve(count);
		std::vector<LobeValues> albedo(count);
		for (size_t i = 0; i < count; ++i) {
			const NormalFormClosure& c = m_form.closures[i];
			m_models.emplace_back(c.parameters);
			m_covers.emplace_back(LeafCover(c));
			if (IsKindClosure(i)) {
				const SurfaceClosure kind = KindClosureOf(c.parameters);
				const SurfaceResponse average = KindOf(kind).AverageAlbedo(FuzzTables(), kind);
				albedo[i] = { average.diffuse, average.specular };
			} else {
				albedo[i] = AverageLobeAlbedo(c.parameters, m_models[i].SpecularAverageAlbedo());
			}
		}

		const SplitTree tree(m_form);
		Context ctx(tree, m_covers, albedo);
		m_factors.resize(count);
		for (size_t i = 0; i < count; ++i) {
			const std::vector<int> chain = ChainOf(m_form, i);
			if (chain.empty()) {
				continue;
			}
			// Resolves g for the present leaves of a configuration, with the condition the context mode asks for.
			const auto resolve = [&](const Config& config) {
				State state;
				state.probability = config.probability;
				for (const auto& [node, present] : config.assign) {
					if (!present || !tree.IsLeaf(node)) {
						continue;
					}
					ctx.Reset();
					if (context == InterreflectionContext::ChainStates) {
						ctx.MarkPresent(static_cast<int>(i));
						for (const auto& [n, p] : config.assign) {
							if (p) {
								ctx.MarkPresent(n);
							} else {
								ctx.MarkAbsent(n);
							}
						}
					} else if (context == InterreflectionContext::ClosureAndCover) {
						ctx.MarkPresent(static_cast<int>(i));
						ctx.MarkPresent(node);
					}
					const LobeValues below = ctx.Beneath(node);
					state.leaves.push_back({ static_cast<uint32_t>(node), m_covers[node].Interreflection(below.diffuse, below.specular) });
				}
				return state;
			};
			if (context == InterreflectionContext::ChainStates) {
				std::vector<Config> joint{ Config{} };
				for (int g : chain) {
					joint = Product(joint, EnumAny(tree, tree.child[g][0]));
				}
				Factor factor;
				for (const Config& c : joint) {
					factor.push_back(resolve(c));
				}
				m_factors[i].push_back(std::move(factor));
			} else {
				for (int g : chain) {
					Factor factor;
					for (const Config& c : EnumAny(tree, tree.child[g][0])) {
						factor.push_back(resolve(c));
					}
					m_factors[i].push_back(std::move(factor));
				}
			}
		}
	}

	LobeValues NormalFormModel::Attenuation(size_t closure, double muL, double muV, bool emission) const {
		const double w = m_form.closures[closure].weight;
		LobeValues result{ Splat(w), Splat(w) };
		for (const Factor& factor : m_factors[closure]) {
			LobeValues sum;
			for (const State& state : factor) {
				Vec3 d = Splat(state.probability);
				Vec3 s = Splat(state.probability);
				for (const auto& [leaf, g] : state.leaves) {
					const CoverModel& cover = m_covers[leaf];
					const Vec3 t = emission ? cover.Transmission(muV) : cover.Transmission(muL) * cover.Transmission(muV);
					d = d * t * (emission ? g.emission : g.diffuse);
					s = s * t * g.specular;
				}
				sum.diffuse += d;
				sum.specular += s;
			}
			result.diffuse = result.diffuse * sum.diffuse;
			result.specular = result.specular * sum.specular;
		}
		return result;
	}

	LobeValues NormalFormModel::ClosureTransfer(size_t closure, double muL, double muV) const { return Attenuation(closure, muL, muV, false); }

	Vec3 NormalFormModel::Evaluate(Vec3 l, Vec3 v) const {
		Vec3 sum;
		if (l.z <= 0.0 || v.z <= 0.0) {
			return sum;
		}
		for (size_t i = 0; i < m_form.closures.size(); ++i) {
			const LobeValues transfer = ClosureTransfer(i, l.z, v.z);
			if (IsKindClosure(i)) {
				const SurfaceClosure kind = KindClosureOf(m_form.closures[i].parameters);
				const SurfaceResponse f = KindOf(kind).EvaluateLocal(FuzzTables(), kind, l, v);
				sum += transfer.specular * f.specular + transfer.diffuse * f.diffuse;
				continue;
			}
			sum += transfer.specular * m_models[i].EvaluateSpecular(l, v) + transfer.diffuse * m_models[i].EvaluateDiffuse(l, v);
		}
		return sum;
	}

	Vec3 NormalFormModel::Emission(Vec3 v) const {
		Vec3 sum;
		if (v.z <= 0.0) {
			return sum;
		}
		for (size_t i = 0; i < m_form.closures.size(); ++i) {
			sum += Attenuation(i, 1.0, v.z, true).diffuse * m_form.closures[i].parameters.emission;
		}
		return sum;
	}

	Vec3 NormalFormModel::EmissionAtNormalIncidence() const {
		Vec3 sum;
		for (size_t i = 0; i < m_form.closures.size(); ++i) {
			sum += Attenuation(i, 1.0, 1.0, true).diffuse * m_form.closures[i].parameters.emission;
		}
		return sum;
	}

	Vec3 NormalFormModel::DirectionalAlbedo(Vec3 v, uint32_t gridSize) const {
		Vec3 sum;
		for (size_t i = 0; i < m_form.closures.size(); ++i) {
			if (IsKindClosure(i)) {
				const SurfaceClosure kind = KindClosureOf(m_form.closures[i].parameters);
				const ClosureKindModel& model = KindOf(kind);
				for (uint32_t lobe = 0; lobe < kLobesPerClosure; ++lobe) {
					if (!model.LobeEligible(kind, lobe)) {
						continue;
					}
					Vec3 lobeSum;
					for (uint32_t a = 0; a < gridSize; ++a) {
						for (uint32_t b = 0; b < gridSize; ++b) {
							const Vec3 l = model.SampleLocal(FuzzTables(), kind, v, (a + 0.5) / gridSize, (b + 0.5) / gridSize, lobe);
							const double pdf = model.PdfLocal(FuzzTables(), kind, l, v, lobe);
							if (l.z <= 0.0 || !(pdf > 0.0)) {
								continue;
							}
							const SurfaceResponse f = model.EvaluateLocal(FuzzTables(), kind, l, v);
							const LobeValues transfer = ClosureTransfer(i, l.z, v.z);
							lobeSum += lobe == kSpecularLobe ? f.specular * transfer.specular * (l.z / pdf) : f.diffuse * transfer.diffuse * (l.z / pdf);
						}
					}
					sum += lobeSum * (1.0 / (double(gridSize) * gridSize));
				}
				continue;
			}
			sum += m_models[i].DirectionalAlbedo(
				v, [&](Vec3 l) { return ClosureTransfer(i, l.z, v.z).specular; }, [&](Vec3 l) { return ClosureTransfer(i, l.z, v.z).diffuse; }, gridSize);
		}
		return sum;
	}

	bool EnumeratedSurfaceReference::Build(const SlabGraph& graph, const TexelSampler& sampler, EnumeratedSurfaceReference& out, uint32_t maxVariables) {
		out.m_paths.clear();
		if (graph.root >= graph.nodes.size()) {
			return true;
		}
		const auto weightOf = [&](ValueId id) { return id == kInvalidId ? 1.0 : std::clamp(EvaluateValue(graph, id, sampler)[0], 0.0, 1.0); };
		std::map<ValueId, uint32_t> variables;
		std::vector<double> probabilities;
		const auto collect = [&](auto&& self, NodeId id) -> void {
			const SurfaceNode& n = graph.nodes[id];
			if ((n.kind == NodeKind::Mix || n.kind == NodeKind::Weight) && !variables.contains(n.weight)) {
				variables.emplace(n.weight, static_cast<uint32_t>(probabilities.size()));
				probabilities.push_back(weightOf(n.weight));
			}
			if (n.kind != NodeKind::Slab) {
				self(self, n.a);
				if (n.kind == NodeKind::Mix || n.kind == NodeKind::Layer) {
					self(self, n.b);
				}
			}
		};
		collect(collect, graph.root);
		if (probabilities.size() > maxVariables) {
			return false;
		}

		struct Entry {
			NodeId leaf = kInvalidId;
			ValueId thickness = kInvalidId; // of the nearest Layer whose top holds it
		};
		const uint64_t assignments = uint64_t{ 1 } << probabilities.size();
		for (uint64_t mask = 0; mask < assignments; ++mask) {
			double probability = 1.0;
			for (size_t v = 0; v < probabilities.size(); ++v) {
				probability *= ((mask >> v) & 1u) ? probabilities[v] : 1.0 - probabilities[v];
			}
			if (probability == 0.0) {
				continue;
			}
			const auto isSet = [&](ValueId weight) { return ((mask >> variables.at(weight)) & 1u) != 0u; };
			std::vector<Entry> stack;
			const auto build = [&](auto&& self, NodeId id, ValueId thickness) -> void {
				const SurfaceNode& n = graph.nodes[id];
				switch (n.kind) {
				case NodeKind::Slab:
					stack.push_back({ id, thickness });
					break;
				case NodeKind::Mix:
					self(self, isSet(n.weight) ? n.b : n.a, thickness);
					break;
				case NodeKind::Weight:
					if (isSet(n.weight)) {
						self(self, n.a, thickness);
					}
					break;
				case NodeKind::Layer:
					self(self, n.a, n.thickness);
					self(self, n.b, thickness);
					break;
				}
			};
			build(build, graph.root, kInvalidId);
			if (stack.empty()) {
				continue;
			}
			SlabGraph g = graph;
			NodeId head = stack.back().leaf;
			for (size_t k = stack.size() - 1; k-- > 0;) {
				SurfaceNode layer;
				layer.kind = NodeKind::Layer;
				layer.a = stack[k].leaf;
				layer.b = head;
				layer.thickness = stack[k].thickness;
				g.nodes.push_back(layer);
				head = static_cast<NodeId>(g.nodes.size() - 1);
			}
			g.root = head;
			out.m_paths.push_back(Path{ probability, SurfaceReference(ComposeSurface(g, sampler)) });
		}
		return true;
	}

	Vec3 EnumeratedSurfaceReference::Evaluate(Vec3 l, Vec3 v) const {
		Vec3 sum;
		for (const Path& p : m_paths) {
			sum += p.reference.Evaluate(l, v) * p.probability;
		}
		return sum;
	}

	Vec3 EnumeratedSurfaceReference::Emission(Vec3 v) const {
		Vec3 sum;
		for (const Path& p : m_paths) {
			sum += p.reference.Emission(v) * p.probability;
		}
		return sum;
	}

} // namespace slab
