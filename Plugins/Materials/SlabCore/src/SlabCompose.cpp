#include "SlabCore/SlabCompose.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabTables.h"

namespace slab {

	namespace {

		// The fuzz kinds read only the fuzz table: built once from OpenPBR's data (BuildFuzzTable), the rest left empty.
		const SlabTables& FuzzTables() {
			static const SlabTables tables = [] {
				SlabTables t;
				t.fuzz = BuildFuzzTable(t.fuzzRoughnessCount, t.fuzzMuCount);
				return t;
			}();
			return tables;
		}

		FuzzParameters FuzzOf(const SlabParameters& p) { return { Clamp01(p.diffuseAlbedo), std::clamp(p.roughness, 0.0, 1.0) }; }

		// The tables kind closures evaluate with here: the fuzz table alone. A registered kind that reads the GGX tables gets
		// empty ones from the composer (its own generic tests use the full tables).
		const SlabTables& KindTables() { return FuzzTables(); }

		Vec3 PowVec(Vec3 base, double exponent) {
			const auto p = [&](double b) { return std::pow(std::clamp(b, 0.0, 1.0), exponent); };
			return { p(base.x), p(base.y), p(base.z) };
		}

		double Mean(Vec3 v) { return (v.x + v.y + v.z) * (1.0 / 3.0); }

		// A medium slab's transmittance at normal incidence through `thickness` meters; an opaque slab transmits nothing.
		Vec3 MediumTransmittance(const SlabParameters& p, double thickness) {
			if (!p.hasMedium) {
				return Splat(0.0);
			}
			if (thickness <= 0.0) {
				return Splat(1.0);
			}
			return PowVec(p.mediumTransmittance, thickness / (std::max)(p.mediumDistance, 1.0e-12));
		}

		// Layer(Weight(X, w), Weight(Y, w)) with one weight value: exactly Weight(Layer(X, Y), w).
		struct CorrelatedLayer {
			NodeId top = kInvalidId;
			NodeId bottom = kInvalidId;
			ValueId weight = kInvalidId;
		};

		bool MatchCorrelatedLayer(const SlabGraph& graph, const SurfaceNode& node, CorrelatedLayer& out) {
			if (node.kind != NodeKind::Layer) {
				return false;
			}
			const SurfaceNode& top = graph.nodes[node.a];
			const SurfaceNode& bottom = graph.nodes[node.b];
			if (top.kind != NodeKind::Weight || bottom.kind != NodeKind::Weight || top.weight == kInvalidId || top.weight != bottom.weight) {
				return false;
			}
			out = { top.a, bottom.a, top.weight };
			return true;
		}

		class Composer {
		public:
			Composer(const SlabGraph& graph, const TexelSampler& sampler) : m_graph(graph), m_sampler(sampler) {
				m_slabs.reserve(graph.slabs.size());
				for (uint32_t i = 0; i < graph.slabs.size(); ++i) {
					m_slabs.push_back(ResolveSlabParameters(graph, i, sampler));
				}
			}

			double Weight(ValueId id) const {
				return id == kInvalidId ? 1.0 : std::clamp(EvaluateValue(m_graph, id, m_sampler)[0], 0.0, 1.0);
			}

			double Thickness(ValueId id) const {
				return id == kInvalidId ? 0.0 : (std::max)(EvaluateValue(m_graph, id, m_sampler)[0], 0.0);
			}

			const SlabParameters& Slab(uint32_t index) const { return m_slabs[index]; }

