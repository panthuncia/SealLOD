#include "SlabCore/SlabFit.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <sstream>
#include <tuple>
#include <utility>

#include "SlabCore/SlabCompose.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabRecord.h"
#include "SlabKindMath.h"

namespace slab {

	namespace {

		using detail::SpecularAlbedo;


		bool Transmits(const SlabParameters& p) { return p.hasMedium || p.kind == ClosureKind::Fuzz; }

		Vec3 SpecularAverage(const SlabTables& t, const SlabParameters& p) {
			return LookupSpecularAverage(t, Clamp01(p.f0), Clamp01(p.f90), p.roughness);
		}

		// A specular albedo E = a F0 + b F90 + c F_ms(F_avg) as the fit solves it, at one mu (a, b the albedo split, c = 1 - Ess) or
		// on average (A, B, 1 - E_avg): F_avg = (20 F0 + F90) / 21 and F_ms = E_avg F_avg^2 / (1 - (1 - E_avg) F_avg)
		// (SlabKindMath.h MultipleScatteringFresnel).
		struct SpecularTerms {
			double a = 0.0, b = 0.0, complement = 0.0, averageComplement = 0.0; // complement 1 - Ess (or 1 - E_avg), 1 - E_avg
		};
		SpecularTerms DirectionalTermsOf(const SlabTables& t, double roughness, double mu) {
			const GgxAlbedoTerms g = LookupGgx(t, roughness, mu), avg = LookupGgxAverage(t, roughness);
			return { g.a, g.b, (std::max)(1.0 - g.Ess(), 0.0), std::clamp(1.0 - avg.Ess(), 0.0, 1.0) };
		}
		SpecularTerms AverageTermsOf(const SlabTables& t, double roughness) {
			const GgxAlbedoTerms avg = LookupGgxAverage(t, roughness);
			const double averageComplement = std::clamp(1.0 - avg.Ess(), 0.0, 1.0);
			return { avg.a, avg.b, averageComplement, averageComplement };
		}

		// The F_avg u where p - q u = k u^2 / (1 - e u) (k = c E_avg, e = 1 - E_avg): the root of (q e - k) u^2 - (p e + q) u + p
		// that tends to p / q as k and e vanish, in the form without cancellation, 2 p / ((p e + q) + sqrt((p e - q)^2 + 4 k p)).
		// It is the one in [0, 1 / e) where p > 0 (g(u) = q u + k u^2 / (1 - e u) rises there from 0). `otherwise` where the
		// denominator vanishes.
		double FresnelAverageRoot(double p, double q, double k, double e, double otherwise) {
			const double denominator = (p * e + q) + std::sqrt((std::max)((p * e - q) * (p * e - q) + 4.0 * k * p, 0.0));
			return denominator > 1.0e-12 ? 2.0 * p / denominator : otherwise;
		}
		// E = goal with F0 given, solved for F90 (= 21 F_avg - 20 F0).
		double SolveF90(const SpecularTerms& m, double f0, double goal, double otherwise) {
			const double u = FresnelAverageRoot(goal - m.a * f0 + 20.0 * m.b * f0, 21.0 * m.b, m.complement * (1.0 - m.averageComplement),
				m.averageComplement, std::nan(""));
			return std::isnan(u) ? otherwise : 21.0 * u - 20.0 * f0;
		}
		// E = goal with F90 given, solved for F0 (= (21 F_avg - F90) / 20).
		double SolveF0(const SpecularTerms& m, double f90, double goal, double otherwise) {
			const double u = FresnelAverageRoot(goal + m.a * f90 / 20.0 - m.b * f90, 21.0 * m.a / 20.0, m.complement * (1.0 - m.averageComplement),
				m.averageComplement, std::nan(""));
			return std::isnan(u) ? otherwise : (21.0 * u - f90) / 20.0;
		}

		// A closure as the kinds see it.
		SurfaceClosure KindClosure(const SlabParameters& p) { return MakeKindClosure(p); }

		LobeValues AverageLobes(const SlabTables& t, const SlabParameters& p) {
			if (p.kind == ClosureKind::Slab) {
				return AverageLobeAlbedo(p, SpecularAverage(t, p));
			}
			const SurfaceClosure k = KindClosure(p);
			const SurfaceResponse r = KindOf(k).AverageAlbedo(t, k);
			return { r.diffuse, r.specular };
		}

		LobeValues DirectionalLobes(const SlabTables& t, const SlabParameters& p, double mu) {
			const SurfaceClosure k = p.kind == ClosureKind::Slab ? MakeSlabClosure(p) : KindClosure(p);
			const SurfaceResponse r = KindOf(k).Albedo(t, k, mu);
			return { r.diffuse, r.specular };
		}

		// Gives a closure the medium flag and the leaf transmittance T (what LeafTransmittanceOf then reads), by crossing its
		// medium over the distance it is crossed (1 m where it is crossed over none).
		void SetTransmittance(NormalFormClosure& c, bool hasMedium, Vec3 transmittance) {
			c.parameters.hasMedium = hasMedium;
			if (!hasMedium) {
				return;
			}
			const double d = c.crossing > 0.0 ? c.crossing : 1.0;
			c.crossing = d;
			c.parameters.mediumDistance = d;
			c.parameters.mediumTransmittance = Clamp01(transmittance);
		}

		double Mean(double a, double b, double wa, double wb, double s) { return (a * wa + b * wb) / s; }
		Vec3 Mean(Vec3 a, Vec3 b, double wa, double wb, double s) { return (a * wa + b * wb) * (1.0 / s); }

		// Sets the specular average per channel to `target` (A F0 + B F90 + (1 - E_avg) F_ms) with F90 as the free parameter, so
		// F0 (normal incidence) is kept. Where F90 would leave [0, 1], F90 is clamped and F0 solved instead (within [0, 1]).
		// Continuous in the target and in F0.
		void MatchSpecular(const SlabTables& t, SlabParameters& p, Vec3 target) {
			const SpecularTerms m = AverageTermsOf(t, p.roughness);
			for (int i = 0; i < 3; ++i) {
				const double goal = std::clamp(target[i], 0.0, 1.0);
				const double f0 = std::clamp(p.f0[i], 0.0, 1.0);
				double f90 = SolveF90(m, f0, goal, std::clamp(p.f90[i], 0.0, 1.0));
				double g0 = f0;
				if (f90 < 0.0 || f90 > 1.0) {
					f90 = std::clamp(f90, 0.0, 1.0);
					g0 = std::clamp(SolveF0(m, f90, goal, f0), 0.0, 1.0);
				}
				p.f0[i] = g0;
				p.f90[i] = f90;
			}
		}

		// Sets the diffuse average per channel to `target` by the diffuse albedo (monotone in rho: bisection on [0, 1]).
		void MatchDiffuse(SlabParameters& p, Vec3 specularAverage, Vec3 target) {
			for (int i = 0; i < 3; ++i) {
				double lo = 0.0, hi = 1.0;
				for (int it = 0; it < 48; ++it) {
					const double mid = 0.5 * (lo + hi);
					SlabParameters q = p;
					q.diffuseAlbedo[i] = mid;
					(AverageLobeAlbedo(q, specularAverage).diffuse[i] > target[i] ? hi : lo) = mid;
				}
				p.diffuseAlbedo[i] = 0.5 * (lo + hi);
			}
		}

