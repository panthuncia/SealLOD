// The budget fit (docs/material/Materials_Fit.md, Materials_Overhaul_Plan.md §6.4, §7.1, §16 item 9): the leaf rules' endpoints,
// symmetry and albedo bounds; plans that depend on shape only; continuity of overlay plans under an animated weight; and the fit
// error table per kind pair and budget against the enumerated-path reference. CPU only. Prints the tables the doc quotes.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabCore/SlabCompose.h"
#include "SlabCore/SlabFit.h"
#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabNormalForm.h"
#include "SlabCore/SlabReference.h"
#include "SlabCore/SlabTables.h"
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

	const SlabTables& Tables() { return BakedSlabTables(); }

	const TexelSampler kNoTextures = [](const SlabGraph&, const ValueNode&) { return std::array<double, 4>{}; };

	struct Timer {
		const char* name;
		std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
		~Timer() {
			const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
			std::printf("  [%s: %.2f s]\n", name, s);
		}
	};

	// --- Graphs -----------------------------------------------------------------------------------------------------------

	struct Builder {
		SlabGraphBuilder b;

		NodeId Dielectric(Vec3 albedo, double roughness) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(albedo.x, albedo.y, albedo.z);
			d.roughness = b.Constant(roughness);
			return b.Slab(d, "dielectric");
		}
		NodeId Metal(Vec3 f0, double roughness) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(0.0, 0.0, 0.0);
			d.f0 = b.Constant(f0.x, f0.y, f0.z);
			d.roughness = b.Constant(roughness);
			return b.Slab(d, "metal");
		}
		NodeId Coat(double f0, double roughness, Vec3 tint) {
			SlabDesc d = b.DefaultSlabDesc();
			d.diffuseAlbedo = b.Constant(0.0, 0.0, 0.0);
			d.f0 = b.Constant(f0, f0, f0);
			d.roughness = b.Constant(roughness);
			d.mediumTransmittance = b.Constant(tint.x, tint.y, tint.z);
			d.mediumDistance = b.Constant(0.001);
			return b.Slab(d, "coat");
		}
		NodeId Fuzz(Vec3 color, double roughness) {
			SlabDesc d = b.DefaultSlabDesc();
			d.kind = ClosureKind::Fuzz;
			d.diffuseAlbedo = b.Constant(color.x, color.y, color.z);
			d.roughness = b.Constant(roughness);
			return b.Slab(d, "fuzz");
		}
		NodeId Mix(NodeId a, NodeId c, double w) { return b.Mix(a, c, b.Constant(w)); }
		NodeId W(NodeId a, double w) { return b.Weight(a, b.Constant(w)); }
		NodeId Layer(NodeId top, NodeId bottom) { return b.Layer(top, bottom, b.Constant(0.001)); }

		// The materials the fixtures use.
		NodeId DielA() { return Dielectric({ 0.8, 0.3, 0.2 }, 0.35); }
		NodeId DielB() { return Dielectric({ 0.2, 0.5, 0.8 }, 0.6); }
		NodeId Gold() { return Metal({ 1.0, 0.78, 0.34 }, 0.3); }
		NodeId Silver() { return Metal({ 0.95, 0.93, 0.88 }, 0.6); }
		NodeId CoatA() { return Coat(0.04, 0.1, { 0.9, 0.8, 0.6 }); }
		NodeId CoatB() { return Coat(0.08, 0.4, { 0.6, 0.8, 0.9 }); }
		NodeId FuzzA() { return Fuzz({ 0.9, 0.9, 0.9 }, 0.5); }
		NodeId FuzzB() { return Fuzz({ 1.0, 0.6, 0.3 }, 0.3); }
		NodeId Decal() { return Dielectric({ 0.08, 0.08, 0.1 }, 0.5); }
		NodeId Wood() { return Dielectric({ 0.5, 0.3, 0.15 }, 0.5); }
		NodeId Soil() { return Dielectric({ 0.35, 0.27, 0.2 }, 0.8); }
		NodeId Water() { return Coat(0.02, 0.06, { 0.95, 0.97, 1.0 }); }

		SlabGraph Finish(NodeId root) {
			b.SetRoot(root);
			SlabGraph g = b.Build();
			// Today's validator keeps a fuzz directly on a Layer's top; the normal form lifts that (a fuzz may be one side of a
			// Mix in a top), so that one diagnostic is allowed here, as SlabNormalFormTests does.
			std::vector<Diagnostic> diagnostics = Validate(g);
			std::erase_if(diagnostics, [](const Diagnostic& d) {
				return d.code == DiagnosticCode::UnsupportedTopology && d.message.find("fuzz") != std::string::npos;
			});
			Require(!HasErrors(diagnostics), "invalid test graph:\n" + FormatDiagnostics(g, diagnostics));
			return g;
		}
	};

	// Graph b appended to a copy of graph a, ids remapped (as SlabNormalFormTests). Returns b's root in it.
	SlabGraph Append(const SlabGraph& a, const SlabGraph& b, NodeId& bRoot) {
		SlabGraph out = a;
		const uint32_t vo = static_cast<uint32_t>(a.values.size());
		const uint32_t so = static_cast<uint32_t>(a.slabs.size());
		const uint32_t no = static_cast<uint32_t>(a.nodes.size());
		const auto value = [&](ValueId id) { return id == kInvalidId ? id : id + vo; };
		for (ValueNode v : b.values) {
			for (ValueId& arg : v.args) {
				arg = value(arg);
			}
			out.values.push_back(v);
		}
		for (SlabDesc d : b.slabs) {
			for (ValueId* input : d.MutableInputs()) {
				*input = value(*input);
			}
			out.slabs.push_back(d);
		}
		for (SurfaceNode n : b.nodes) {
			n.slab = n.slab == kInvalidId ? n.slab : n.slab + so;
			n.a = n.a == kInvalidId ? n.a : n.a + no;
			n.b = n.b == kInvalidId ? n.b : n.b + no;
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

	// The composed graph of MixOver(program, source, w) or LayerOver(program, source, c, 0.001) (Materials_Normal_Form.md N10, N11).
	SlabGraph ComposeGraph(const SlabGraph& program, const SlabGraph& source, OverlayOperator op, double w) {
		NodeId sRoot;
		SlabGraph g = Append(program, source, sRoot);
		if (op == OverlayOperator::MixOver) {
			SurfaceNode mix;
			mix.kind = NodeKind::Mix;
			mix.a = program.root;
			mix.b = sRoot;
			mix.weight = PushConstant(g, w);
			g.root = PushNode(g, mix);
			return g;
		}
		SurfaceNode weight;
		weight.kind = NodeKind::Weight;
		weight.a = sRoot;
		weight.weight = PushConstant(g, w);
		const NodeId weighted = PushNode(g, weight);
		SurfaceNode layer;
		layer.kind = NodeKind::Layer;
		layer.a = weighted;
		layer.b = program.root;
		layer.thickness = PushConstant(g, 0.001);
		g.root = PushNode(g, layer);
		return g;
	}

	// --- Measurement ------------------------------------------------------------------------------------------------------

	std::vector<Vec3> MetricViews() {
		std::vector<Vec3> out;
		for (double theta : { 0.05, 0.35, 0.65, 0.95, 1.2, 1.4, 1.52 }) {
			for (double phi : { 0.0, 2.2 }) {
				out.push_back(DirectionFromAngles(theta, phi));
			}
		}
		return out;
	}
	std::vector<Vec3> MetricLights() {
		std::vector<Vec3> out;
		for (int i = 0; i < 10; ++i) {
			const double theta = std::acos(1.0 - (i + 0.5) / 10.0); // cosine-uniform rings
			for (int j = 0; j < 8; ++j) {
				out.push_back(DirectionFromAngles(theta, (j + 0.25) * 2.0 * kPi / 8.0));
			}
		}
		return out;
	}

	// Per view: sum over lights of |f - f_ref| mu_l over sum of f_ref mu_l (with each view's mirror direction added), max over
	// channels; max over views. The fraction of the reflected light the fit puts in the wrong place or adds or loses.
	double BsdfL1(const std::function<Vec3(Vec3, Vec3)>& f, const std::function<Vec3(Vec3, Vec3)>& ref) {
		static const std::vector<Vec3> lights = MetricLights();
		double worst = 0.0;
		for (Vec3 v : MetricViews()) {
			Vec3 diff, total;
			std::vector<Vec3> ls = lights;
			ls.push_back({ -v.x, -v.y, v.z });
			for (Vec3 l : ls) {
				const Vec3 a = f(l, v);
				const Vec3 b = ref(l, v);
				for (int c = 0; c < 3; ++c) {
					diff[c] += std::abs(a[c] - b[c]) * l.z;
					total[c] += b[c] * l.z;
				}
			}
			for (int c = 0; c < 3; ++c) {
				worst = (std::max)(worst, diff[c] / (std::max)(total[c], 1.0e-6));
			}
		}
		return worst;
	}

	// The same comparison under broad lights: the light reflected towards v, binned by where it comes from into 8 x 8 cells
	// (mu and azimuth uniform; each cell an area light of pi / 64 sr of projected solid angle). Each closure's lobes are
	// importance-sampled by their own samplers, so sharp lobes are integrated, not missed. L1 over the cells against their sum,
	// per view (four views), max over channels and views. Insensitive to where exactly a highlight sits within a cell: it
	// reads the lobe's energy and broad shape, not its sharpness. The reference is the unfitted form (equal to the enumerated
	// paths: the anchor column).
	std::vector<Vec3> CellEnergy(const NormalFormModel& m, Vec3 v) {
		constexpr int kCells = 8, kGrid = 32;
		std::vector<Vec3> cells(kCells * kCells);
		const auto cellOf = [](Vec3 l) {
			const int i = (std::min)(static_cast<int>(l.z * kCells), kCells - 1);
			double phi = std::atan2(l.y, l.x);
			phi += phi < 0.0 ? 2.0 * kPi : 0.0;
			const int j = (std::min)(static_cast<int>(phi / (2.0 * kPi) * kCells), kCells - 1);
			return i * kCells + j;
		};
		const double n = 1.0 / (kGrid * kGrid);
		for (size_t c = 0; c < m.Form().closures.size(); ++c) {
			const SlabParameters& p = m.Form().closures[c].parameters;
			const SlabReferenceModel model(p);
			for (int a = 0; a < kGrid; ++a) {
				for (int b = 0; b < kGrid; ++b) {
					const double u0 = (a + 0.5) / kGrid, u1 = (b + 0.5) / kGrid;
					if (p.kind == ClosureKind::Slab) {
						const Vec3 h = SampleGgxVisibleNormal(v, model.Alpha(), u0, u1);
						const Vec3 ls = h * (2.0 * Dot(v, h)) - v;
						const double pdf = ls.z > 0.0 ? GgxReflectionPdf(model.Alpha(), ls, v) : 0.0;
						if (pdf > 0.0) {
							cells[cellOf(ls)] += model.EvaluateSpecular(ls, v) * m.ClosureTransfer(c, ls.z, v.z).specular * (ls.z / pdf * n);
						}
						const Vec3 ld = SampleCosine(u0, u1);
						if (ld.z > 0.0) {
							cells[cellOf(ld)] += model.EvaluateDiffuse(ld, v) * m.ClosureTransfer(c, ld.z, v.z).diffuse * (kPi * n);
						}
					} else {
						const SurfaceClosure k = MakeFuzzClosure({ Clamp01(p.diffuseAlbedo), p.roughness });
						const ClosureKindModel& kind = KindOf(k);
						const Vec3 l = kind.SampleLocal(Tables(), k, v, u0, u1, kSpecularLobe);
						const double pdf = kind.PdfLocal(Tables(), k, l, v, kSpecularLobe);
						if (l.z > 0.0 && pdf > 0.0) {
							cells[cellOf(l)] += kind.EvaluateLocal(Tables(), k, l, v).specular * m.ClosureTransfer(c, l.z, v.z).specular * (l.z / pdf * n);
						}
					}
				}
			}
		}
		return cells;
	}

	double FilteredL1(const NormalFormModel& fit, const NormalFormModel& ref) {
		double worst = 0.0;
		for (double theta : { 0.3, 0.8, 1.2, 1.45 }) {
			const Vec3 v = DirectionFromAngles(theta, 0.0);
			const std::vector<Vec3> a = CellEnergy(fit, v);
			const std::vector<Vec3> b = CellEnergy(ref, v);
			Vec3 diff, total;
			for (size_t c = 0; c < a.size(); ++c) {
				for (int k = 0; k < 3; ++k) {
					diff[k] += std::abs(a[c][k] - b[c][k]);
					total[k] += b[c][k];
				}
			}
			for (int k = 0; k < 3; ++k) {
				worst = (std::max)(worst, diff[k] / (std::max)(total[k], 1.0e-9));
			}
		}
		return worst;
	}

	struct AlbedoError {
		double absolute = 0.0; // max |A - A_ref| / max(A_ref, 0.02)
		double gain = 0.0;     // max (A - A_ref) / max(A_ref, 0.02): positive is energy the fit adds
	};
	AlbedoError CompareAlbedo(const NormalFormModel& fit, const NormalFormModel& ref) {
		AlbedoError e;
		for (double mu : { 1.0, 0.8, 0.5, 0.25, 0.1 }) {
			const Vec3 v = DirectionFromCosine(mu);
			const Vec3 a = fit.DirectionalAlbedo(v, 40);
			const Vec3 b = ref.DirectionalAlbedo(v, 40);
			for (int c = 0; c < 3; ++c) {
				const double r = (a[c] - b[c]) / (std::max)(b[c], 0.02);
				e.absolute = (std::max)(e.absolute, std::abs(r));
				e.gain = (std::max)(e.gain, r);
			}
		}
		return e;
	}

	double RelativeError(Vec3 a, Vec3 b) {
		const auto rel = [](double x, double y) { return std::abs(x - y) / (std::max)(std::abs(y), 1.0e-3); };
		return (std::max)({ rel(a.x, b.x), rel(a.y, b.y), rel(a.z, b.z) });
	}

	double StatisticsError(const CoverageStatistics& a, const CoverageStatistics& b) {
		return (std::max)(std::abs(a.coverage - b.coverage), MaxComponent({ std::abs(a.occupied.x - b.occupied.x), std::abs(a.occupied.y - b.occupied.y),
			std::abs(a.occupied.z - b.occupied.z) }));
	}

	// A closure's directional albedo through its kind, from the tables.
	Vec3 KindAlbedo(const SlabParameters& p, double mu) {
		SurfaceClosure c = p.kind == ClosureKind::Fuzz ? MakeFuzzClosure({ Clamp01(p.diffuseAlbedo), p.roughness }) : MakeSlabClosure(p);
		return KindOf(c).Albedo(Tables(), c, mu).Total();
	}
	Vec3 KindAverage(const SlabParameters& p) {
		SurfaceClosure c = p.kind == ClosureKind::Fuzz ? MakeFuzzClosure({ Clamp01(p.diffuseAlbedo), p.roughness }) : MakeSlabClosure(p);
		return KindOf(c).AverageAlbedo(Tables(), c).diffuse + KindOf(c).AverageAlbedo(Tables(), c).specular;
	}

	bool SameParameters(const SlabParameters& a, const SlabParameters& b) {
		const auto eq = [](Vec3 x, Vec3 y) { return x.x == y.x && x.y == y.y && x.z == y.z; };
		return a.kind == b.kind && eq(a.diffuseAlbedo, b.diffuseAlbedo) && eq(a.f0, b.f0) && eq(a.f90, b.f90) && a.roughness == b.roughness &&
			a.diffuseRoughness == b.diffuseRoughness && eq(a.emission, b.emission) && a.hasMedium == b.hasMedium &&
			eq(a.mediumTransmittance, b.mediumTransmittance) && a.mediumDistance == b.mediumDistance;
	}

	struct Rng {
		uint64_t s = 0x9e3779b97f4a7c15ull;
		double Next() {
			s ^= s << 13;
			s ^= s >> 7;
			s ^= s << 17;
			return static_cast<double>(s >> 11) * (1.0 / 9007199254740992.0);
		}
		Vec3 Color(double lo, double hi) { return { lo + (hi - lo) * Next(), lo + (hi - lo) * Next(), lo + (hi - lo) * Next() }; }
	};

	NormalFormClosure RandomClosure(Rng& r, int type) {
		NormalFormClosure c;
		SlabParameters& p = c.parameters;
		c.crossing = 0.001;
		switch (type) {
		case 0: // dielectric
			p.diffuseAlbedo = r.Color(0.02, 0.95);
			p.f0 = Splat(0.02 + 0.06 * r.Next());
			p.roughness = 0.08 + 0.9 * r.Next();
			p.diffuseRoughness = r.Next() < 0.5 ? 0.0 : r.Next();
			break;
		case 1: // metal
			p.diffuseAlbedo = Splat(0.0);
			p.f0 = r.Color(0.3, 1.0);
			p.f90 = Splat(1.0);
			p.roughness = 0.08 + 0.9 * r.Next();
			break;
		case 2: // coat
			p.diffuseAlbedo = Splat(0.0);
			p.f0 = Splat(0.02 + 0.08 * r.Next());
			p.roughness = 0.05 + 0.6 * r.Next();
			p.hasMedium = true;
			p.mediumTransmittance = r.Color(0.3, 1.0);
			p.mediumDistance = 0.001;
			break;
		default: // fuzz
			p.kind = ClosureKind::Fuzz;
			p.diffuseAlbedo = r.Color(0.2, 1.0);
			p.roughness = r.Next();
			break;
		}
		return c;
	}

	// --- Leaf rules -------------------------------------------------------------------------------------------------------

	struct BoundRow {
		const char* pair;
		double directionalExcess = 0.0; // max over mu of A(merge) - weighted mean, absolute
		double averageExcess = 0.0;     // the same for the hemispherical average
		double normalIncidence = 0.0;   // max |A(1) - mean A(1)|
	};

	std::vector<BoundRow> TestMergeRules() {
		Timer timer{ "merge rules" };
		// The fuzz merge inverts R(1) over roughness; it must be monotone for the inverse to be continuous.
		{
			double previous = LookupFuzz(Tables(), 0.0, 1.0).albedo;
			const bool rising = LookupFuzz(Tables(), 1.0, 1.0).albedo >= previous;
			for (int i = 1; i <= 400; ++i) {
				const double r = LookupFuzz(Tables(), i / 400.0, 1.0).albedo;
				Require(rising ? r >= previous - 1e-12 : r <= previous + 1e-12, Fmt("fuzz R(1) is not monotone in roughness at %.3f", i / 400.0));
				previous = r;
			}
		}
		std::vector<BoundRow> rows;
		const std::pair<int, int> pairs[] = { { 0, 0 }, { 0, 1 }, { 1, 1 }, { 2, 2 }, { 0, 2 }, { 3, 3 }, { 3, 2 }, { 3, 0 } };
		const char* names[] = { "dielectric + dielectric", "dielectric + metal", "metal + metal", "coat + coat", "dielectric + coat (opaque + medium)",
			"fuzz + fuzz", "fuzz + coat (ToSlab)", "fuzz + dielectric (ToSlab)" };
		Rng r;
		for (size_t k = 0; k < std::size(pairs); ++k) {
			BoundRow row{ names[k] };
			for (int trial = 0; trial < 200; ++trial) {
				NormalFormClosure a = RandomClosure(r, pairs[k].first);
				NormalFormClosure b = RandomClosure(r, pairs[k].second);
				a.weight = 0.05 + r.Next();
				b.weight = 0.05 + r.Next();
				const NormalFormClosure m = MergeClosures(Tables(), a, b);
				Require(std::abs(m.weight - (a.weight + b.weight)) < 1e-15, "merge weight");
				// Symmetry, bit for bit (but the path).
				const NormalFormClosure m2 = MergeClosures(Tables(), b, a);
				Require(SameParameters(m.parameters, m2.parameters), std::string("merge is not symmetric: ") + names[k]);
				// Endpoints, bit for bit.
				NormalFormClosure zero = b;
				zero.weight = 0.0;
				Require(SameParameters(MergeClosures(Tables(), a, zero).parameters, a.parameters), "merge endpoint wb = 0");
				Require(SameParameters(MergeClosures(Tables(), zero, a).parameters, a.parameters), "merge endpoint wa = 0");
				// U kept.
				const double s = a.weight + b.weight;
				const Vec3 u = (LeafTransmittanceOf(Tables(), a) * a.weight + LeafTransmittanceOf(Tables(), b) * b.weight) * (1.0 / s);
				Require(RelativeError(LeafTransmittanceOf(Tables(), m), u) < 1e-9 || MaxComponent(u) < 1e-9, std::string("merge U: ") + names[k]);
				// Albedo bounds.
				for (double mu : { 1.0, 0.9, 0.7, 0.5, 0.3, 0.15, 0.05 }) {
					const Vec3 mean = (KindAlbedo(a.parameters, mu) * a.weight + KindAlbedo(b.parameters, mu) * b.weight) * (1.0 / s);
					const Vec3 got = KindAlbedo(m.parameters, mu);
					row.directionalExcess = (std::max)(row.directionalExcess, MaxComponent(got - mean));
					if (mu == 1.0) {
						row.normalIncidence = (std::max)(row.normalIncidence, MaxComponent({ std::abs(got.x - mean.x), std::abs(got.y - mean.y), std::abs(got.z - mean.z) }));
					}
				}
				const Vec3 meanAverage = (KindAverage(a.parameters) * a.weight + KindAverage(b.parameters) * b.weight) * (1.0 / s);
				row.averageExcess = (std::max)(row.averageExcess, MaxComponent(KindAverage(m.parameters) - meanAverage));
			}
			rows.push_back(row);
		}
		return rows;
	}

	void TestToSlab(double& worstNormal, double& worstAverage, double& worstDirectional) {
		Timer timer{ "ToSlab" };
		worstNormal = worstAverage = worstDirectional = 0.0;
		Rng r;
		for (int trial = 0; trial < 100; ++trial) {
			NormalFormClosure fuzz = RandomClosure(r, 3);
			fuzz.weight = 1.0;
			const NormalFormClosure s = ToSlab(Tables(), fuzz);
			Require(s.parameters.kind == ClosureKind::Slab && s.parameters.hasMedium, "ToSlab(fuzz) is a clear medium slab");
			const Vec3 a1 = KindAlbedo(fuzz.parameters, 1.0), b1 = KindAlbedo(s.parameters, 1.0);
			worstNormal = (std::max)(worstNormal, MaxComponent({ std::abs(a1.x - b1.x), std::abs(a1.y - b1.y), std::abs(a1.z - b1.z) }));
			const Vec3 aa = KindAverage(fuzz.parameters), ba = KindAverage(s.parameters);
			worstAverage = (std::max)(worstAverage, MaxComponent(ba - aa));
			for (double mu : { 0.9, 0.7, 0.5, 0.3, 0.15, 0.05 }) {
				worstDirectional = (std::max)(worstDirectional, MaxComponent(KindAlbedo(s.parameters, mu) - KindAlbedo(fuzz.parameters, mu)));
			}
			// ToSlab of a slab is the identity.
			const NormalFormClosure slab = RandomClosure(r, trial % 3);
			Require(SameParameters(ToSlab(Tables(), slab).parameters, slab.parameters), "ToSlab(slab) is the identity");
		}
	}

	void TestNormalAndGlintRules() {
		const Vec3 na = Normalize({ 0.3, 0.0, 1.0 });
		const Vec3 nb = Normalize({ -0.2, 0.25, 1.0 });
		Require(MergeNormals(na, nb, 1.0, 0.0, 0.1).normal.x == na.x && MergeNormals(na, nb, 1.0, 0.0, 0.1).alpha2 == 0.1, "normal endpoint");
		Require(MergeNormals(na, nb, 0.0, 1.0, 0.1).normal.y == nb.y, "normal endpoint b");
		double previousAlpha = 0.1;
		Vec3 previous = na;
		double worstStep = 0.0;
		for (int i = 1; i <= 1000; ++i) {
			const double w = i / 1000.0;
			const MergedNormal m = MergeNormals(na, nb, 1.0 - w, w, 0.1);
			Require(m.alpha2 >= 0.1 - 1e-15, "normal merge widens");
			worstStep = (std::max)({ worstStep, Length(m.normal - previous), std::abs(m.alpha2 - previousAlpha) });
			previous = m.normal;
			previousAlpha = m.alpha2;
			const MergedNormal s = MergeNormals(nb, na, w, 1.0 - w, 0.1);
			Require(Length(s.normal - m.normal) < 1e-15 && std::abs(s.alpha2 - m.alpha2) < 1e-15, "normal merge symmetric");
		}
		Require(worstStep < 2e-3, "normal merge continuous");
		// Extension lists: a shared kind keeps the first side's payload with the area-weighted strength, a one-sided
		// extension keeps its area share, and a third distinct kind drops the lightest.
		auto ext = [](uint32_t kind, uint32_t word, double strength) {
			RecordExtension e;
			e.kind = static_cast<ExtensionKind>(kind);
			e.words[0] = word;
			e.strength = strength;
			return e;
		};
		const std::vector<RecordExtension> glint = { ext(0, 7, 1.0) }, smooth;
		const std::vector<RecordExtension> half = MergeExtensions(glint, smooth, 0.25, 0.75);
		Require(half.size() == 1 && std::abs(half[0].strength - 0.25) < 1e-15, "glint strength is the glint's area share");
		Require(MergeExtensions(glint, smooth, 1.0, 0.0)[0].strength == 1.0 && MergeExtensions(glint, smooth, 0.0, 1.0).empty(), "glint endpoints");
		const std::vector<RecordExtension> shared = MergeExtensions({ ext(0, 7, 1.0) }, { ext(0, 9, 0.5) }, 0.5, 0.5);
		Require(shared.size() == 1 && shared[0].words[0] == 7 && std::abs(shared[0].strength - 0.75) < 1e-15, "shared kind: first payload, weighted strength");
		const std::vector<RecordExtension> both = MergeExtensions({ ext(0, 7, 1.0) }, { ext(17, 3, 1.0) }, 0.5, 0.5);
		Require(both.size() == 2 && both[0].kind == ExtensionKind::Glint && static_cast<uint32_t>(both[1].kind) == 17, "different kinds both kept");
		const std::vector<RecordExtension> three = MergeExtensions({ ext(0, 7, 1.0), ext(17, 3, 1.0) }, { ext(18, 5, 1.0) }, 0.8, 0.2);
		Require(three.size() == 2 && static_cast<uint32_t>(three[0].kind) == 0 && static_cast<uint32_t>(three[1].kind) == 17,
				"a third kind drops the lightest");
	}

	// A test-only Distribution extension of two units (id 21): the fit reads only its size.
	class TestTwoUnitExtension final : public ExtensionKindModel {
	public:
		ExtensionKind Id() const override { return static_cast<ExtensionKind>(21); }
		std::string_view Name() const override { return "TEST_FIT_EXT"; }
		std::string_view HlslType() const override { return "SlabExtensionTestFit"; }
		std::string_view HlslInclude() const override { return "TestKinds/testFit.hlsli"; }
		uint32_t Units() const override { return 2; }
		KindWords Encode(std::span<const double>) const override { return {}; }
		KindPayload PayloadOf(const KindWords&) const override { return {}; }
		std::vector<SurfaceExtension> ExampleExtensions() const override { return {}; }
	};
	const TestTwoUnitExtension kTwoUnit;

	// A second test-only Distribution extension (id 22, one unit), for a merge whose two closures carry three kinds.
	class TestThirdExtension final : public ExtensionKindModel {
	public:
		ExtensionKind Id() const override { return static_cast<ExtensionKind>(22); }
		std::string_view Name() const override { return "TEST_FIT_EXT_THIRD"; }
		std::string_view HlslType() const override { return "SlabExtensionTestFitThird"; }
		std::string_view HlslInclude() const override { return "TestKinds/testFit.hlsli"; }
		uint32_t Units() const override { return 1; }
		KindWords Encode(std::span<const double>) const override { return {}; }
		KindPayload PayloadOf(const KindWords&) const override { return {}; }
		std::vector<SurfaceExtension> ExampleExtensions() const override { return {}; }
	};
	const TestThirdExtension kThird;

	// Record bytes count extensions by unit, plus the table word; DropExtension removes a closure's last extension first.
	void TestExtensionBytes() {
		RegisterExtensionKind(kTwoUnit);
		NormalForm f;
		NormalFormClosure c;
		c.weight = 1.0;
		f.closures = { c };
		Require(FitRecordBytes(f) == 0, "one Slab without an extension: the simple pixel");
		f.closures[0].extensions.Add(ExtensionKind::Glint);
		Require(FitRecordBytes(f) == 36, "Slab + glint: 4 + 16 + 16 = 36 B");
		f.closures[0].extensions.Add(kTwoUnit.Id());
		Require(FitRecordBytes(f) == 72, "Slab + glint + two-unit extension: 4 + 16 + 16 + 32 + 4 (table) = 72 B");
		const FitPlan plan = PlanFit(f, { 1, 0, 40 });
		Require(plan.ops.size() == 1 && plan.ops[0].kind == FitOpKind::DropExtension && plan.withinBudget && plan.after.recordBytes == 36,
				"drop the last extension first: " + plan.Describe());
		const FitPlan both = PlanFit(f, { 1, 0, 24 });
		Require(both.ops.size() == 2 && both.ops[1].kind == FitOpKind::DropExtension && both.withinBudget, "then the glint: " + both.Describe());
		// Five extensions overflow storage's four even under an open byte cap.
		NormalForm mix;
		for (uint32_t i = 0; i < 3; ++i) {
			NormalFormClosure m = c;
			m.weight = 1.0 / 3.0;
			m.extensions.Add(ExtensionKind::Glint);
			m.extensions.Add(kTwoUnit.Id());
			for (uint32_t st = 0; st < (std::min)(i + 1, 2u); ++st) {
				m.path.push_back({ st, uint8_t(st == i ? 0 : 1) });
			}
			mix.closures.push_back(m);
		}
		mix.splits = { { SplitKind::Mix, 1.0 }, { SplitKind::Mix, 0.5 } };
		Require(CountFit(mix).extensions == 6 && !CountFit(mix).Within({ 4, 2, 0xffffffffu }), "six extensions are over storage's four");
		const FitPlan six = PlanFit(mix, { 4, 2, 0xffffffffu });
		Require(six.withinBudget && six.after.extensions <= kRecordMaxExtensions, "the fit brings six extensions to four: " + six.Describe());

		// W78: a merge whose union of kinds would pass kMaxExtensionsPerClosure is preceded by the DropExtension of the second
		// closure's kinds that do not fit, so the shape and the values (MergeExtensions, the GPU's) keep the same kinds.
		RegisterExtensionKind(kThird);
		NormalForm three;
		NormalFormClosure ca = c;
		ca.weight = 0.5;
		ca.path = { { 0, 0 } };
		ca.extensions.Add(ExtensionKind::Glint);
		ca.extensions.Add(kTwoUnit.Id());
		NormalFormClosure cb = ca;
		cb.path = { { 0, 1 } };
		cb.extensions = {};
		cb.extensions.Add(kThird.Id());
		cb.extensions.Add(kTwoUnit.Id());
		three.closures = { ca, cb };
		three.splits = { { SplitKind::Mix, 0.5 } };
		const FitPlan merged = PlanFit(three, { 1, 0, 0xffffffffu });
		bool dropped = false;
		ExtensionKindList kept;
		for (size_t i = 0; i + 1 < merged.ops.size(); ++i) {
			const FitOp& drop = merged.ops[i];
			const FitOp& next = merged.ops[i + 1];
			if (drop.kind == FitOpKind::DropExtension && next.kind == FitOpKind::Merge && drop.first == next.second) {
				const NormalFormClosure& second = three.closures[next.second];
				const NormalFormClosure& first = three.closures[next.first];
				dropped = !first.extensions.Has(second.extensions[drop.second]);
				kept = first.extensions;
			}
		}
		Require(merged.withinBudget && dropped, "a DropExtension of the kind the merge cannot keep precedes it: " + merged.Describe());
		const NormalForm fitted = ApplyFitPlan(BuildSlabTables(), three, merged);
		const ExtensionKindList& got = fitted.closures.empty() ? ExtensionKindList{} : fitted.closures[0].extensions;
		Require(fitted.closures.size() == 1 && got.Size() == 2 && got[0] == kept[0] && got[1] == kept[1], "the merged closure keeps the first's two kinds");
	}

	// --- Fixtures ---------------------------------------------------------------------------------------------------------

	struct Fixture {
		std::string name;
		std::string pair; // the kind pair or operation it exercises
		std::function<SlabGraph(double)> graph;
		std::vector<FitBudget> budgets;
	};

	FitBudget Budget(uint32_t closures, uint32_t covers) { return { closures, covers, 0xffffffffu }; }

	std::vector<Fixture> Fixtures() {
		std::vector<Fixture> f;
		const auto mix = [](auto make) {
			return [make](double w) {
				Builder b;
				return b.Finish(make(b, w));
			};
		};
		f.push_back({ "Mix(dielectric A, dielectric B)", "dielectric + dielectric",
			mix([](Builder& b, double w) { return b.Mix(b.DielA(), b.DielB(), w); }), { Budget(1, 0) } });
		f.push_back({ "Mix(dielectric, gold)", "dielectric + metal", mix([](Builder& b, double w) { return b.Mix(b.DielA(), b.Gold(), w); }), { Budget(1, 0) } });
		f.push_back({ "Mix(gold, silver)", "metal + metal", mix([](Builder& b, double w) { return b.Mix(b.Gold(), b.Silver(), w); }), { Budget(1, 0) } });
		f.push_back({ "Mix(r 0.15, r 0.85)", "smooth + rough", mix([](Builder& b, double w) {
			return b.Mix(b.Dielectric(Splat(0.5), 0.15), b.Dielectric(Splat(0.5), 0.85), w);
		}), { Budget(1, 0) } });
		f.push_back({ "Layer(Mix(coat A, coat B), wood)", "coat + coat (covers)", mix([](Builder& b, double w) {
			return b.Layer(b.Mix(b.CoatA(), b.CoatB(), w), b.Wood());
		}), { Budget(2, 1), Budget(1, 0) } });
		f.push_back({ "Layer(Mix(W(fuzz, 0.7), coat), wood)", "fuzz + coat (ToSlab)", mix([](Builder& b, double w) {
			return b.Layer(b.Mix(b.W(b.FuzzA(), 0.7), b.CoatA(), w), b.Wood());
		}), { Budget(2, 1), Budget(1, 0) } });
		f.push_back({ "Layer(Mix(fuzz A, fuzz B), wood)", "fuzz + fuzz (covers)", mix([](Builder& b, double w) {
			return b.Layer(b.Mix(b.FuzzA(), b.FuzzB(), w), b.Wood());
		}), { Budget(2, 1) } });
		f.push_back({ "Layer(Mix(coat, opaque decal), wood)", "coat + opaque", mix([](Builder& b, double w) {
			return b.Layer(b.Mix(b.CoatA(), b.Decal(), w), b.Wood());
		}), { Budget(2, 1) } });
		f.push_back({ "Layer(W(coat), dielectric)", "fold coat", mix([](Builder& b, double w) { return b.Layer(b.W(b.CoatA(), w), b.DielA()); }),
			{ Budget(1, 0) } });
		f.push_back({ "Layer(W(coat), gold)", "fold coat over metal", mix([](Builder& b, double w) { return b.Layer(b.W(b.CoatA(), w), b.Gold()); }),
			{ Budget(1, 0) } });
		f.push_back({ "Layer(W(fuzz), dielectric)", "fold fuzz", mix([](Builder& b, double w) { return b.Layer(b.W(b.FuzzA(), w), b.DielA()); }),
			{ Budget(1, 0) } });
		f.push_back({ "Layer(W(opaque decal), wood)", "fold opaque", mix([](Builder& b, double w) { return b.Layer(b.W(b.Decal(), w), b.Wood()); }),
			{ Budget(1, 0) } });
		f.push_back({ "Layer(coat, Mix(white, dark metal))", "fold over a Mix", mix([](Builder& b, double w) {
			return b.Layer(b.CoatA(), b.Mix(b.Dielectric(Splat(0.9), 0.5), b.Metal(Splat(0.12), 0.3), w));
		}), { Budget(2, 0), Budget(1, 0) } });
		f.push_back({ "Mix(Mix(dielectric, gold), dielectric B)", "three-way Mix", mix([](Builder& b, double w) {
			return b.Mix(b.Mix(b.DielA(), b.Gold(), w), b.DielB(), 0.4);
		}), { Budget(2, 1), Budget(1, 0) } });
		f.push_back({ "Layer(varnish, Layer(W(decal), wood))", "nested covers", mix([](Builder& b, double w) {
			return b.Layer(b.CoatB(), b.Layer(b.W(b.Decal(), w), b.Wood()));
		}), { Budget(2, 1), Budget(1, 0) } });
		f.push_back({ "Layer(Layer(coat A, W(coat B)), dielectric)", "two coats", mix([](Builder& b, double w) {
			return b.Layer(b.Layer(b.CoatA(), b.W(b.CoatB(), w)), b.DielA());
		}), { Budget(2, 1), Budget(1, 0) } });
		return f;
	}

	struct OverlayFixture {
		std::string name;
		OverlayOperator op;
		std::function<NodeId(Builder&)> program;
		std::function<NodeId(Builder&)> source;
		FitBudget budget;
	};

	std::vector<OverlayFixture> OverlayFixtures() {
		return {
			{ "MixOver(Mix(rock, moss), soil)", OverlayOperator::MixOver,
				[](Builder& b) { return b.Mix(b.Dielectric({ 0.4, 0.4, 0.38 }, 0.7), b.Dielectric({ 0.2, 0.35, 0.1 }, 0.9), 0.3); },
				[](Builder& b) { return b.Soil(); }, Budget(2, 1) },
			{ "MixOver(Layer(coat, dielectric), soil)", OverlayOperator::MixOver, [](Builder& b) { return b.Layer(b.CoatA(), b.DielA()); },
				[](Builder& b) { return b.Soil(); }, Budget(2, 1) },
			{ "LayerOver(dielectric, water)", OverlayOperator::LayerOver, [](Builder& b) { return b.DielA(); }, [](Builder& b) { return b.Water(); },
				Budget(1, 0) },
			{ "LayerOver(Layer(coat, dielectric), water)", OverlayOperator::LayerOver, [](Builder& b) { return b.Layer(b.CoatA(), b.DielA()); },
				[](Builder& b) { return b.Water(); }, Budget(2, 1) },
		};
	}

	SlabGraph Single(const std::function<NodeId(Builder&)>& make) {
		Builder b;
		return b.Finish(make(b));
	}

	// --- Tests ------------------------------------------------------------------------------------------------------------

	void TestFlattenStructure() {
		for (const Fixture& f : Fixtures()) {
			const SlabGraph g = f.graph(0.37);
			const NormalForm a = FlattenSurface(g, kNoTextures);
			const NormalForm b = FlattenStructure(g, kNoTextures);
			Require(a.closures.size() == b.closures.size() && a.splits.size() == b.splits.size(), "FlattenStructure shape: " + f.name);
			for (size_t i = 0; i < a.closures.size(); ++i) {
				Require(std::abs(a.closures[i].weight - b.closures[i].weight) < 1e-15 && a.closures[i].path.size() == b.closures[i].path.size(),
					"FlattenStructure closure: " + f.name);
			}
			// Weights 0 and 1 keep the shape.
			Require(FlattenStructure(f.graph(0.0), kNoTextures).closures.size() == b.closures.size(), "FlattenStructure at 0: " + f.name);
			Require(FlattenStructure(f.graph(1.0), kNoTextures).closures.size() == b.closures.size(), "FlattenStructure at 1: " + f.name);
		}
	}

	bool SamePlan(const FitPlan& a, const FitPlan& b) {
		if (a.ops.size() != b.ops.size()) {
			return false;
		}
		for (size_t i = 0; i < a.ops.size(); ++i) {
			if (a.ops[i].kind != b.ops[i].kind || a.ops[i].first != b.ops[i].first || a.ops[i].second != b.ops[i].second) {
				return false;
			}
		}
		return true;
	}

	void TestPlansAreShapeOnly() {
		for (const Fixture& f : Fixtures()) {
			for (const FitBudget& budget : f.budgets) {
				const FitPlan reference = PlanFit(FlattenStructure(f.graph(0.5), kNoTextures), budget);
				Require(reference.withinBudget, "plan within budget: " + f.name);
				for (double w : { 0.0, 0.01, 0.3, 0.99, 1.0 }) {
					Require(SamePlan(reference, PlanFit(FlattenStructure(f.graph(w), kNoTextures), budget)), "plan depends on a weight: " + f.name);
				}
			}
		}
	}

	// The fit error table.
	struct TableRow {
		std::string fixture, pair, budget, plan;
		AlbedoError albedo;
		double l1 = 0.0;
		double filtered = 0.0; // FilteredL1 at w = 0.5
		AlbedoError albedoTop; // folds with FoldRoughness::Top
		double l1Top = 0.0;
		bool hasFold = false;
		double anchor = 0.0;   // the unfitted form against the enumerated paths
		double statistics = 0.0;
	};

	TableRow Measure(const std::string& name, const std::string& pair, const std::function<SlabGraph(double)>& graph,
		const std::function<NormalForm(double)>& form, const FitPlan& plan, const FitBudget& budget) {
		TableRow row;
		row.fixture = name;
		row.pair = pair;
		row.budget = std::to_string(budget.closures) + "/" + std::to_string(budget.covers);
		row.plan = plan.Describe();
		for (const FitOp& op : plan.ops) {
			row.hasFold = row.hasFold || op.kind == FitOpKind::Fold;
		}
		for (double w : { 0.25, 0.5, 0.75 }) {
			const SlabGraph g = graph(w);
			EnumeratedSurfaceReference enumerated;
			Require(EnumeratedSurfaceReference::Build(g, kNoTextures, enumerated), "enumeration failed: " + name);
			const NormalForm full = form(w);
			const NormalFormModel reference(full);
			row.anchor = (std::max)(row.anchor, BsdfL1([&](Vec3 l, Vec3 v) { return reference.Evaluate(l, v); },
				[&](Vec3 l, Vec3 v) { return enumerated.Evaluate(l, v); }));
			for (int mode = 0; mode < (row.hasFold ? 2 : 1); ++mode) {
				FitPlanOptions options;
				options.foldRoughness = mode == 0 ? FoldRoughness::EnergyWeighted : FoldRoughness::Top;
				const NormalForm fitted = ApplyFitPlan(Tables(), full, plan, options);
				Require(CountFit(fitted).Within(budget), "fitted form over budget: " + name);
				const NormalFormModel model(fitted);
				const double l1 = BsdfL1([&](Vec3 l, Vec3 v) { return model.Evaluate(l, v); }, [&](Vec3 l, Vec3 v) { return enumerated.Evaluate(l, v); });
				const AlbedoError a = CompareAlbedo(model, reference);
				AlbedoError& ra = mode == 0 ? row.albedo : row.albedoTop;
				double& rl = mode == 0 ? row.l1 : row.l1Top;
				ra.absolute = (std::max)(ra.absolute, a.absolute);
				ra.gain = (std::max)(ra.gain, a.gain);
				rl = (std::max)(rl, l1);
				if (mode == 0 && w == 0.5) {
					row.filtered = FilteredL1(model, reference);
				}
				row.statistics = (std::max)(row.statistics, StatisticsError(NormalFormStatistics(fitted), NormalFormStatistics(full)));
			}
		}
		return row;
	}

	std::vector<TableRow> TestErrorTable() {
		Timer timer{ "error table" };
		std::vector<TableRow> rows;
		for (const Fixture& f : Fixtures()) {
			for (const FitBudget& budget : f.budgets) {
				const FitPlan plan = PlanFit(FlattenStructure(f.graph(0.5), kNoTextures), budget);
				rows.push_back(Measure(f.name, f.pair, f.graph, [&](double w) { return FlattenStructure(f.graph(w), kNoTextures); }, plan, budget));
			}
		}
		for (const OverlayFixture& o : OverlayFixtures()) {
			const SlabGraph program = Single(o.program);
			const SlabGraph source = Single(o.source);
			const NormalForm ps = FlattenStructure(program, kNoTextures);
			const NormalForm ss = FlattenStructure(source, kNoTextures);
			const FitPlan plan = PlanOverlayFit(ps, ss, o.op, o.budget);
			Require(plan.withinBudget && plan.endpointExact, "overlay plan: " + o.name);
			rows.push_back(Measure(o.name, o.op == OverlayOperator::MixOver ? "MixOver" : "LayerOver",
				[&](double w) { return ComposeGraph(program, source, o.op, w); }, [&](double w) { return ComposeOverlay(ps, ss, o.op, w, 0.001); }, plan,
				o.budget));
		}
		for (const TableRow& r : rows) {
			Require(r.statistics < 1e-9, "the fit changed coverage or U: " + r.fixture + Fmt(" (%.3g)", r.statistics));
			Require(r.anchor < 0.02, "the unfitted form does not match the enumerated paths: " + r.fixture);
		}
		return rows;
	}

	// The heuristic's plan against every plan the generic candidates allow (exhaustive), on the fixtures with a choice.
	struct RegretRow {
		std::string fixture, budget;
		double heuristic = 0.0;
		double best = 0.0;
		double worst = 0.0;
		size_t plans = 0;
		std::string bestPlan;
	};

	double PlanScore(const Fixture& f, const FitPlan& plan, double w) {
		const SlabGraph g = f.graph(w);
		EnumeratedSurfaceReference enumerated;
		EnumeratedSurfaceReference::Build(g, kNoTextures, enumerated);
		const NormalForm fitted = ApplyFitPlan(Tables(), FlattenStructure(g, kNoTextures), plan);
		const NormalFormModel model(fitted);
		return BsdfL1([&](Vec3 l, Vec3 v) { return model.Evaluate(l, v); }, [&](Vec3 l, Vec3 v) { return enumerated.Evaluate(l, v); });
	}

	std::vector<RegretRow> TestHeuristicRegret() {
		Timer timer{ "heuristic regret" };
		std::vector<RegretRow> rows;
		for (const Fixture& f : Fixtures()) {
			for (const FitBudget& budget : f.budgets) {
				const NormalForm shape = FlattenStructure(f.graph(0.5), kNoTextures);
				std::vector<std::vector<FitOp>> plans;
				const auto search = [&](auto&& self, std::vector<FitOp>& prefix) -> void {
					FitCounts counts;
					const std::vector<FitOp> next = FitCandidates(shape, prefix, budget, &counts);
					if (counts.Within(budget) || next.empty()) {
						plans.push_back(prefix);
						return;
					}
					for (const FitOp& op : next) {
						prefix.push_back(op);
						self(self, prefix);
						prefix.pop_back();
					}
				};
				std::vector<FitOp> prefix;
				search(search, prefix);
				if (plans.size() < 2) {
					continue;
				}
				RegretRow row;
				row.fixture = f.name;
				row.budget = std::to_string(budget.closures) + "/" + std::to_string(budget.covers);
				row.plans = plans.size();
				const FitPlan heuristic = PlanFit(shape, budget);
				row.best = 1e30;
				for (const auto& ops : plans) {
					FitPlan p;
					p.ops = ops;
					double score = 0.0;
					for (double w : { 0.25, 0.75 }) {
						score = (std::max)(score, PlanScore(f, p, w));
					}
					if (score < row.best) {
						row.best = score;
						row.bestPlan = p.Describe();
					}
					row.worst = (std::max)(row.worst, score);
				}
				for (double w : { 0.25, 0.75 }) {
					row.heuristic = (std::max)(row.heuristic, PlanScore(f, heuristic, w));
				}
				rows.push_back(row);
			}
		}
		return rows;
	}

	// Continuity under an animated weight: w swept over [0, 1] in 32 steps, the kernel's endpoint branches included (w = 0 is the
	// program, w = 1 the source). The interval with the largest step is then cut into 16 pieces: a jump keeps its whole size in
	// one piece; a continuous response does not (a smooth one gives about 1/16 of the step, a square-root-like one 1/4). Also
	// the gap at each endpoint (1e-6 from the branch), which must vanish with the distance.
	struct ContinuityRow {
		std::string fixture, plan;
		double step = 0.0, subStep = 0.0;
		double gap0 = 0.0, gap1 = 0.0;
		double genericGap0 = 0.0; // the generic plan (program closures merged first) at w -> 0
	};

	std::vector<Vec3> ContinuityResponse(const NormalForm& form) {
		static const std::pair<Vec3, Vec3> pairs[] = {
			{ DirectionFromAngles(0.2, 0.3), DirectionFromAngles(0.25, 3.3) }, { DirectionFromAngles(0.9, 0.0), DirectionFromAngles(0.9, kPi) },
			{ DirectionFromAngles(1.3, 1.0), DirectionFromAngles(0.4, 2.0) }, { DirectionFromAngles(0.6, 0.5), DirectionFromAngles(1.4, 2.5) },
			{ DirectionFromAngles(0.05, 0.0), DirectionFromAngles(0.05, kPi) }, { DirectionFromAngles(1.0, 4.0), DirectionFromAngles(1.2, 1.0) },
		};
		const NormalFormModel model(form);
		std::vector<Vec3> out;
		for (const auto& [l, v] : pairs) {
			out.push_back(model.Evaluate(l, v));
		}
		return out;
	}

	// The largest absolute change over the pairs, each relative to that pair's scale (its largest response over the sweep's
	// samples): a relative error against a value that goes to 0 would grow without a jump.
	using Scale = std::vector<double>;
	Scale ScaleOf(std::initializer_list<std::vector<Vec3>> samples) {
		Scale s;
		for (const std::vector<Vec3>& r : samples) {
			s.resize(r.size(), 1.0e-3);
			for (size_t i = 0; i < r.size(); ++i) {
				s[i] = (std::max)(s[i], MaxComponent(r[i]));
			}
		}
		return s;
	}
	double ResponseDistance(const std::vector<Vec3>& a, const std::vector<Vec3>& b, const Scale& scale) {
		double d = 0.0;
		for (size_t i = 0; i < a.size(); ++i) {
			const Vec3 x = a[i] - b[i];
			d = (std::max)(d, MaxComponent({ std::abs(x.x), std::abs(x.y), std::abs(x.z) }) / scale[i]);
		}
		return d;
	}

	struct Sweep {
		double step = 0.0;
		double subStep = 0.0;
	};
	Sweep SweepContinuity(const std::function<std::vector<Vec3>(double)>& response, const Scale& scale) {
		constexpr int kSteps = 32, kPieces = 16;
		std::vector<std::vector<Vec3>> r(kSteps + 1);
		for (int i = 0; i <= kSteps; ++i) {
			r[i] = response(double(i) / kSteps);
		}
		Sweep sweep;
		int worst = 1;
		for (int i = 1; i <= kSteps; ++i) {
			const double d = ResponseDistance(r[i], r[i - 1], scale);
			if (d > sweep.step) {
				sweep.step = d;
				worst = i;
			}
		}
		std::vector<Vec3> previous = r[worst - 1];
		for (int k = 1; k <= kPieces; ++k) {
			const std::vector<Vec3> next = k == kPieces ? r[worst] : response((worst - 1 + double(k) / kPieces) / kSteps);
			sweep.subStep = (std::max)(sweep.subStep, ResponseDistance(next, previous, scale));
			previous = next;
		}
		return sweep;
	}

	std::vector<ContinuityRow> TestContinuity() {
		Timer timer{ "continuity" };
		std::vector<ContinuityRow> rows;
		for (const OverlayFixture& o : OverlayFixtures()) {
			const NormalForm ps = FlattenStructure(Single(o.program), kNoTextures);
			const NormalForm ss = FlattenStructure(Single(o.source), kNoTextures);
			const FitPlan plan = PlanOverlayFit(ps, ss, o.op, o.budget);
			const FitPlan generic = PlanFit(ComposeOverlay(ps, ss, o.op, 0.5, 0.001), o.budget);
			// The kernel: the endpoint branches, else compose and fit.
			const auto kernel = [&](double w, const FitPlan& p) {
				if (w <= 0.0) {
					return ps;
				}
				if (o.op == OverlayOperator::MixOver && w >= 1.0) {
					return ss;
				}
				return ApplyFitPlan(Tables(), ComposeOverlay(ps, ss, o.op, w, 0.001), p);
			};
			ContinuityRow row;
			row.fixture = o.name;
			row.plan = plan.Describe();
			const Scale scale = ScaleOf({ ContinuityResponse(kernel(0.0, plan)), ContinuityResponse(kernel(0.5, plan)), ContinuityResponse(kernel(1.0, plan)) });
			const Sweep sweep = SweepContinuity([&](double w) { return ContinuityResponse(kernel(w, plan)); }, scale);
			row.step = sweep.step;
			row.subStep = sweep.subStep;
			// The gap to each endpoint's branch at a distance e; it must vanish with e (shrink about 100x from 1e-6 to 1e-8).
			const auto gap = [&](double at, double e, const FitPlan& p) {
				return ResponseDistance(ContinuityResponse(kernel(at == 0.0 ? e : 1.0 - e, p)), ContinuityResponse(kernel(at, p)), scale);
			};
			row.gap0 = gap(0.0, 1e-6, plan);
			row.gap1 = gap(1.0, 1e-6, plan);
			row.genericGap0 = gap(0.0, 1e-6, generic);
			for (double at : { 0.0, 1.0 }) {
				Require(gap(at, 1e-8, plan) < 0.05 * gap(at, 1e-6, plan) + 1e-9,
					"overlay plan is not exact at an endpoint: " + o.name + Fmt(" (w = %.0f) ", at) + row.plan);
			}
			Require(row.subStep < 0.5 * row.step, "overlay response jumps: " + o.name + Fmt(" (%.4g of %.4g)", row.subStep, row.step));
			rows.push_back(row);
		}
		// One program over budget, its own Mix weight animated through exactly 0 and 1 (FlattenStructure keeps the shape).
		for (const Fixture& f : Fixtures()) {
			if (f.name != "Mix(dielectric, gold)" && f.name != "Layer(Mix(coat A, coat B), wood)") {
				continue;
			}
			const FitPlan plan = PlanFit(FlattenStructure(f.graph(0.5), kNoTextures), f.budgets.back());
			ContinuityRow row;
			row.fixture = f.name + " (own weight)";
			row.plan = plan.Describe();
			const auto fitAt = [&](double w) { return ContinuityResponse(ApplyFitPlan(Tables(), FlattenStructure(f.graph(w), kNoTextures), plan)); };
			const Scale scale = ScaleOf({ fitAt(0.0), fitAt(0.5), fitAt(1.0) });
			const Sweep sweep = SweepContinuity(fitAt, scale);
			row.step = sweep.step;
			row.subStep = sweep.subStep;
			Require(row.subStep < 0.5 * row.step, "program fit response jumps: " + f.name);
			rows.push_back(row);
		}
		return rows;
	}

} // namespace

int main() {
	try {
		const auto start = std::chrono::steady_clock::now();
		TestFlattenStructure();
		TestPlansAreShapeOnly();
		TestNormalAndGlintRules();
		TestExtensionBytes();
		const std::vector<BoundRow> bounds = TestMergeRules();
		double toSlabNormal, toSlabAverage, toSlabDirectional;
		TestToSlab(toSlabNormal, toSlabAverage, toSlabDirectional);
		const std::vector<TableRow> table = TestErrorTable();
		const std::vector<ContinuityRow> continuity = TestContinuity();
		const std::vector<RegretRow> regret = TestHeuristicRegret();

		std::printf("\nMerge albedo bounds (200 random pairs each, absolute albedo):\n\n");
		std::printf("| Pair | Directional, max above the weighted mean | Average, max above the mean | Normal incidence, max |difference| |\n|---|---|---|---|\n");
		double worstExcess = 0.0;
		for (const BoundRow& r : bounds) {
			std::printf("| %s | %.4f | %.1e | %.4f |\n", r.pair, r.directionalExcess, r.averageExcess, r.normalIncidence);
			worstExcess = (std::max)(worstExcess, r.directionalExcess);
			Require(r.averageExcess < 1e-6, std::string("merge average albedo above the mean: ") + r.pair);
		}
		std::printf("\nToSlab(fuzz), 100 random: normal incidence |difference| %.2e, average above %.4f, directional above %.4f\n", toSlabNormal,
			toSlabAverage, toSlabDirectional);

		std::printf("\nFit error table (max over w = 0.25, 0.5, 0.75; L1 against the enumerated paths, albedo against the unfitted form):\n\n");
		std::printf("| Fixture | Exercises | Budget | Plan | Albedo error | Albedo gain | BSDF L1 | Filtered L1 | Fold with top roughness: albedo, L1 |\n|---|---|---|---|---|---|---|---|---|\n");
		for (const TableRow& r : table) {
			std::printf("| %s | %s | %s | %s | %.3f | %+.3f | %.3f | %.3f | %s |\n", r.fixture.c_str(), r.pair.c_str(), r.budget.c_str(), r.plan.c_str(),
				r.albedo.absolute, r.albedo.gain, r.l1, r.filtered, r.hasFold ? Fmt("%.3f, %.3f", r.albedoTop.absolute, r.l1Top).c_str() : "");
		}
		std::printf("\nContinuity (largest response step over 32 steps of w, then within the worst interval cut in 16; endpoint gaps at w = 1e-6 from each branch):\n\n");
		std::printf("| Case | Plan | Largest step (32) | Largest piece of it (16) | Gap at 0 | Gap at 1 | Generic plan's gap at 0 |\n|---|---|---|---|---|---|---|\n");
		for (const ContinuityRow& r : continuity) {
			std::printf("| %s | %s | %.4f | %.4f | %.1e | %.1e | %.3f |\n", r.fixture.c_str(), r.plan.c_str(), r.step, r.subStep, r.gap0, r.gap1, r.genericGap0);
		}
		std::printf("\nHeuristic against every plan (BSDF L1, max over w = 0.25, 0.75):\n\n");
		std::printf("| Fixture | Budget | Plans | Heuristic | Best | Worst | Best plan |\n|---|---|---|---|---|---|---|\n");
		for (const RegretRow& r : regret) {
			std::printf("| %s | %s | %zu | %.3f | %.3f | %.3f | %s |\n", r.fixture.c_str(), r.budget.c_str(), r.plans, r.heuristic, r.best, r.worst,
				r.bestPlan.c_str());
		}
		const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		std::printf("\nSlabFitTests passed (%.1f s; merge directional excess %.4f)\n", seconds, worstExcess);
		return 0;
	} catch (const std::exception& e) {
		std::fprintf(stderr, "SlabFitTests FAILED: %s\n", e.what());
		return 1;
	}
}