			CoverageStatistics Statistics(NodeId id, double thickness) const {
				const SurfaceNode& n = m_graph.nodes[id];
				switch (n.kind) {
				case NodeKind::Slab:
					if (m_slabs[n.slab].kind == ClosureKind::Fuzz) {
						const SurfaceCover fuzz = MakeFuzzCover(FuzzOf(m_slabs[n.slab]), 1.0);
						return { 1.0, KindOf(fuzz).Transmission(FuzzTables(), fuzz, 1.0) };
					}
					return { 1.0, MediumTransmittance(m_slabs[n.slab], thickness) };
				case NodeKind::Mix: {
					const double m = Weight(n.weight);
					const CoverageStatistics a = Statistics(n.a, thickness);
					const CoverageStatistics b = Statistics(n.b, thickness);
					return { (1.0 - m) * a.coverage + m * b.coverage, a.occupied * (1.0 - m) + b.occupied * m };
				}
				case NodeKind::Weight: {
					const double w = Weight(n.weight);
					const CoverageStatistics a = Statistics(n.a, thickness);
					return { w * a.coverage, a.occupied * w };
				}
				case NodeKind::Layer: {
					CorrelatedLayer correlated;
					if (MatchCorrelatedLayer(m_graph, n, correlated)) {
						const double w = Weight(correlated.weight);
						const CoverageStatistics layered = LayerStatistics(correlated.top, correlated.bottom, Thickness(n.thickness), thickness);
						return { w * layered.coverage, layered.occupied * w };
					}
					return LayerStatistics(n.a, n.b, Thickness(n.thickness), thickness);
				}
				}
				return {};
			}

			// Accumulates the area-weighted interface of a top: its slabs, and for a layered top only that layer's top.
			void AccumulateInterface(NodeId id, double weight, SlabParameters& sum, double& total) const {
				if (weight <= 0.0) {
					return;
				}
				const SurfaceNode& n = m_graph.nodes[id];
				switch (n.kind) {
				case NodeKind::Slab: {
					const SlabParameters& p = m_slabs[n.slab];
					sum.f0 += p.f0 * weight;
					sum.f90 += p.f90 * weight;
					sum.roughness += p.roughness * weight;
					total += weight;
					break;
				}
				case NodeKind::Mix: {
					const double m = Weight(n.weight);
					AccumulateInterface(n.a, weight * (1.0 - m), sum, total);
					AccumulateInterface(n.b, weight * m, sum, total);
					break;
				}
				case NodeKind::Weight:
					AccumulateInterface(n.a, weight * Weight(n.weight), sum, total);
					break;
				case NodeKind::Layer: {
					CorrelatedLayer correlated;
					if (MatchCorrelatedLayer(m_graph, n, correlated)) {
						AccumulateInterface(correlated.top, weight * Weight(correlated.weight), sum, total);
					} else {
						AccumulateInterface(n.a, weight, sum, total);
					}
					break;
				}
				}
			}

			CoverSummary MakeCover(NodeId layer, NodeId top, double layerThickness, double weight) const {
				CoverSummary cover;
				cover.node = layer;
				cover.weight = weight;
				cover.instance = m_nextInstance++;
				const CoverageStatistics statistics = Statistics(top, layerThickness);
				cover.coverage = statistics.coverage;
				cover.transmittance = statistics.Transmittance();
				// A fuzz top (validation: W?(fuzz), one slab) is a Fuzz cover with the fuzz's own parameters.
				const NodeId topSlab = m_graph.nodes[top].kind == NodeKind::Weight ? m_graph.nodes[top].a : top;
				if (m_graph.nodes[topSlab].kind == NodeKind::Slab && m_slabs[m_graph.nodes[topSlab].slab].kind == ClosureKind::Fuzz) {
					const SlabParameters& fuzz = m_slabs[m_graph.nodes[topSlab].slab];
					cover.kind = CoverKind::Fuzz;
					cover.transmittance = Splat(1.0);
					cover.top.kind = ClosureKind::Fuzz;
					cover.top.diffuseAlbedo = fuzz.diffuseAlbedo;
					cover.top.roughness = fuzz.roughness;
					cover.top.f0 = Splat(0.0);
					cover.top.f90 = Splat(0.0);
					return cover;
				}
				// A one-slab top of a registered closure kind with its own cover role: that kind's cover (ClosureKindModel::MakeCover).
				if (m_graph.nodes[topSlab].kind == NodeKind::Slab) {
					const SlabParameters& slab = m_slabs[m_graph.nodes[topSlab].slab];
					if (IsRegisteredKindId(static_cast<uint32_t>(slab.kind)) && KindOf(slab.kind).CoverModel() != nullptr) {
						CoverSummary own = SummaryOfCover(MakeClosureCover(slab, layerThickness, cover.coverage));
						own.node = cover.node;
						own.weight = cover.weight;
						own.instance = cover.instance;
						return own;
					}
				}
				SlabParameters sum;
				sum.f0 = Splat(0.0);
				sum.f90 = Splat(0.0);
				sum.roughness = 0.0;
				double total = 0.0;
				AccumulateInterface(top, 1.0, sum, total);
				SlabParameters interface;
				interface.diffuseAlbedo = Splat(0.0);
				if (total > 0.0) {
					interface.f0 = sum.f0 * (1.0 / total);
					interface.f90 = sum.f90 * (1.0 / total);
					interface.roughness = sum.roughness / total;
				} else {
					interface.f0 = Splat(0.0);
					interface.f90 = Splat(0.0);
				}
				cover.top = interface;
				return cover;
			}