		void MatchAverages(const SlabTables& t, SlabParameters& p, const LobeValues& target) {
			MatchSpecular(t, p, target.specular);
			MatchDiffuse(p, SpecularAverage(t, p), target.diffuse);
		}

		// la and lb: the average lobe albedos the merge keeps (the area-weighted mean). MergeClosures passes the inputs' own,
		// before ToSlab, so a merge of any kinds keeps their energy: ToSlab matches the diffuse at normal incidence, not on
		// average (EXTERNAL_TWO_TONE's average moved 0.067).
		SlabParameters MergeSlabParameters(const SlabTables& t, const SlabParameters& a, const SlabParameters& b, double wa, double wb, const LobeValues& la,
			const LobeValues& lb) {
			const double s = wa + wb;
			SlabParameters p = a;
			p.kind = ClosureKind::Slab;
			p.kindRecord = {};
			p.diffuseAlbedo = Mean(a.diffuseAlbedo, b.diffuseAlbedo, wa, wb, s);
			p.f0 = Mean(a.f0, b.f0, wa, wb, s);
			p.f90 = Mean(a.f90, b.f90, wa, wb, s);
			p.diffuseRoughness = Mean(a.diffuseRoughness, b.diffuseRoughness, wa, wb, s);
			p.emission = Mean(a.emission, b.emission, wa, wb, s);
			const auto r4 = [](double r) { return r * r * r * r; };
			p.roughness = std::sqrt(std::sqrt(Mean(r4(a.roughness), r4(b.roughness), wa, wb, s)));
			MatchAverages(t, p, { Mean(la.diffuse, lb.diffuse, wa, wb, s), Mean(la.specular, lb.specular, wa, wb, s) });
			return p;
		}

		SlabParameters MergeFuzzParameters(const SlabTables& t, const SlabParameters& a, const SlabParameters& b, double wa, double wb) {
			const double s = wa + wb;
			SlabParameters p = a;
			p.diffuseAlbedo = Mean(Clamp01(a.diffuseAlbedo), Clamp01(b.diffuseAlbedo), wa, wb, s);
			// The roughness whose normal-incidence albedo A(1) is the area mean of the inputs' (the cover's tau(1) = 1 - A(1), so
			// U is kept), found in the inputs' roughness interval (A is continuous there; SlabFitTests checks it is monotone).
			const double ra = std::clamp(a.roughness, 0.0, 1.0), rb = std::clamp(b.roughness, 0.0, 1.0);
			const auto reflectance = [&](double r) { return LookupFuzz(t, r, 1.0).albedo; };
			const double goal = Mean(reflectance(ra), reflectance(rb), wa, wb, s);
			double lo = (std::min)(ra, rb), hi = (std::max)(ra, rb);
			const bool rising = reflectance(hi) >= reflectance(lo);
			for (int it = 0; it < 60 && hi - lo > 1.0e-15; ++it) {
				const double mid = 0.5 * (lo + hi);
				((reflectance(mid) < goal) == rising ? lo : hi) = mid;
			}
			p.roughness = 0.5 * (lo + hi);
			const Vec3 target = Mean(AverageLobes(t, a).specular, AverageLobes(t, b).specular, wa, wb, s);
			// The colour that gives the inputs' mean average albedo at that roughness (the average is linear in the colour).
			const double average = LookupFuzzAverage(t, p.roughness);
			for (int i = 0; i < 3; ++i) {
				p.diffuseAlbedo[i] = average > 1.0e-12 ? std::clamp(target[i] / average, 0.0, 1.0) : p.diffuseAlbedo[i];
			}
			return p;
		}

		uint32_t KindPayloadWords(ClosureKind kind) { return RecordClosureWords(kind); }

		// The surface form read as a binary tree whose nodes keep their ids while the fit rewrites it: closures 0..C-1, splits
		// C.., then the Mix splits a Sink adds. tables == nullptr is the shape mode the planner runs: structure only.
		struct FitTree {
			struct Node {
				int8_t kind = -1; // -1 a closure, else SplitKind
				int parent = -1;
				uint8_t side = 0;
				std::array<int, 2> child{ -1, -1 };
				double weight = 0.0;
				bool alive = true;
				NormalFormClosure closure; // closures only; its path is rebuilt by ToForm
			};
			std::vector<Node> nodes;
			int root = -1;
			const SlabTables* tables = nullptr;
			FoldRoughness foldRoughness = FoldRoughness::EnergyWeighted;

			static FitTree From(const NormalForm& form, const SlabTables* tables) {
				FitTree t;
				t.tables = tables;
				const size_t c = form.closures.size();
				t.nodes.resize(c + form.splits.size());
				for (size_t s = 0; s < form.splits.size(); ++s) {
					t.nodes[c + s].kind = static_cast<int8_t>(form.splits[s].kind);
					t.nodes[c + s].weight = form.splits[s].weight;
				}
				for (size_t i = 0; i < c; ++i) {
					const NormalFormClosure& closure = form.closures[i];
					t.nodes[i].closure = closure;
					t.nodes[i].closure.path.clear();
					t.nodes[i].weight = closure.weight;
					for (size_t k = 0; k < closure.path.size(); ++k) {
						const int node = static_cast<int>(c + closure.path[k].split);
						const int next = k + 1 < closure.path.size() ? static_cast<int>(c + closure.path[k + 1].split) : static_cast<int>(i);
						t.nodes[node].child[closure.path[k].side] = next;
						t.nodes[next].parent = node;
						t.nodes[next].side = closure.path[k].side;
					}
				}
				if (c > 0) {
					t.root = form.closures[0].path.empty() ? 0 : static_cast<int>(c + form.closures[0].path[0].split);
				}
				return t;
			}

			NormalForm ToForm(double occlusion) const {
				NormalForm form;
				form.occlusion = occlusion;
				std::vector<int> splitId(nodes.size(), -1);
				for (size_t i = 0; i < nodes.size(); ++i) {
					if (!nodes[i].alive || nodes[i].kind >= 0) {
						continue;
					}
					std::vector<int> chain;
					for (int n = static_cast<int>(i); nodes[n].parent >= 0; n = nodes[n].parent) {
						chain.push_back(n);
					}
					NormalFormClosure c = nodes[i].closure;
					c.weight = nodes[i].weight;
					c.path.clear();
					for (size_t k = chain.size(); k-- > 0;) {
						const int split = nodes[chain[k]].parent;
						if (splitId[split] < 0) {
							splitId[split] = static_cast<int>(form.splits.size());
							form.splits.push_back({ static_cast<SplitKind>(nodes[split].kind), nodes[split].weight });
						}
						c.path.push_back({ static_cast<uint32_t>(splitId[split]), nodes[chain[k]].side });
					}
					form.closures.push_back(std::move(c));
				}
				return form;
			}