			void Emit(NodeId id, double weight, double thickness, std::vector<CoverSummary>& covers, std::vector<ContextClosure>& out) const {
				if (weight <= 0.0) {
					return;
				}
				const SurfaceNode& n = m_graph.nodes[id];
				switch (n.kind) {
				case NodeKind::Slab: {
					ContextClosure closure;
					closure.slab = n.slab;
					closure.leaf = id;
					closure.parameters = m_slabs[n.slab];
					if (closure.parameters.hasMedium) {
						closure.parameters.diffuseAlbedo = Splat(0.0);
					}
					if (closure.parameters.kind == ClosureKind::Fuzz) {
						closure.parameters.emission = Splat(0.0);
					}
					closure.weight = weight;
					closure.covers = covers;
					out.push_back(std::move(closure));
					break;
				}
				case NodeKind::Mix: {
					const double m = Weight(n.weight);
					Emit(n.a, weight * (1.0 - m), thickness, covers, out);
					Emit(n.b, weight * m, thickness, covers, out);
					break;
				}
				case NodeKind::Weight:
					Emit(n.a, weight * Weight(n.weight), thickness, covers, out);
					break;
				case NodeKind::Layer: {
					NodeId top = n.a;
					NodeId bottom = n.b;
					CorrelatedLayer correlated;
					if (MatchCorrelatedLayer(m_graph, n, correlated)) {
						weight *= Weight(correlated.weight);
						top = correlated.top;
						bottom = correlated.bottom;
						if (weight <= 0.0) {
							return;
						}
					}
					const double layerThickness = Thickness(n.thickness);
					Emit(top, weight, layerThickness, covers, out);
					covers.push_back(MakeCover(id, top, layerThickness, weight));
					Emit(bottom, weight, thickness, covers, out);
					covers.pop_back();
					break;
				}
				}
			}

		private:
			CoverageStatistics LayerStatistics(NodeId top, NodeId bottom, double layerThickness, double outerThickness) const {
				const CoverageStatistics t = Statistics(top, layerThickness);
				const CoverageStatistics b = Statistics(bottom, outerThickness);
				CoverageStatistics result;
				result.coverage = t.coverage + b.coverage * (1.0 - t.coverage);
				result.occupied = t.occupied * (1.0 - b.coverage) + b.occupied * (1.0 - t.coverage) + t.occupied * b.occupied;
				return result;
			}

			const SlabGraph& m_graph;
			const TexelSampler& m_sampler;
			std::vector<SlabParameters> m_slabs;
			mutable uint32_t m_nextInstance = 0;
		};

		struct PathState {
			bool present = false;
			Vec3 transmittance = Splat(1.0);
		};

	} // namespace

	ComposedSurface ComposeSurface(const SlabGraph& graph, const TexelSampler& sampler) {
		ComposedSurface surface;
		if (graph.root >= graph.nodes.size()) {
			return surface;
		}
		const Composer composer(graph, sampler);
		surface.root = composer.Statistics(graph.root, 0.0);
		std::vector<CoverSummary> covers;
		composer.Emit(graph.root, 1.0, 0.0, covers, surface.closures);
		return surface;
	}

	CoverageStatistics ComposeStatistics(const SlabGraph& graph, NodeId node, const TexelSampler& sampler) {
		if (node >= graph.nodes.size()) {
			return {};
		}
		return Composer(graph, sampler).Statistics(node, 0.0);
	}

	double F0ToIor(double f0) {
		const double s = std::sqrt(std::clamp(f0, 0.0, 0.998));
		return (1.0 + s) / (1.0 - s);
	}

	double RefractedCosine(double mu, double ior) {
		const double m = std::clamp(mu, 0.0, 1.0);
		const double sin2 = (1.0 - m * m) / (ior * ior);
		return std::sqrt((std::max)(0.0, 1.0 - sin2));
	}

	CoverSummary SummaryOfCover(const SurfaceCover& c) {
		CoverSummary cover;
		cover.kind = c.kind;
		cover.coverage = c.coverage;
		cover.weight = c.weight;
		if (c.kind == CoverKind::Fuzz) {
			const FuzzParameters p = FuzzCoverParameters(c);
			cover.transmittance = Splat(1.0);
			cover.top.kind = ClosureKind::Fuzz;
			cover.top.diffuseAlbedo = p.color;
			cover.top.roughness = p.roughness;
			cover.top.f0 = Splat(0.0);
			cover.top.f90 = Splat(0.0);
			return cover;
		}
		if (c.kind == CoverKind::Dielectric) {
			const DielectricCoverParameters p = DielectricCoverParametersOf(c);
			cover.transmittance = p.transmittance;
			SlabParameters interface;
			interface.diffuseAlbedo = Splat(0.0);
			interface.f0 = p.f0;
			interface.f90 = p.f90;
			interface.roughness = p.roughness;
			cover.top = interface;
			return cover;
		}
		cover.kindPayload = c.payload;
		cover.transmittance = Splat(1.0);
		return cover;
	}

	const SlabTables& KindReferenceTables() {
		static const SlabTables tables = BuildSlabTables();
		return tables;
	}

	namespace {
		bool IsRegisteredCover(const CoverSummary& c) { return c.kind != CoverKind::Dielectric && c.kind != CoverKind::Fuzz; }
		SurfaceCover RegisteredCover(const CoverSummary& c) {
			SurfaceCover cover;
			cover.kind = c.kind;
			cover.payload = c.kindPayload;
			cover.coverage = c.coverage;
			cover.weight = c.weight;
			return cover;
		}
	} // namespace

	CoverModel::CoverModel(const CoverSummary& cover) : m_cover(cover), m_interface(cover.top), m_ior(F0ToIor(Mean(cover.top.f0))) {
	}

	Vec3 CoverModel::Transmission(double mu) const {
		if (IsRegisteredCover(m_cover)) {
			const SurfaceCover c = RegisteredCover(m_cover);
			return KindOf(c).Transmission(KindReferenceTables(), c, mu);
		}
		if (m_cover.kind == CoverKind::Fuzz) {
			const SurfaceCover fuzz = MakeFuzzCover(FuzzOf(m_cover.top), m_cover.coverage);
			return KindOf(fuzz).Transmission(FuzzTables(), fuzz, mu);
		}
		const double m = std::clamp(mu, 1.0e-6, 1.0);
		const Vec3 reflected = m_interface.SpecularDirectionalAlbedo(m);
		const Vec3 entering = Clamp01(Splat(1.0) - reflected);
		const double inside = (std::max)(RefractedCosine(m, m_ior), 1.0e-6);
		return entering * PowVec(m_cover.transmittance, 1.0 / inside);
	}