			bool IsLeaf(int n) const { return nodes[n].kind < 0; }
			bool IsMix(int n) const { return n >= 0 && nodes[n].kind == static_cast<int8_t>(SplitKind::Mix); }
			bool IsLayer(int n) const { return n >= 0 && nodes[n].kind == static_cast<int8_t>(SplitKind::Layer); }

			int Depth(int n) const {
				int d = 0;
				for (; nodes[n].parent >= 0; n = nodes[n].parent) {
					++d;
				}
				return d;
			}

			// The highest node reached from n through Mix parents: the cluster n belongs to.
			int ClusterTop(int n) const {
				while (IsMix(nodes[n].parent)) {
					n = nodes[n].parent;
				}
				return n;
			}

			// The members of the cluster at r: leaves and Layer units reached through Mix nodes.
			void Members(int r, std::vector<int>& leaves, std::vector<int>& layers) const {
				if (IsMix(r)) {
					Members(nodes[r].child[0], leaves, layers);
					Members(nodes[r].child[1], leaves, layers);
				} else if (IsLeaf(r)) {
					leaves.push_back(r);
				} else {
					layers.push_back(r);
				}
			}

			// Whether closure n lies in some Layer's top.
			bool IsCover(int n) const {
				for (; nodes[n].parent >= 0; n = nodes[n].parent) {
					if (IsLayer(nodes[n].parent) && nodes[n].side == 0) {
						return true;
					}
				}
				return false;
			}

			void AddToAncestors(int n, int top, double amount) {
				for (int a = nodes[n].parent; a >= 0; a = nodes[a].parent) {
					nodes[a].weight = (std::max)(nodes[a].weight + amount, 0.0);
					if (a == top) {
						break;
					}
				}
			}

			// m takes n's place under n's parent.
			void Replace(int n, int m) {
				const int p = nodes[n].parent;
				nodes[m].parent = p;
				nodes[m].side = nodes[n].side;
				if (p < 0) {
					root = m;
				} else {
					nodes[p].child[nodes[n].side] = m;
				}
			}

			// Removes leaf n, its parent split taken over by n's sibling.
			void Splice(int n) {
				const int p = nodes[n].parent;
				const int sibling = nodes[p].child[1 - nodes[n].side];
				Replace(p, sibling);
				nodes[p].alive = false;
				nodes[n].alive = false;
			}

			// A basis id no alive closure uses: a merged normal is a new direction.
			uint32_t FreshBasis() const {
				uint32_t next = 0;
				for (const Node& n : nodes) {
					if (n.alive && n.kind < 0) {
						next = (std::max)(next, n.closure.basis + 1);
					}
				}
				return next;
			}

			void Merge(int i, int j) {
				const int top = ClusterTop(i);
				const double wj = nodes[j].weight;
				// The shape annotations: one normal stays one; two become their (new) average. An extension is kept if either has it
				// (MergeExtensions: the first's, then the second's, up to two).
				const uint32_t basis = nodes[i].closure.basis == nodes[j].closure.basis ? nodes[i].closure.basis : FreshBasis();
				const ExtensionKindList extensions = UnionExtensionKinds(nodes[i].closure.extensions, nodes[j].closure.extensions);
				const bool slab = nodes[i].closure.parameters.kind != nodes[j].closure.parameters.kind;
				if (tables != nullptr) {
					NormalFormClosure a = nodes[i].closure;
					NormalFormClosure b = nodes[j].closure;
					a.weight = nodes[i].weight;
					b.weight = wj;
					nodes[i].closure = MergeClosures(*tables, a, b);
				} else if (slab) {
					nodes[i].closure.parameters.kind = ClosureKind::Slab; // different kinds merge as Slab
				}
				nodes[i].closure.basis = basis;
				nodes[i].closure.extensions = extensions;
				AddToAncestors(j, top, -wj);
				AddToAncestors(i, top, wj);
				nodes[i].weight += wj;
				Splice(j);
			}

			// Layer(t, Layer(T, B)) -> Layer(Layer(t, T), B): the node ids keep their roles (L the inner, L2 the outer).
			void Rotate(int l) {
				const int l2 = nodes[l].child[1];
				const int inner = nodes[l2].child[0];
				const double w = nodes[l].weight;
				Replace(l, l2);
				nodes[l2].child[0] = l;
				nodes[l].parent = l2;
				nodes[l].side = 0;
				nodes[l].child[1] = inner;
				nodes[inner].parent = l;
				nodes[inner].side = 1;
				nodes[l2].weight = w;
				nodes[l].weight = w;
			}

			void Fold(int l) {
				if (IsLayer(nodes[l].child[1])) {
					Rotate(l);
				}
				const int t = nodes[l].child[0];
				const int x = nodes[l].child[1];
				std::vector<int> leaves, layers;
				Members(x, leaves, layers);
				const double w = nodes[l].weight;
				double presence = 0.0;
				for (int k : leaves) {
					presence += w > 0.0 ? nodes[k].weight / w : 0.0;
				}
				presence = (std::min)(presence, 1.0);
				const double share = 1.0 / static_cast<double>(leaves.size());
				for (int k : leaves) {
					nodes[k].closure.extensions = UnionExtensionKinds(nodes[k].closure.extensions, nodes[t].closure.extensions);
					const uint32_t basis = nodes[k].closure.basis;
					const ExtensionKindList extensions = nodes[k].closure.extensions;
					double added = nodes[t].weight * (1.0 - presence) * share;
					if (tables != nullptr) {
						NormalFormClosure top = nodes[t].closure;
						top.weight = nodes[t].weight;
						NormalFormClosure base = nodes[k].closure;
						base.weight = nodes[k].weight;
						nodes[k].closure = FoldCover(*tables, top, base, w, presence, share, foldRoughness);
						nodes[k].closure.basis = basis;
						nodes[k].closure.extensions = extensions;
						added = nodes[k].closure.weight - nodes[k].weight;
					} else if (nodes[t].closure.parameters.kind != nodes[k].closure.parameters.kind) {
						nodes[k].closure.parameters.kind = ClosureKind::Slab; // a fold merges through ToSlab
					}
					if (k != x) {
						AddToAncestors(k, x, added);
					}
					nodes[k].weight += added;
				}
				Replace(l, x);
				nodes[l].alive = false;
				nodes[t].alive = false;
			}

			void Sink(int s, int l) {
				const int top = ClusterTop(s);
				const double ws = nodes[s].weight;
				AddToAncestors(s, top, -ws);
				AddToAncestors(l, top, ws);
				Splice(s);
				nodes[s].alive = true; // Splice retired it; it moves
				Node m;
				m.kind = static_cast<int8_t>(SplitKind::Mix);
				const int id = static_cast<int>(nodes.size());
				const int bottom = nodes[l].child[1];
				m.parent = l;
				m.side = 1;
				m.child = { bottom, s };
				m.weight = nodes[bottom].weight + ws;
				nodes.push_back(m);
				nodes[bottom].parent = id;
				nodes[bottom].side = 0;
				nodes[s].parent = id;
				nodes[s].side = 1;
				nodes[l].child[1] = id;
				nodes[l].weight += ws;
			}