	CoverScale CoverInterreflection(Vec3 coverAverageAlbedo, double ior, Vec3 transmittance, Vec3 belowDiffuse, Vec3 belowSpecular) {
		const double inverseEta2 = 1.0 / (std::max)(ior * ior, 1.0);
		const auto channel = [&](double e, double t, double ad, double as, double& gd, double& gs, double& ge) {
			e = std::clamp(e, 0.0, 1.0);
			ad = std::clamp(ad, 0.0, 1.0);
			as = std::clamp(as, 0.0, 1.0);
			const double t4 = std::pow(std::clamp(t, 0.0, 1.0), 4.0);
			const double kd = 1.0 - (1.0 - e) * inverseEta2;
			const double r = (std::min)((ad * kd + as * e) * t4, kCoverMaxReturn);
			const double escape = ad * (1.0 - kd) + as * (1.0 - e);
			const double later = r * escape / (1.0 - r);
			const double toDiffuse = ad / (ad + kCoverDiffuseRoute);
			gd = inverseEta2 * (1.0 + toDiffuse * later / (std::max)(ad * (1.0 - kd), 1.0e-12));
			gs = 1.0 + (1.0 - toDiffuse) * later / (std::max)(as * (1.0 - e), 1.0e-12);
			ge = inverseEta2 * (1.0 + kd * t4 * escape / ((1.0 - r) * (std::max)(1.0 - kd, 1.0e-12)));
		};
		CoverScale scale;
		channel(coverAverageAlbedo.x, transmittance.x, belowDiffuse.x, belowSpecular.x, scale.diffuse.x, scale.specular.x, scale.emission.x);
		channel(coverAverageAlbedo.y, transmittance.y, belowDiffuse.y, belowSpecular.y, scale.diffuse.y, scale.specular.y, scale.emission.y);
		channel(coverAverageAlbedo.z, transmittance.z, belowDiffuse.z, belowSpecular.z, scale.diffuse.z, scale.specular.z, scale.emission.z);
		return scale;
	}

	LobeValues AverageLobeAlbedo(const SlabParameters& p, Vec3 specularAverage) {
		const double fonAverage = FonAverageAlbedo(std::clamp(p.diffuseRoughness, 0.0, 1.0));
		const Vec3 rho = Clamp01(p.diffuseAlbedo);
		// EON's albedo rho E_FON + rho_ms (1 - E_FON), averaged: E_FON averages to its closed form.
		const Vec3 multiple = rho * rho * fonAverage / (Splat(1.0) - rho * (1.0 - fonAverage));
		LobeValues a;
		a.specular = Clamp01(specularAverage);
		a.diffuse = (rho * fonAverage + multiple * (1.0 - fonAverage)) * (Splat(1.0) - a.specular);
		return a;
	}

	Vec3 CoverModel::MeanRoundTrip() const {
		if (IsRegisteredCover(m_cover)) {
			const SurfaceCover c = RegisteredCover(m_cover);
			return KindOf(c).MeanRoundTrip(KindReferenceTables(), c);
		}
		if (m_cover.kind == CoverKind::Fuzz) {
			const SurfaceCover fuzz = MakeFuzzCover(FuzzOf(m_cover.top), m_cover.coverage);
			return KindOf(fuzz).MeanRoundTrip(FuzzTables(), fuzz);
		}
		const Vec3 t2 = Clamp01(m_cover.transmittance) * Clamp01(m_cover.transmittance);
		const Vec3 crossing = (Splat(1.0) - Clamp01(AverageAlbedo())) * t2;
		return crossing * crossing;
	}

	CoverScale CoverModel::Interreflection(Vec3 belowDiffuse, Vec3 belowSpecular) const {
		if (IsRegisteredCover(m_cover)) {
			const SurfaceCover c = RegisteredCover(m_cover);
			return KindOf(c).Interreflection(KindReferenceTables(), c, belowDiffuse, belowSpecular);
		}
		if (m_cover.kind == CoverKind::Fuzz) {
			const SurfaceCover fuzz = MakeFuzzCover(FuzzOf(m_cover.top), m_cover.coverage);
			return KindOf(fuzz).Interreflection(FuzzTables(), fuzz, belowDiffuse, belowSpecular);
		}
		return CoverInterreflection(AverageAlbedo(), m_ior, m_cover.transmittance, belowDiffuse, belowSpecular);
	}

	Vec3 CoverModel::Transfer(double muL, double muV) const {
		return Splat(1.0 - m_cover.coverage) + Transmission(muL) * Transmission(muV) * m_cover.coverage;
	}

	Vec3 CoverModel::ViewThroughput(double muV) const {
		return Splat(1.0 - m_cover.coverage) + Transmission(muV) * m_cover.coverage;
	}

	SurfaceReference::SurfaceReference(ComposedSurface surface) : m_surface(std::move(surface)) {
		m_models.reserve(m_surface.closures.size());
		m_covers.reserve(m_surface.closures.size());
		for (const ContextClosure& closure : m_surface.closures) {
			m_models.emplace_back(closure.parameters);
			std::vector<CoverModel> covers;
			covers.reserve(closure.covers.size());
			for (const CoverSummary& cover : closure.covers) {
				covers.emplace_back(cover);
			}
			m_covers.push_back(std::move(covers));
		}
		// Each cover's interreflection from the closures beneath it (CoverInterreflection), deeper covers' mean round trip
		// applied to what lies under them.
		std::map<uint32_t, LobeValues> below;
		for (size_t i = 0; i < m_surface.closures.size(); ++i) {
			const ContextClosure& closure = m_surface.closures[i];
			LobeValues albedo;
			if (IsKindClosure(i)) {
				const SurfaceClosure fuzz = KindClosure(i);
				const SurfaceResponse average = KindOf(fuzz).AverageAlbedo(KindTables(), fuzz);
				albedo = { average.diffuse, average.specular };
			} else {
				albedo = AverageLobeAlbedo(closure.parameters, m_models[i].SpecularAverageAlbedo());
			}
			for (size_t k = 0; k < closure.covers.size(); ++k) {
				Vec3 deeper = Splat(closure.weight / (std::max)(closure.covers[k].weight, 1.0e-300));
				for (size_t j = k + 1; j < closure.covers.size(); ++j) {
					const CoverModel& d = m_covers[i][j];
					deeper = deeper * (Splat(1.0 - d.Summary().coverage) + d.MeanRoundTrip() * d.Summary().coverage);
				}
				LobeValues& sum = below[closure.covers[k].instance];
				sum.diffuse += albedo.diffuse * deeper;
				sum.specular += albedo.specular * deeper;
			}
		}
		m_scales.reserve(m_surface.closures.size());
		for (size_t i = 0; i < m_surface.closures.size(); ++i) {
			std::vector<CoverScale> scales;
			for (const CoverModel& cover : m_covers[i]) {
				const LobeValues& sum = below.at(cover.Summary().instance);
				scales.push_back(cover.Interreflection(sum.diffuse, sum.specular));
			}
			m_scales.push_back(std::move(scales));
		}
	}

	SurfaceClosure SurfaceReference::KindClosure(size_t closure) const {
		const SlabParameters& p = m_surface.closures[closure].parameters;
		if (p.kind == ClosureKind::Fuzz) {
			return MakeFuzzClosure(FuzzOf(p));
		}
		// A registered closure kind: its closure from the Slab closure of the same parameters and its record, as storage builds
		// a registered closure (slabRegisteredKinds.hlsli SlabRegisteredClosureKindFromBase).
		return KindOf(p.kind).FromBase(MakeSlabClosure(p), p.kindRecord);
	}

	LobeValues SurfaceReference::ClosureTransfer(size_t closure, double muL, double muV) const {
		LobeValues transfer{ Splat(m_surface.closures[closure].weight), Splat(m_surface.closures[closure].weight) };
		for (size_t k = 0; k < m_covers[closure].size(); ++k) {
			const CoverModel& cover = m_covers[closure][k];
			const CoverScale& g = m_scales[closure][k];
			const double c = cover.Summary().coverage;
			const Vec3 through = cover.Transmission(muL) * cover.Transmission(muV) * c;
			transfer.diffuse = transfer.diffuse * (Splat(1.0 - c) + through * g.diffuse);
			transfer.specular = transfer.specular * (Splat(1.0 - c) + through * g.specular);
		}
		return transfer;
	}

	Vec3 SurfaceReference::EvaluateClosure(size_t closure, Vec3 l, Vec3 v) const {
		if (l.z <= 0.0 || v.z <= 0.0) {
			return {};
		}
		const LobeValues transfer = ClosureTransfer(closure, l.z, v.z);
		if (IsKindClosure(closure)) {
			const SurfaceClosure fuzz = KindClosure(closure);
			const SurfaceResponse f = KindOf(fuzz).EvaluateLocal(KindTables(), fuzz, l, v);
			return transfer.specular * f.specular + transfer.diffuse * f.diffuse;
		}
		return transfer.specular * m_models[closure].EvaluateSpecular(l, v) + transfer.diffuse * m_models[closure].EvaluateDiffuse(l, v);
	}