			void Apply(const FitOp& op) {
				switch (op.kind) {
				case FitOpKind::Merge: Merge(static_cast<int>(op.first), static_cast<int>(op.second)); break;
				case FitOpKind::Fold: Fold(static_cast<int>(op.first)); break;
				case FitOpKind::Sink: Sink(static_cast<int>(op.first), static_cast<int>(op.second)); break;
				case FitOpKind::DropExtension: nodes[op.first].closure.extensions.RemoveAt(op.second); break;
				case FitOpKind::ToSlab: {
					Node& n = nodes[op.first];
					if (tables != nullptr) {
						NormalFormClosure c = n.closure;
						c.weight = n.weight;
						const uint32_t basis = c.basis;
						const ExtensionKindList extensions = c.extensions;
						n.closure = slab::ToSlab(*tables, c);
						n.closure.basis = basis;
						n.closure.extensions = extensions;
					} else {
						n.closure.parameters.kind = ClosureKind::Slab;
					}
					break;
				}
				}
			}

			FitCounts Counts() const {
				FitCounts c;
				uint32_t payload = 0, units = 0;
				bool slab = true, table = false;
				std::set<uint32_t> bases;
				for (size_t n = 0; n < nodes.size(); ++n) {
					if (!nodes[n].alive || !IsLeaf(static_cast<int>(n))) {
						continue;
					}
					const NormalFormClosure& closure = nodes[n].closure;
					++c.closures;
					c.covers += IsCover(static_cast<int>(n)) ? 1u : 0u;
					payload += 4u * KindPayloadWords(closure.parameters.kind);
					c.extensions += closure.extensions.Size();
					table = table || closure.extensions.Size() > 1;
					for (ExtensionKind kind : closure.extensions) {
						units += RecordExtensionWords(kind) / 4u;
						table = table || kind != ExtensionKind::Glint;
					}
					slab = slab && closure.parameters.kind == ClosureKind::Slab;
					bases.insert(closure.basis);
				}
				const bool simple = c.closures == 1 && slab && c.extensions == 0;
				c.recordBytes = c.closures == 0 || simple ? 0u
					: 4u * c.closures + payload + 4u * kRecordBasisWords * static_cast<uint32_t>(bases.size() - 1) + 16u * units
						+ (table ? 4u * kRecordExtensionTableWords : 0u);
				return c;
			}

			// A Layer whose top is one closure and whose bottom is a cluster of closures, or a Layer whose top is such a
			// cluster (after the rotation).
			bool Foldable(int l) const {
				if (!IsLayer(l) || !IsLeaf(nodes[l].child[0])) {
					return false;
				}
				int x = nodes[l].child[1];
				if (IsLayer(x)) {
					x = nodes[x].child[0];
				}
				std::vector<int> leaves, layers;
				Members(x, leaves, layers);
				return layers.empty() && !leaves.empty();
			}
			// The closures a fold of l changes.
			std::vector<int> FoldBases(int l) const {
				int x = nodes[l].child[1];
				if (IsLayer(x)) {
					x = nodes[x].child[0];
				}
				std::vector<int> leaves, layers;
				Members(x, leaves, layers);
				return leaves;
			}
		};

		int Distance(const FitTree& t, int a, int b) {
			std::vector<int> pa;
			for (int n = a; n >= 0; n = t.nodes[n].parent) {
				pa.push_back(n);
			}
			int d = 0;
			for (int n = b; n >= 0; n = t.nodes[n].parent, ++d) {
				const auto it = std::find(pa.begin(), pa.end(), n);
				if (it != pa.end()) {
					return d + static_cast<int>(it - pa.begin());
				}
			}
			return d + static_cast<int>(pa.size());
		}

		struct Candidate {
			FitOp op;
			int reduces = 0; // over-budget dimensions it reduces
			int depth = 0;
			int distance = 0;
			auto Key() const { return std::make_tuple(-reduces, op.cost, -depth, distance, op.first, op.second); }
		};

		uint32_t MergeCost(const SlabParameters& a, const SlabParameters& b) {
			if (a.kind != b.kind) {
				return 3;
			}
			return a.hasMedium == b.hasMedium ? 0u : 1u;
		}

		// Whether a closure carries an Interior extension (OP10.4).
		bool HasInterior(const ExtensionKindList& list) {
			for (ExtensionKind kind : list) {
				if (KindOf(kind).Interface() == ExtensionInterface::Interior) return true;
			}
			return false;
		}

		// The merge's cost with the interiors' rule (OP10.4): a merge that touches an interior (one side's interior spread over the
		// other's area, or two interiors joined by MergeExtensions: the first's medium, the strengths area-weighted) costs 3 more,
		// so every merge that keeps interiors apart is tried first. An interior is never merged away: it survives a merge
		// (UnionExtensionKinds keeps it, Push makes room).
		uint32_t MergeCost(const NormalFormClosure& a, const NormalFormClosure& b) {
			const uint32_t cost = MergeCost(a.parameters, b.parameters);
			return HasInterior(a.extensions) || HasInterior(b.extensions) ? cost + 3u : cost;
		}