	Vec3 SurfaceReference::Evaluate(Vec3 l, Vec3 v) const {
		Vec3 sum;
		for (size_t i = 0; i < m_models.size(); ++i) {
			sum += EvaluateClosure(i, l, v);
		}
		return sum;
	}

	Vec3 SurfaceReference::Emission(Vec3 v) const {
		Vec3 sum;
		if (v.z <= 0.0) {
			return sum;
		}
		for (size_t i = 0; i < m_surface.closures.size(); ++i) {
			Vec3 throughput = Splat(m_surface.closures[i].weight);
			for (size_t k = 0; k < m_covers[i].size(); ++k) {
				const CoverModel& cover = m_covers[i][k];
				const double c = cover.Summary().coverage;
				throughput = throughput * (Splat(1.0 - c) + cover.Transmission(v.z) * m_scales[i][k].emission * c);
			}
			sum += throughput * m_surface.closures[i].parameters.emission;
		}
		return sum;
	}

	Vec3 SurfaceReference::DirectionalAlbedo(Vec3 v, uint32_t gridSize) const {
		Vec3 sum;
		for (size_t i = 0; i < m_models.size(); ++i) {
			if (IsKindClosure(i)) {
				// The kind's own sampler per lobe, each lobe's channel weighted by its transfer.
				const SurfaceClosure fuzz = KindClosure(i);
				const ClosureKindModel& kind = KindOf(fuzz);
				for (uint32_t lobe = 0; lobe < kLobesPerClosure; ++lobe) {
					if (!kind.LobeEligible(fuzz, lobe)) {
						continue;
					}
					Vec3 lobeSum;
					for (uint32_t a = 0; a < gridSize; ++a) {
						for (uint32_t b = 0; b < gridSize; ++b) {
							const Vec3 l = kind.SampleLocal(KindTables(), fuzz, v, (a + 0.5) / gridSize, (b + 0.5) / gridSize, lobe);
							const double pdf = kind.PdfLocal(KindTables(), fuzz, l, v, lobe);
							if (l.z <= 0.0 || !(pdf > 0.0)) {
								continue;
							}
							const SurfaceResponse f = kind.EvaluateLocal(KindTables(), fuzz, l, v);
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

	bool EnumerateCoverageStatistics(const SlabGraph& graph, const TexelSampler& sampler, CoverageStatistics& result, uint32_t maxVariables) {
		result = {};
		if (graph.root >= graph.nodes.size()) {
			return true;
		}
		const Composer composer(graph, sampler);
		std::map<ValueId, uint32_t> variables;
		std::vector<double> probabilities;
		const auto collect = [&](auto&& self, NodeId id) -> void {
			const SurfaceNode& n = graph.nodes[id];
			if ((n.kind == NodeKind::Mix || n.kind == NodeKind::Weight) && !variables.contains(n.weight)) {
				variables.emplace(n.weight, static_cast<uint32_t>(probabilities.size()));
				probabilities.push_back(composer.Weight(n.weight));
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
			const auto path = [&](auto&& self, NodeId id, double thickness) -> PathState {
				const SurfaceNode& n = graph.nodes[id];
				switch (n.kind) {
				case NodeKind::Slab:
					return { true, MediumTransmittance(composer.Slab(n.slab), thickness) };
				case NodeKind::Mix:
					return self(self, isSet(n.weight) ? n.b : n.a, thickness);
				case NodeKind::Weight:
					return isSet(n.weight) ? self(self, n.a, thickness) : PathState{};
				case NodeKind::Layer: {
					const PathState top = self(self, n.a, composer.Thickness(n.thickness));
					const PathState bottom = self(self, n.b, thickness);
					PathState state;
					state.present = top.present || bottom.present;
					state.transmittance = (top.present ? top.transmittance : Splat(1.0)) * (bottom.present ? bottom.transmittance : Splat(1.0));
					return state;
				}
				}
				return {};
			};
			const PathState state = path(path, graph.root, 0.0);
			if (state.present) {
				result.coverage += probability;
				result.occupied += state.transmittance * probability;
			}
		}
		return true;
	}

} // namespace slab