		// The generic heuristic (Materials_Fit.md §4): the operation that reduces the most over-budget dimensions, then the
		// cheapest class, then the deepest, then the nearest pair, then the lowest ids. Only operations that reduce a dimension
		// that is over budget.
		std::vector<Candidate> GenericCandidates(const FitTree& t, const FitBudget& budget) {
			const FitCounts c = t.Counts();
			const int closuresOver = c.closures > budget.closures ? 1 : 0;
			// More extensions than storage holds counts as over the byte cap: the same last resorts reduce both.
			const int bytesOver = c.recordBytes > budget.recordBytes || c.extensions > kRecordMaxExtensions ? 1 : 0;
			const int coversOver = c.covers > budget.covers ? 1 : 0;
			const bool coversOnly = coversOver && !closuresOver && !bytesOver;
			std::vector<Candidate> out;
			for (size_t n = 0; n < t.nodes.size(); ++n) {
				const int r = static_cast<int>(n);
				if (!t.nodes[r].alive || t.IsLeaf(r)) {
					continue;
				}
				if (t.IsMix(r) && !t.IsMix(t.nodes[r].parent)) {
					std::vector<int> leaves, layers;
					t.Members(r, leaves, layers);
					for (size_t i = 0; i < leaves.size(); ++i) {
						for (size_t j = i + 1; j < leaves.size(); ++j) {
							const int a = (std::min)(leaves[i], leaves[j]);
							const int b = (std::max)(leaves[i], leaves[j]);
							if (coversOnly && !t.IsCover(a)) {
								continue;
							}
							Candidate k;
							k.op = { FitOpKind::Merge, static_cast<uint32_t>(a), static_cast<uint32_t>(b),
								MergeCost(t.nodes[a].closure, t.nodes[b].closure) };
							k.reduces = closuresOver + bytesOver + (coversOver && t.IsCover(a) ? 1 : 0);
							k.depth = t.Depth(r);
							k.distance = Distance(t, a, b);
							out.push_back(k);
						}
					}
				}
				if (t.Foldable(r)) {
					Candidate k;
					k.op = { FitOpKind::Fold, static_cast<uint32_t>(r), 0, 2 };
					k.reduces = closuresOver + bytesOver + coversOver;
					k.depth = t.Depth(r);
					out.push_back(k);
				}
			}
			// The byte cap's last resorts (Materials_Storage_Layout.md §7): only once no merge or fold is left to reduce the bytes.
			if (bytesOver && std::none_of(out.begin(), out.end(), [](const Candidate& k) { return k.reduces > 0; })) {
				for (size_t n = 0; n < t.nodes.size(); ++n) {
					if (!t.nodes[n].alive || !t.IsLeaf(static_cast<int>(n))) {
						continue;
					}
					const NormalFormClosure& closure = t.nodes[n].closure;
					Candidate k;
					k.reduces = 1;
					// The closure's last extension that is not an interior: an interior is never dropped (OP10.4).
					uint32_t last = closure.extensions.Size();
					for (uint32_t e = closure.extensions.Size(); e-- > 0;) {
						if (KindOf(closure.extensions[e]).Interface() != ExtensionInterface::Interior) {
							last = e;
							break;
						}
					}
					if (last < closure.extensions.Size()) {
						k.op = { FitOpKind::DropExtension, static_cast<uint32_t>(n), last, 4 };
						out.push_back(k);
					} else if (IsRegisteredKindId(static_cast<uint32_t>(closure.parameters.kind))) {
						k.op = { FitOpKind::ToSlab, static_cast<uint32_t>(n), 0, 5 };
						out.push_back(k);
					}
				}
			}
			std::sort(out.begin(), out.end(), [](const Candidate& a, const Candidate& b) { return a.Key() < b.Key(); });
			return out;
		}

		// Appends an operation to a plan and applies it to the shape. Before a Merge whose two extension lists would union past
		// kMaxExtensionsPerClosure, the second closure's kinds that would not fit are dropped first (highest index first), so
		// the merge never chooses among extensions by weight.
		void Push(FitTree& t, FitPlan& plan, const FitOp& op) {
			if (op.kind == FitOpKind::Merge) {
				// An interior of the second that would not fit takes the place of the first's last extension that is not one
				// (OP10.4: an interior is never merged away).
				if (HasInterior(t.nodes[op.second].closure.extensions) && !HasInterior(t.nodes[op.first].closure.extensions)
					&& t.nodes[op.first].closure.extensions.Size() >= kMaxExtensionsPerClosure) {
					const ExtensionKindList& first = t.nodes[op.first].closure.extensions;
					for (uint32_t e = first.Size(); e-- > 0;) {
						if (KindOf(first[e]).Interface() != ExtensionInterface::Interior) {
							const FitOp drop{ FitOpKind::DropExtension, op.first, e, 4 };
							plan.ops.push_back(drop);
							t.Apply(drop);
							break;
						}
					}
				}
				// The union takes the second's kinds in order: its extensions before an interior that would not fit go first.
				while (HasInterior(t.nodes[op.second].closure.extensions)
					&& !HasInterior(UnionExtensionKinds(t.nodes[op.first].closure.extensions, t.nodes[op.second].closure.extensions))) {
					const ExtensionKindList& second = t.nodes[op.second].closure.extensions;
					uint32_t e = second.Size();
					for (uint32_t k = 0; k < second.Size(); ++k) {
						if (KindOf(second[k]).Interface() != ExtensionInterface::Interior) {
							e = k;
							break;
						}
					}
					if (e == second.Size()) break;
					const FitOp drop{ FitOpKind::DropExtension, op.second, e, 4 };
					plan.ops.push_back(drop);
					t.Apply(drop);
				}
				const ExtensionKindList& a = t.nodes[op.first].closure.extensions;
				const ExtensionKindList& b = t.nodes[op.second].closure.extensions;
				const ExtensionKindList kept = UnionExtensionKinds(a, b);
				for (uint32_t k = b.Size(); k-- > 0;) {
					if (!kept.Has(b[k])) {
						const FitOp drop{ FitOpKind::DropExtension, op.second, k, 4 };
						plan.ops.push_back(drop);
						t.Apply(drop);
					}
				}
			}
			plan.ops.push_back(op);
			t.Apply(op);
		}

		void FinishGeneric(FitTree& t, const FitBudget& budget, FitPlan& plan) {
			for (int guard = 0; guard < 256 && !t.Counts().Within(budget); ++guard) {
				const std::vector<Candidate> c = GenericCandidates(t, budget);
				if (c.empty()) {
					break;
				}
				Push(t, plan, c.front().op);
			}
		}

		NormalForm CopyScaled(const NormalForm& source, double scale, const NormalFormStep* prefix, uint32_t splitOffset, double crossing) {
			NormalForm out;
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
					copy.path.push_back({ step.split + splitOffset, step.side });
				}
				if (copy.crossing < 0.0 && crossing >= 0.0) {
					copy.crossing = crossing;
				}
				out.closures.push_back(std::move(copy));
			}
			return out;
		}

		void AppendForm(NormalForm& out, const NormalForm& part) {
			out.splits.insert(out.splits.end(), part.splits.begin(), part.splits.end());
			out.closures.insert(out.closures.end(), part.closures.begin(), part.closures.end());
		}

		// --- Structural flattening -----------------------------------------------------------------------------------------

		void EmitStructure(const SlabGraph& g, const std::vector<SlabParameters>& slabs, const TexelSampler& sampler, NodeId id, double w,
			double crossing, std::vector<NormalFormStep>& path, NormalForm& out, std::vector<NodeId>* closureNodes) {
			const SurfaceNode& n = g.nodes[id];
			const auto weightOf = [&](ValueId v) { return v == kInvalidId ? 1.0 : std::clamp(EvaluateValue(g, v, sampler)[0], 0.0, 1.0); };
			switch (n.kind) {
			case NodeKind::Slab: {
				NormalFormClosure c;
				c.parameters = slabs[n.slab];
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
				if (closureNodes != nullptr) {
					closureNodes->push_back(id);
				}
				break;
			}
			case NodeKind::Weight:
				EmitStructure(g, slabs, sampler, n.a, w * weightOf(n.weight), crossing, path, out, closureNodes);
				break;
			case NodeKind::Mix:
			case NodeKind::Layer: {
				const bool mix = n.kind == NodeKind::Mix;
				out.splits.push_back({ mix ? SplitKind::Mix : SplitKind::Layer, w });
				const uint32_t s = static_cast<uint32_t>(out.splits.size() - 1);
				const double m = mix ? weightOf(n.weight) : 0.0;
				const double thickness = n.thickness == kInvalidId ? 0.0 : (std::max)(EvaluateValue(g, n.thickness, sampler)[0], 0.0);
				path.push_back({ s, 0 });
				EmitStructure(g, slabs, sampler, n.a, mix ? w * (1.0 - m) : w, mix ? crossing : thickness, path, out, closureNodes);
				path.back().side = 1;
				EmitStructure(g, slabs, sampler, n.b, mix ? w * m : w, crossing, path, out, closureNodes);
				path.pop_back();
				break;
			}
			}
		}

	} // namespace

	Vec3 LeafTransmittanceOf(const SlabTables& tables, const NormalFormClosure& c) {
		// The closure's cover role (ClosureKindModel::MakeCover): a Dielectric cover's media, any other kind's tau(1).
		const SurfaceCover cover = MakeClosureCover(c.parameters, c.crossing);
		if (cover.kind == CoverKind::Dielectric) {
			return DielectricCoverParametersOf(cover).transmittance;
		}
		return KindOf(cover).Transmission(tables, cover, 1.0);
	}

	NormalFormClosure ToSlab(const SlabTables& tables, const NormalFormClosure& c) {
		if (c.parameters.kind == ClosureKind::Slab) {
			return c;
		}
		const SurfaceClosure k = KindClosure(c.parameters);
		const ClosureKindModel& model = KindOf(k);
		const double roughness = std::clamp(model.Shape(tables, k).roughness, tables.minRoughness, 1.0);
		const SurfaceResponse normal = model.Albedo(tables, k, 1.0);
		const Vec3 average = model.AverageAlbedo(tables, k).specular;
		const SpecularTerms m1 = DirectionalTermsOf(tables, roughness, 1.0);
		const SpecularTerms m = AverageTermsOf(tables, roughness);

		NormalFormClosure out = c;
		SlabParameters& p = out.parameters;
		p = SlabParameters{};
		p.kind = ClosureKind::Slab;
		p.roughness = roughness;
		p.diffuseRoughness = 0.0;
		p.emission = c.parameters.emission;
		for (int i = 0; i < 3; ++i) {
			const double s1 = std::clamp(normal.specular[i], 0.0, 1.0);
			const double savg = std::clamp(average[i], 0.0, 1.0);
			double f0 = s1, f90 = s1;
			for (int it = 0; it < 24; ++it) {
				// f0 a1 + f90 b1 + (1 - Ess(1)) F_ms = s1
				f0 = std::clamp(SolveF0(m1, f90, s1, 0.0), 0.0, 1.0);
				// f0 A + f90 B + (1 - E_avg) F_ms = savg. Where F0 is clamped at 0, F90 alone still compensates at mu 1 (F_ms rises
				// with F_avg), so F90 is capped by the normal incidence's own: a lobe bright only at grazing (a sheen) keeps its
				// normal albedo and gives up some average instead. (Only there: elsewhere the next F0 meets mu 1, and the cap's
				// (s1 - a1 F0) / b1 would amplify float error by 1 / b1 on a smooth lobe.)
				const double cap = f0 <= 0.0 ? SolveF90(m1, 0.0, s1, 1.0) : 1.0;
				f90 = std::clamp((std::min)(SolveF90(m, f0, savg, f0), cap), 0.0, 1.0);
			}
			p.f0[i] = f0;
			p.f90[i] = f90;
		}
		const Vec3 spec1 = SpecularAlbedo(Clamp01(p.f0), Clamp01(p.f90), LookupGgx(tables, roughness, 1.0), LookupGgxAverage(tables, roughness));
		const double fon1 = LookupFon(tables, 0.0, 1.0);
		for (int i = 0; i < 3; ++i) {
			p.diffuseAlbedo[i] = std::clamp(normal.diffuse[i] / (std::max)(fon1 * (1.0 - spec1[i]), 1.0e-6), 0.0, 1.0);
		}
		// Never more diffuse on average than the kind: a kind whose diffuse rises away from the normal is matched at normal
		// incidence, one whose diffuse falls is matched on average (EXTERNAL_TWO_TONE gained 0.067 of average albedo).
		{
			SlabParameters q = p;
			MatchDiffuse(q, SpecularAverage(tables, p), model.AverageAlbedo(tables, k).diffuse);
			for (int i = 0; i < 3; ++i) {
				p.diffuseAlbedo[i] = (std::min)(p.diffuseAlbedo[i], q.diffuseAlbedo[i]);
			}
		}
		if (c.parameters.kind == ClosureKind::Fuzz) {
			SetTransmittance(out, true, Splat(1.0));
		} else if (c.parameters.hasMedium) {
			SetTransmittance(out, true, LeafTransmittanceOf(tables, c));
		}
		return out;
	}

	NormalFormClosure MergeClosures(const SlabTables& tables, const NormalFormClosure& a, const NormalFormClosure& b) {
		const double wa = (std::max)(a.weight, 0.0);
		const double wb = (std::max)(b.weight, 0.0);
		if (wb <= 0.0) {
			NormalFormClosure out = a;
			out.weight = wa;
			return out;
		}
		if (wa <= 0.0) {
			NormalFormClosure out = b;
			out.weight = wb;
			out.path = a.path;
			return out;
		}
		const double s = wa + wb;
		NormalFormClosure out = a;
		out.weight = s;
		out.crossing = (std::max)(a.crossing, b.crossing);
		const ClosureKind ka = a.parameters.kind;
		const ClosureKind kb = b.parameters.kind;
		if (ka == ClosureKind::Fuzz && kb == ClosureKind::Fuzz) {
			out.parameters = MergeFuzzParameters(tables, a.parameters, b.parameters, wa, wb);
			return out;
		}
		const NormalFormClosure sa = ToSlab(tables, a);
		const NormalFormClosure sb = ToSlab(tables, b);
		out.parameters = MergeSlabParameters(tables, sa.parameters, sb.parameters, wa, wb, AverageLobes(tables, a.parameters), AverageLobes(tables, b.parameters));
		// The leaf transmittance of the originals, area-weighted, so U is kept.
		const Vec3 transmittance = Mean(LeafTransmittanceOf(tables, a), LeafTransmittanceOf(tables, b), wa, wb, s);
		SetTransmittance(out, sa.parameters.hasMedium || sb.parameters.hasMedium, transmittance);
		return out;
	}

	NormalFormClosure FoldCover(const SlabTables& tables, const NormalFormClosure& top, const NormalFormClosure& base, double layerWeight,
		double basePresence, double baseShare, FoldRoughness roughness) {
		if (top.weight <= 0.0 || layerWeight <= 0.0) {
			return base;
		}
		const double ft = std::clamp(top.weight / layerWeight, 0.0, 1.0);
		const double coatMass = ft * base.weight;
		const double baseMass = (1.0 - ft) * base.weight;
		const double topMass = top.weight * (1.0 - std::clamp(basePresence, 0.0, 1.0)) * baseShare;

		const Vec3 tTop = LeafTransmittanceOf(tables, top);
		const Vec3 tBase = LeafTransmittanceOf(tables, base);
		const NormalFormClosure st = ToSlab(tables, top);
		const NormalFormClosure sb = ToSlab(tables, base);

		// t over b: the layer fit.
		CoverSummary summary = SummaryOfCover(MakeClosureCover(top.parameters, top.crossing));
		summary.weight = top.weight;
		const CoverModel cover(summary);
		const Vec3 tau = cover.Transmission(1.0);
		const Vec3 twice = tau * tau;
		const LobeValues below = AverageLobes(tables, base.parameters);
		const CoverScale g = cover.Interreflection(below.diffuse, below.specular);

		NormalFormClosure coat = base;
		coat.path = base.path;
		SlabParameters& p = coat.parameters;
		const SlabParameters& pt = st.parameters;
		const SlabParameters& pb = sb.parameters;
		p = pb;
		p.diffuseAlbedo = Clamp01(pt.diffuseAlbedo + pb.diffuseAlbedo * twice * g.diffuse);
		p.f0 = Clamp01(pt.f0 + pb.f0 * twice * g.specular);
		p.f90 = Clamp01(pt.f90 + pb.f90 * twice * g.specular);
		p.emission = pt.emission + pb.emission * tau;
		if (MaxComponent(tau) <= 0.0) {
			p = pt; // an opaque top hides the base
		} else if (roughness == FoldRoughness::Top) {
			p.roughness = pt.roughness;
		} else {
			const double et = detail::Luminance(SpecularAlbedo(Clamp01(pt.f0), Clamp01(pt.f90), LookupGgx(tables, pt.roughness, 1.0), LookupGgxAverage(tables, pt.roughness)));
			const double eb = detail::Luminance(SpecularAlbedo(Clamp01(pb.f0), Clamp01(pb.f90), LookupGgx(tables, pb.roughness, 1.0), LookupGgxAverage(tables, pb.roughness))
				* twice * g.specular);
			const auto r4 = [](double r) { return r * r * r * r; };
			const double sum = et + eb;
			p.roughness = sum > 1.0e-12 ? std::sqrt(std::sqrt((et * r4(pt.roughness) + eb * r4(pb.roughness)) / sum)) : pt.roughness;
		}
		if (MaxComponent(tau) > 0.0) {
			// The layered averages, by quadrature over the view (weight 2 mu dmu): the top's own; the base's specular lobe through
			// tau(mu)^2 (it reflects near the mirror direction, so light crosses at the view's angle both ways); the base's diffuse
			// lobe through tau(mu) on the way out and the cosine-weighted mean of tau on the way in. Each with the cover's g.
			constexpr int kSteps = 32;
			Vec3 meanTau, specular, diffuse;
			for (int k = 0; k < kSteps; ++k) {
				const double mu = (k + 0.5) / kSteps;
				const double weight = 2.0 * mu / kSteps;
				const Vec3 tm = cover.Transmission(mu);
				const LobeValues b = DirectionalLobes(tables, base.parameters, mu);
				meanTau += tm * weight;
				specular += tm * tm * b.specular * weight;
				diffuse += tm * b.diffuse * weight;
			}
			const LobeValues topAverage = AverageLobes(tables, pt);
			MatchAverages(tables, p, { diffuse * meanTau * g.diffuse, topAverage.specular + specular * g.specular });
		}
		const bool both = Transmits(top.parameters) && Transmits(base.parameters);
		coat.crossing = base.crossing;
		SetTransmittance(coat, both, tTop * tBase);
		coat.weight = coatMass;

		NormalFormClosure baseAlone = sb;
		baseAlone.crossing = base.crossing;
		SetTransmittance(baseAlone, Transmits(base.parameters), tBase);
		baseAlone.weight = baseMass;

		NormalFormClosure topAlone = st;
		topAlone.crossing = base.crossing;
		SetTransmittance(topAlone, Transmits(top.parameters), tTop);
		topAlone.weight = topMass;

		NormalFormClosure out = MergeClosures(tables, MergeClosures(tables, coat, baseAlone), topAlone);
		out.path = base.path;
		return out;
	}

	MergedNormal MergeNormals(Vec3 na, Vec3 nb, double wa, double wb, double alpha2) {
		if (wb <= 0.0) {
			return { na, alpha2 };
		}
		if (wa <= 0.0) {
			return { nb, alpha2 };
		}
		const Vec3 sum = na * wa + nb * wb;
		const double length = Length(sum) / (wa + wb);
		if (length <= 1.0e-9) {
			return { na, 1.0 };
		}
		return { sum * (1.0 / (length * (wa + wb))), (std::min)(alpha2 + 2.0 * (1.0 - length) / length, 1.0) };
	}

	std::vector<RecordExtension> MergeExtensions(const std::vector<RecordExtension>& a, const std::vector<RecordExtension>& b, double wa, double wb) {
		if (wb <= 0.0) {
			return a;
		}
		if (wa <= 0.0) {
			return b;
		}
		const double s = wa + wb;
		std::vector<RecordExtension> out;
		for (const RecordExtension& e : a) {
			RecordExtension merged = e;
			const auto other = std::find_if(b.begin(), b.end(), [&](const RecordExtension& x) { return x.kind == e.kind; });
			merged.strength = (e.strength * wa + (other != b.end() ? other->strength * wb : 0.0)) / s;
			out.push_back(merged);
		}
		for (const RecordExtension& e : b) {
			if (std::none_of(a.begin(), a.end(), [&](const RecordExtension& x) { return x.kind == e.kind; })) {
				RecordExtension merged = e;
				merged.strength = e.strength * wb / s;
				out.push_back(merged);
			}
		}
		while (out.size() > kMaxExtensionsPerClosure) {
			// The lightest goes; among equals, the last.
			size_t lightest = out.size() - 1;
			for (size_t k = out.size(); k-- > 0;) {
				if (out[k].strength < out[lightest].strength) {
					lightest = k;
				}
			}
			out.erase(out.begin() + static_cast<std::ptrdiff_t>(lightest));
		}
		return out;
	}

	FitCounts CountFit(const NormalForm& form) { return FitTree::From(form, nullptr).Counts(); }

	uint32_t FitRecordBytes(const NormalForm& form) { return CountFit(form).recordBytes; }

	const char* FitOpKindName(FitOpKind kind) {
		switch (kind) {
		case FitOpKind::Merge: return "merge";
		case FitOpKind::Fold: return "fold";
		case FitOpKind::Sink: return "sink";
		case FitOpKind::DropExtension: return "dropextension";
		case FitOpKind::ToSlab: return "toslab";
		}
		return "?";
	}

	std::string FitPlan::Describe() const {
		std::ostringstream s;
		for (size_t i = 0; i < ops.size(); ++i) {
			const FitOp& op = ops[i];
			s << (i ? "; " : "") << FitOpKindName(op.kind) << ' ' << op.first;
			if (op.kind == FitOpKind::Merge || op.kind == FitOpKind::Sink || op.kind == FitOpKind::DropExtension) {
				s << ',' << op.second;
			}
		}
		if (ops.empty()) {
			s << "none";
		}
		return s.str();
	}

	FitPlan PlanFit(const NormalForm& shape, const FitBudget& budget) {
		FitTree t = FitTree::From(shape, nullptr);
		FitPlan plan;
		plan.before = t.Counts();
		FinishGeneric(t, budget, plan);
		plan.after = t.Counts();
		plan.withinBudget = plan.after.Within(budget);
		return plan;
	}

	std::vector<FitOp> FitCandidates(const NormalForm& shape, const std::vector<FitOp>& prefix, const FitBudget& budget, FitCounts* counts) {
		FitTree t = FitTree::From(shape, nullptr);
		for (const FitOp& op : prefix) {
			t.Apply(op);
		}
		if (counts != nullptr) {
			*counts = t.Counts();
		}
		std::vector<FitOp> out;
		for (const Candidate& c : GenericCandidates(t, budget)) {
			out.push_back(c.op);
		}
		return out;
	}

	NormalForm ComposeOverlay(const NormalForm& program, const NormalForm& source, OverlayOperator op, double weight, double thickness) {
		// A source's closures shade with the source's normals (the terrain's, a plane's), which the program's closures do not
		// share: their bases are numbered after the program's, so the composed record has room for their normals (OP7.4: the
		// kernel writes a basis per distinct normal, and a record sized for the program's bases alone overran its block).
		uint32_t programBases = 0;
		for (const NormalFormClosure& c : program.closures) programBases = (std::max)(programBases, c.basis + 1u);
		NormalForm sourceOwn = source;
		for (NormalFormClosure& c : sourceOwn.closures) c.basis += programBases;
		NormalForm out;
		if (op == OverlayOperator::MixOver) {
			const double w = std::clamp(weight, 0.0, 1.0);
			out.occlusion = program.occlusion * (1.0 - w) + source.occlusion * w;
			out.splits.push_back({ SplitKind::Mix, 1.0 });
			const NormalFormStep a{ 0, 0 };
			const NormalFormStep b{ 0, 1 };
			AppendForm(out, CopyScaled(program, 1.0 - w, &a, 1, -1.0));
			AppendForm(out, CopyScaled(sourceOwn, w, &b, 1 + static_cast<uint32_t>(program.splits.size()), -1.0));
			return out;
		}
		const double c = std::clamp(weight, 0.0, 1.0);
		out.occlusion = program.occlusion;
		out.splits.push_back({ SplitKind::Layer, 1.0 });
		const NormalFormStep t{ 0, 0 };
		const NormalFormStep b{ 0, 1 };
		AppendForm(out, CopyScaled(sourceOwn, c, &t, 1, (std::max)(thickness, 0.0)));
		AppendForm(out, CopyScaled(program, 1.0, &b, 1 + static_cast<uint32_t>(source.splits.size()), -1.0));
		return out;
	}

	FitPlan PlanOverlayFit(const NormalForm& programShape, const NormalForm& sourceShape, OverlayOperator op, const FitBudget& budget) {
		const NormalForm composed = ComposeOverlay(programShape, sourceShape, op, 0.5, 0.0);
		FitTree t = FitTree::From(composed, nullptr);
		FitPlan plan;
		plan.before = t.Counts();
		const size_t p = programShape.closures.size();
		const size_t s = sourceShape.closures.size();
		const auto isSource = [&](int n) {
			const size_t id = static_cast<size_t>(n);
			return op == OverlayOperator::MixOver ? (id >= p && id < p + s) : id < s;
		};

		if (op == OverlayOperator::MixOver) {
			for (int guard = 0; guard < 256 && !t.Counts().Within(budget); ++guard) {
				std::vector<Candidate> candidates;
				for (size_t n = 0; n < t.nodes.size(); ++n) {
					const int src = static_cast<int>(n);
					if (!t.nodes[src].alive || !t.IsLeaf(src) || !isSource(src) || !t.IsMix(t.nodes[src].parent)) {
						continue;
					}
					std::vector<int> leaves, layers;
					const int top = t.ClusterTop(src);
					t.Members(top, leaves, layers);
					for (int k : leaves) {
						if (isSource(k) || t.nodes[k].closure.parameters.kind != t.nodes[src].closure.parameters.kind) {
							continue;
						}
						Candidate c;
						c.op = { FitOpKind::Merge, static_cast<uint32_t>(k), static_cast<uint32_t>(src),
							MergeCost(t.nodes[k].closure, t.nodes[src].closure) };
						c.distance = Distance(t, k, src);
						candidates.push_back(c);
					}
					for (int l : layers) {
						Candidate c;
						c.op = { FitOpKind::Sink, static_cast<uint32_t>(src), static_cast<uint32_t>(l), 2 };
						c.distance = Distance(t, l, src);
						candidates.push_back(c);
					}
				}
				if (candidates.empty()) {
					break;
				}
				std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return a.Key() < b.Key(); });
				Push(t, plan, candidates.front().op);
			}
		} else if (!t.Counts().Within(budget) && s == 1 && t.Foldable(t.root)) {
			for (int k : t.FoldBases(t.root)) {
				if (t.nodes[k].closure.parameters.kind != ClosureKind::Slab) {
					plan.endpointExact = false; // ToSlab of the base is not the base as the coverage goes to 0
				}
			}
			const FitOp fold{ FitOpKind::Fold, static_cast<uint32_t>(t.root), 0, 2 };
			plan.ops.push_back(fold);
			t.Apply(fold);
		}
		if (!t.Counts().Within(budget)) {
			plan.endpointExact = false;
			FinishGeneric(t, budget, plan);
		}
		plan.after = t.Counts();
		plan.withinBudget = plan.after.Within(budget);
		return plan;
	}

	NormalForm ApplyFitPlan(const SlabTables& tables, const NormalForm& form, const FitPlan& plan, const FitPlanOptions& options) {
		FitTree t = FitTree::From(form, &tables);
		t.foldRoughness = options.foldRoughness;
		for (const FitOp& op : plan.ops) {
			t.Apply(op);
		}
		return t.ToForm(form.occlusion);
	}

	NormalForm FlattenStructure(const SlabGraph& graph, const TexelSampler& sampler, std::vector<NodeId>* closureNodes) {
		NormalForm form;
		if (graph.ambientOcclusion != kInvalidId) {
			form.occlusion = std::clamp(EvaluateValue(graph, graph.ambientOcclusion, sampler)[0], 0.0, 1.0);
		}
		if (graph.root >= graph.nodes.size()) {
			return form;
		}
		std::vector<SlabParameters> slabs;
		for (uint32_t i = 0; i < graph.slabs.size(); ++i) {
			slabs.push_back(ResolveSlabParameters(graph, i, sampler));
		}
		std::vector<NormalFormStep> path;
		EmitStructure(graph, slabs, sampler, graph.root, 1.0, -1.0, path, form, closureNodes);
		return form;
	}

	NormalForm PruneClosures(const NormalForm& form, const std::vector<bool>& remove) {
		FitTree t = FitTree::From(form, nullptr);
		size_t alive = form.closures.size();
		for (size_t i = 0; i < form.closures.size() && i < remove.size(); ++i) {
			if (!remove[i] || alive <= 1) {
				continue;
			}
			t.Splice(static_cast<int>(i));
			--alive;
		}
		return t.ToForm(form.occlusion);
	}

} // namespace slab
