#include "SlabCore/SlabSurface.h"

#include <algorithm>
#include <cmath>

#include "SlabKindMath.h"

namespace slab {

	using namespace detail;

	LocalFrame MakeLocalFrame(Vec3 n) {
		const double sign = n.z >= 0.0 ? 1.0 : -1.0;
		const double a = -1.0 / (sign + n.z);
		const double b = n.x * n.y * a;
		LocalFrame f;
		f.t = { 1.0 + sign * n.x * n.x * a, sign * b, -sign * n.x };
		f.b = { b, sign + n.y * n.y * a, -n.y };
		f.n = n;
		return f;
	}

	std::vector<CoverScale> ResolveCoverInterreflection(const SlabTables& t, const EvaluatedSurface& surface) {
		// Every cover above a closure sees it by its area within that cover's Layer, through the mean round trip of the
		// covers between them (SlabCompose's deeper covers), without their interreflection.
		std::vector<LobeValues> below(surface.covers.size());
		for (const SurfaceClosure& closure : surface.closures) {
			const SurfaceResponse a = KindOf(closure).AverageAlbedo(t, closure);
			Vec3 deeper = Splat(1.0);
			for (int k = closure.cover; k != kSurfaceNoCover; k = surface.covers[size_t(k)].parent) {
				const SurfaceCover& c = surface.covers[size_t(k)];
				const Vec3 share = deeper * (closure.weight / (std::max)(c.weight, 1.0e-30));
				below[size_t(k)].diffuse += a.diffuse * share;
				below[size_t(k)].specular += a.specular * share;
				deeper = deeper * (Splat(1.0 - c.coverage) + KindOf(c).MeanRoundTrip(t, c) * c.coverage);
			}
		}
		std::vector<CoverScale> scales;
		for (size_t i = 0; i < surface.covers.size(); ++i) {
			const SurfaceCover& c = surface.covers[i];
			scales.push_back(KindOf(c).Interreflection(t, c, below[i].diffuse, below[i].specular));
		}
		return scales;
	}

	namespace {
		// Each Slab closure with its Interior extensions' diffuse transmission folded in (OP10.5, FoldDiffuseTransmission), before
		// anything reads its albedos: the covers' interreflection sees the reflected share alone. surfaceLighting.hlsli's
		// MaterialsLightingPrepare and slabSurface.hlsli's SlabSurfaceResolveCovers do the same.
		EvaluatedSurface FoldInteriors(EvaluatedSurface s) {
			for (size_t i = 0; i < s.closures.size(); ++i) {
				double weight = 0.0, specularWeight = 0.0, dispersion = 0.0;
				Vec3 albedo, specular;
				bool volume = false;
				for (const SurfaceExtension& e : s.extensions) {
					if (e.closure != i || KindOf(e).Interface() != ExtensionInterface::Interior) continue;
					const SurfaceInterior m = ScaledInterior(e);
					weight += m.diffuseTransmissionWeight;
					albedo += m.diffuseTransmission;
					specularWeight += m.specularTransmissionWeight;
					specular += m.specularTransmission;
					dispersion = (std::max)(dispersion, m.dispersion);
					volume = volume || m.hasVolume;
				}
				// OP10.9: specular transmission, thick with a volume; it takes the place of diffuse transmission (W228).
				s.closures[i] = specularWeight > 0.0 || MaxComponent(specular) > 0.0
					? FoldSpecularTransmission(s.closures[i], specularWeight, specular, !volume, dispersion)
					: FoldDiffuseTransmission(s.closures[i], weight, albedo);
			}
			return s;
		}
	}

	SlabSurfaceModel::SlabSurfaceModel(const SlabTables& tables, EvaluatedSurface surface)
		: m_tables(tables), m_surface(FoldInteriors(std::move(surface))), m_coverScales(ResolveCoverInterreflection(tables, m_surface)) {
	}

	Vec3 SlabSurfaceModel::CoverTransmission(const SurfaceCover& cover, double mu) const {
		return KindOf(cover).Transmission(m_tables, cover, mu);
	}

	SurfaceResponse SlabSurfaceModel::ClosureTransfer(const SurfaceClosure& closure, Vec3 l, Vec3 v) const {
		SurfaceResponse transfer{ Splat(closure.weight), Splat(closure.weight) };
		for (int k = closure.cover; k != kSurfaceNoCover; k = m_surface.covers[size_t(k)].parent) {
			const SurfaceCover& c = m_surface.covers[size_t(k)];
			const CoverScale& g = m_coverScales[size_t(k)];
			const Vec3 through = CoverTransmission(c, Dot(c.normal, l)) * CoverTransmission(c, Dot(c.normal, v)) * c.coverage;
			transfer.diffuse = transfer.diffuse * (Splat(1.0 - c.coverage) + through * g.diffuse);
			transfer.specular = transfer.specular * (Splat(1.0 - c.coverage) + through * g.specular);
		}
		return transfer;
	}

	Vec3 SlabSurfaceModel::TransmissionThroughput(const SurfaceClosure& closure, Vec3 v) const {
		Vec3 through = Splat(closure.weight);
		for (int k = closure.cover; k != kSurfaceNoCover; k = m_surface.covers[size_t(k)].parent) {
			const SurfaceCover& c = m_surface.covers[size_t(k)];
			through = through * (Splat(1.0 - c.coverage) + CoverTransmission(c, Dot(c.normal, v)) * c.coverage);
		}
		return through;
	}

	SurfaceResponse SlabSurfaceModel::AlbedoThroughput(const SurfaceClosure& closure, Vec3 v) const {
		SurfaceResponse through{ Splat(closure.weight), Splat(closure.weight) };
		if (closure.cover == kSurfaceNoCover) return through;
		// The transfer with its light half, tau(L), averaged over each lobe at fixed stratified directions of the kind's own
		// sampler (kSurfaceAlbedoTransferPoints): the product over the covers at each direction, weighted by that sample's
		// estimate of the lobe's albedo, f cos / pdf, so the mean is the albedo-weighted one the integral takes.
		const ClosureKindModel& kind = KindOf(closure);
		const LocalFrame frame = MakeLocalFrame(closure.normal);
		const Vec3 vl = frame.ToLocal(v);
		const auto chain = [&](Vec3 l, bool diffuse) {
			Vec3 product = Splat(1.0);
			for (int k = closure.cover; k != kSurfaceNoCover; k = m_surface.covers[size_t(k)].parent) {
				const SurfaceCover& c = m_surface.covers[size_t(k)];
				const CoverScale& g = m_coverScales[size_t(k)];
				const Vec3 tau = CoverTransmission(c, Dot(c.normal, l)) * CoverTransmission(c, Dot(c.normal, v)) * c.coverage;
				product = product * (Splat(1.0 - c.coverage) + tau * (diffuse ? g.diffuse : g.specular));
			}
			return product;
		};
		const auto average = [&](uint32_t lobe) {
			Vec3 sum, weights, plain;
			for (const auto& u : kSurfaceAlbedoTransferPoints) {
				const Vec3 ll = kind.SampleLocal(m_tables, closure, vl, u[0], u[1], lobe);
				const Vec3 product = chain(frame.ToWorld(ll), lobe == kDiffuseLobe);
				const double pdf = kind.PdfLocal(m_tables, closure, ll, vl, lobe);
				Vec3 weight;
				if (ll.z > 0.0 && pdf > 0.0) {
					const SurfaceResponse f = kind.EvaluateLocal(m_tables, closure, ll, vl);
					weight = (lobe == kDiffuseLobe ? f.diffuse : f.specular) * (ll.z / pdf);
				}
				sum += product * weight;
				weights += weight;
				plain += product;
			}
			// A lobe no sample sees (it reflects nothing there) takes the plain mean.
			Vec3 mean;
			for (int i = 0; i < 3; ++i) mean[i] = weights[i] > 0.0 ? sum[i] / weights[i] : plain[i] / double(kSurfaceAlbedoTransferPoints.size());
			return mean;
		};
		through.specular = through.specular * average(kSpecularLobe);
		through.diffuse = through.diffuse * average(kDiffuseLobe);
		return through;
	}

	SurfaceResponse SlabSurfaceModel::Evaluate(Vec3 l, Vec3 v) const {
		SurfaceResponse sum;
		for (size_t i = 0; i < m_surface.closures.size(); ++i) {
			const SurfaceClosure& closure = m_surface.closures[i];
			// A Frame extension turns the closure's frame before anything reads directions in it (OP9.5b).
			LocalFrame frame = MakeLocalFrame(closure.normal);
			for (const SurfaceExtension& e : m_surface.extensions) {
				if (e.closure == i && KindOf(e).Interface() == ExtensionInterface::Frame) frame = KindOf(e).TangentFrame(e, frame);
			}
			const Vec3 ll = frame.ToLocal(l), vl = frame.ToLocal(v);
			if (vl.z <= 0.0) continue;
			if (ll.z <= 0.0) {
				// Below the closure's horizon: its transmission lobe (OP10.4), the light leaving through the covers above it toward V.
				// No extension modulates it.
				if (ll.z < 0.0 && KindOf(closure).Transmits()) {
					const SurfaceResponse r = KindOf(closure).EvaluateLocal(m_tables, closure, ll, vl);
					sum.transmission += r.transmission * TransmissionThroughput(closure, v) * (-ll.z);
				}
				continue;
			}
			Vec3 factor = Splat(1.0);
			bool typed = false;
			for (const SurfaceExtension& e : m_surface.extensions) {
				// An Interior extension describes the medium beneath, not the reflection (OP10.4).
				if (e.closure != i || KindOf(e).Interface() == ExtensionInterface::Interior) continue;
				// Each interface's factor on the specular, 1 + strength (S - 1) (slabSurface.hlsli, surfaceLighting.hlsli).
				const ClosureShape shape = KindOf(closure).Shape(m_tables, closure);
				const double alpha = shape.roughness * shape.roughness;
				const Vec3 h = Normalize(ll + vl);
				Vec3 m;
				switch (KindOf(e).Interface()) {
				case ExtensionInterface::Fresnel: {
					const Vec3 f90 = closure.kind == ClosureKind::Slab ? Vec3{ closure.payload[8], closure.payload[9], closure.payload[10] } : Splat(1.0);
					m = KindOf(e).FresnelFactor(e, shape.specularColor, f90, std::clamp(Dot(ll, h), 0.0, 1.0));
					break;
				}
				case ExtensionInterface::Frame: m = Splat(KindOf(e).FrameModulation(e, alpha, ll, vl)); break;
				default: m = Splat(KindOf(e).Modulation(e, alpha, h, frame)); break;
				}
				factor = factor * (Splat(1.0) + (m - Splat(1.0)) * e.strength);
				typed = typed || KindOf(e).Interface() != ExtensionInterface::Distribution;
			}
			SurfaceResponse r;
			if (typed && closure.kind == ClosureKind::Slab) {
				// A Fresnel or Frame extension (slabClosureSlab.hlsli SlabClosureSlabEvaluateExtended): the factor on the
				// single-scattering lobe only; the compensation lobe and the diffuse are the baked closure's, so they follow the
				// modified lobe's albedo.
				const SlabParameters lobe = SlabClosureParameters(closure);
				const SlabParameters p = SlabClosureParameters(BakedClosure(i));
				const double alpha = Alpha(m_tables, lobe.roughness);
				const Vec3 h = Normalize(ll + vl);
				const double g2 = 1.0 / (1.0 + Lambda(alpha, ll.z) + Lambda(alpha, vl.z));
				const Vec3 single = Schlick(Clamp01(lobe.f0), Clamp01(lobe.f90), Dot(ll, h)) * (GgxDLocal(alpha, h) * g2 / (4.0 * ll.z * vl.z));
				const GgxAlbedoTerms ggxL = LookupGgx(m_tables, p.roughness, ll.z), ggxV = LookupGgx(m_tables, p.roughness, vl.z);
				const GgxAlbedoTerms ggxAverage = LookupGgxAverage(m_tables, p.roughness);
				const Vec3 multiple = MultipleScatteringFresnel(Clamp01(p.f0), Clamp01(p.f90), ggxAverage) * MultipleScatteringShape(ggxL, ggxV, ggxAverage);
				r.specular = single * factor + multiple;
				r.diffuse = KindOf(closure).EvaluateLocal(m_tables, BakedClosure(i), ll, vl).diffuse;
			} else {
				r = KindOf(closure).EvaluateLocal(m_tables, closure, ll, vl);
				r.specular = r.specular * factor;
			}
			const SurfaceResponse transfer = ClosureTransfer(closure, l, v);
			sum.diffuse += r.diffuse * transfer.diffuse * ll.z;
			sum.specular += r.specular * transfer.specular * ll.z;
		}
		return sum;
	}

	SurfaceClosure SlabSurfaceModel::BakedClosure(size_t i) const {
		const SurfaceClosure& closure = m_surface.closures[i];
		if (closure.kind != ClosureKind::Slab) return closure;
		SlabParameters p = SlabClosureParameters(closure);
		bool baked = false;
		for (const SurfaceExtension& e : m_surface.extensions) {
			const ExtensionInterface face = KindOf(e).Interface();
			if (e.closure != i || face == ExtensionInterface::Distribution || face == ExtensionInterface::Interior) continue;
			p = KindOf(e).Bake(e, e.strength, p);
			baked = true;
		}
		if (!baked) return closure;
		SurfaceClosure result = closure;
		result.payload = MakeSlabClosure(p, closure.normal, closure.weight, closure.cover).payload;
		result.payload[11] = closure.payload[11]; // its diffuse transmission (OP10.5)
		return result;
	}

	namespace {
		// A Fresnel extension's factor filtered over the reflected lobe's spread of l . h (surfaceLighting.hlsli
		// MaterialsLightingFilteredFresnelFactor): at the mirror direction and at half vectors tilted by atan(alpha) in and across
		// the plane of incidence, weights 1/3, 1/6, 1/6 and 1/3.
		Vec3 FilteredFresnelFactor(const SurfaceExtension& e, Vec3 f0, Vec3 f90, double muV, double alpha) {
			const ExtensionKindModel& kind = KindOf(e);
			const double thetaV = std::acos(std::clamp(muV, 0.0, 1.0)), thetaS = std::atan(alpha);
			const auto at = [&](double mu) { return kind.FresnelFactor(e, f0, f90, std::clamp(mu, 0.0, 1.0)); };
			return at(muV) * (1.0 / 3.0) + at(std::cos(thetaV - thetaS)) * (1.0 / 6.0) + at(std::cos(thetaV + thetaS)) * (1.0 / 6.0)
				+ at(muV * std::cos(thetaS)) * (1.0 / 3.0);
		}
	} // namespace

	Vec3 ExtensionKindModel::ImageFactor(const SurfaceExtension& e, Vec3 f0, Vec3 f90, double muV, double roughness) const {
		return FilteredFresnelFactor(e, f0, f90, muV, PerceptualRoughnessToAlpha(roughness));
	}

	bool SlabSurfaceModel::SpecularLobe(size_t i, LocalFrame& frame, std::array<double, 2>& alphas) const {
		const SurfaceClosure& closure = m_surface.closures[i];
		frame = MakeLocalFrame(closure.normal);
		const ClosureShape shape = KindOf(closure).Shape(m_tables, closure);
		const double alpha = shape.roughness * shape.roughness;
		alphas = { alpha, alpha };
		if (closure.kind != ClosureKind::Slab) return false;
		bool shaped = false;
		for (const SurfaceExtension& e : m_surface.extensions) {
			if (e.closure != i || KindOf(e).Interface() != ExtensionInterface::Frame) continue;
			frame = KindOf(e).TangentFrame(e, frame);
			const std::array<double, 2> a = KindOf(e).LobeAlphas(e, alpha);
			const double s = std::clamp(e.strength, 0.0, 1.0);
			alphas = { alpha + s * (a[0] - alpha), alpha + s * (a[1] - alpha) };
			shaped = true;
		}
		return shaped;
	}

	double SlabSurfaceModel::SpecularMixture(size_t i, Vec3 v) const {
		LocalFrame frame;
		std::array<double, 2> alphas{};
		if (!SpecularLobe(i, frame, alphas)) return 0.0;
		const SurfaceClosure baked = BakedClosure(i);
		const double ess = LookupGgx(m_tables, SlabClosureParameters(baked).roughness, Dot(baked.normal, v)).Ess();
		return std::clamp(1.0 - ess, kSurfaceSpecularMixtureMin, kSurfaceSpecularMixtureMax);
	}

	double SlabSurfaceModel::SpecularPdf(size_t i, Vec3 l, Vec3 v) const {
		const SurfaceClosure baked = BakedClosure(i);
		LocalFrame lobeFrame;
		std::array<double, 2> alphas{};
		SpecularLobe(i, lobeFrame, alphas);
		const double anisotropic = GgxBoundedReflectionPdf(alphas[0], alphas[1], lobeFrame.ToLocal(l), lobeFrame.ToLocal(v));
		const double share = SpecularMixture(i, v);
		if (!(share > 0.0)) return anisotropic;
		const LocalFrame frame = MakeLocalFrame(baked.normal);
		const double alpha = Alpha(m_tables, SlabClosureParameters(baked).roughness);
		return (1.0 - share) * anisotropic + share * GgxBoundedReflectionPdf(alpha, alpha, frame.ToLocal(l), frame.ToLocal(v));
	}

	SurfaceResponse SlabSurfaceModel::LobeAlbedo(size_t i, double muV) const {
		const SurfaceClosure baked = BakedClosure(i);
		SurfaceResponse a = KindOf(baked).Albedo(m_tables, baked, muV);
		const SurfaceClosure& closure = m_surface.closures[i];
		if (closure.kind != ClosureKind::Slab || muV <= 0.0) return a;
		const SlabParameters own = SlabClosureParameters(closure);
		const SlabParameters p = SlabClosureParameters(baked);
		const double alpha = Alpha(m_tables, p.roughness);
		Vec3 factor = Splat(1.0);
		bool fresnel = false;
		for (const SurfaceExtension& e : m_surface.extensions) {
			if (e.closure != i || KindOf(e).Interface() != ExtensionInterface::Fresnel) continue;
			factor = factor * (Splat(1.0) + (FilteredFresnelFactor(e, own.f0, own.f90, muV, alpha) - Splat(1.0)) * e.strength);
			fresnel = true;
		}
		if (!fresnel) return a;
		const GgxAlbedoTerms ggx = LookupGgx(m_tables, p.roughness, muV);
		const GgxAlbedoTerms average = LookupGgxAverage(m_tables, p.roughness);
		a.specular = (own.f0 * ggx.a + own.f90 * ggx.b) * factor
			+ MultipleScatteringFresnel(p.f0, p.f90, average) * (std::max)(1.0 - ggx.Ess(), 0.0);
		return a;
	}

	SurfaceResponse SlabSurfaceModel::DirectionalAlbedo(Vec3 v) const {
		SurfaceResponse sum;
		for (const SurfaceClosure& closure : m_surface.closures) {
			const double muV = Dot(closure.normal, v);
			if (muV <= 0.0) continue;
			const SurfaceResponse a = KindOf(closure).Albedo(m_tables, closure, muV);
			const SurfaceResponse through = AlbedoThroughput(closure, v);
			sum.diffuse += a.diffuse * through.diffuse;
			sum.specular += a.specular * through.specular;
			if (KindOf(closure).Transmits()) sum.transmission += a.transmission * TransmissionThroughput(closure, v);
		}
		return sum;
	}

	std::vector<double> SlabSurfaceModel::LobeProbabilities(Vec3 v) const {
		std::vector<double> p(kLobesPerClosure * m_surface.closures.size(), 0.0);
		std::vector<bool> eligible(p.size(), false);
		double largest = 0.0;
		for (size_t i = 0; i < m_surface.closures.size(); ++i) {
			const SurfaceClosure closure = BakedClosure(i);
			const double muV = Dot(closure.normal, v);
			if (muV <= 0.0 || closure.weight <= 0.0) continue;
			const ClosureKindModel& kind = KindOf(closure);
			const SurfaceResponse a = LobeAlbedo(i, muV);
			const size_t specular = kLobesPerClosure * i + kSpecularLobe, diffuse = kLobesPerClosure * i + kDiffuseLobe;
			const size_t transmission = kLobesPerClosure * i + kTransmissionLobe;
			eligible[specular] = kind.LobeEligible(closure, kSpecularLobe);
			eligible[diffuse] = kind.LobeEligible(closure, kDiffuseLobe);
			eligible[transmission] = kind.Transmits() && kind.LobeEligible(closure, kTransmissionLobe);
			p[specular] = eligible[specular] ? closure.weight * Luminance(a.specular) : 0.0;
			p[diffuse] = eligible[diffuse] ? closure.weight * Luminance(a.diffuse) : 0.0;
			p[transmission] = eligible[transmission] ? closure.weight * Luminance(a.transmission) : 0.0;
			largest = (std::max)({ largest, p[specular], p[diffuse], p[transmission] });
		}
		double total = 0.0;
		for (size_t k = 0; k < p.size(); ++k) {
			if (eligible[k]) p[k] = (std::max)(p[k], kSurfaceLobeFloor * largest);
			total += p[k];
		}
		if (total <= 0.0) return std::vector<double>(p.size(), 0.0);
		for (double& value : p) value /= total;
		return p;
	}

	double SlabSurfaceModel::Pdf(Vec3 l, Vec3 v) const {
		const std::vector<double> p = LobeProbabilities(v);
		double pdf = 0.0;
		for (size_t i = 0; i < m_surface.closures.size(); ++i) {
			const SurfaceClosure closure = BakedClosure(i);
			const ClosureKindModel& kind = KindOf(closure);
			const LocalFrame frame = MakeLocalFrame(closure.normal);
			const Vec3 ll = frame.ToLocal(l), vl = frame.ToLocal(v);
			// A Slab closure's specular: bounded spherical caps of its lobe (SpecularPdf); the kind's SampleLocal stays Heitz's,
			// AlbedoThroughput's quadrature (OP10.1).
			const bool shaped = closure.kind == ClosureKind::Slab;
			for (uint32_t lobe = 0; lobe < kLobesPerClosure; ++lobe) {
				const double pk = p[kLobesPerClosure * i + lobe];
				if (!(pk > 0.0)) continue;
				if (lobe == kSpecularLobe && shaped) {
					pdf += pk * SpecularPdf(i, l, v);
				} else {
					pdf += pk * kind.PdfLocal(m_tables, closure, ll, vl, lobe);
				}
			}
		}
		return pdf;
	}

	SurfaceSample SlabSurfaceModel::Sample(Vec3 v, Vec3 u) const {
		SurfaceSample s;
		const std::vector<double> p = LobeProbabilities(v);
		double cumulative = 0.0;
		size_t lobe = p.size();
		for (size_t k = 0; k < p.size(); ++k) {
			cumulative += p[k];
			if (p[k] > 0.0 && u.z < cumulative) { lobe = k; break; }
		}
		// Where u.z falls inside the chosen lobe's interval: it picks the Frame mixture's part (SpecularMixture).
		const double within = lobe < p.size() ? std::clamp((u.z - (cumulative - p[lobe])) / p[lobe], 0.0, 1.0) : 1.0;
		if (lobe == p.size()) {
			// u.z rounded past the last boundary: the last lobe with probability.
			for (size_t k = p.size(); k-- > 0;) if (p[k] > 0.0) { lobe = k; break; }
			if (lobe == p.size()) return s;
		}
		const SurfaceClosure closure = BakedClosure(lobe / kLobesPerClosure);
		LocalFrame lobeFrame;
		std::array<double, 2> alphas{};
		SpecularLobe(lobe / kLobesPerClosure, lobeFrame, alphas);
		if (lobe % kLobesPerClosure == kSpecularLobe && closure.kind == ClosureKind::Slab) {
			if (within < SpecularMixture(lobe / kLobesPerClosure, v)) {
				// The isotropic part of a Frame lobe's mixture: the baked (RMS) lobe in the closure's own frame.
				lobeFrame = MakeLocalFrame(closure.normal);
				const double alpha = Alpha(m_tables, SlabClosureParameters(closure).roughness);
				alphas = { alpha, alpha };
			}
			const Vec3 vl = lobeFrame.ToLocal(v);
			const Vec3 h = SampleGgxVisibleNormalBounded(vl, alphas[0], alphas[1], u.x, u.y);
			s.l = Normalize(lobeFrame.ToWorld(h * (2.0 * Dot(vl, h)) - vl));
		} else {
			const LocalFrame frame = MakeLocalFrame(closure.normal);
			const Vec3 ll = KindOf(closure).SampleLocal(m_tables, closure, frame.ToLocal(v), u.x, u.y, uint32_t(lobe % kLobesPerClosure));
			s.l = Normalize(frame.ToWorld(ll));
		}
		s.lobe = uint32_t(lobe);
		s.pdf = Pdf(s.l, v);
		s.valid = s.pdf > 0.0;
		if (s.valid) s.value = Evaluate(s.l, v).Total() * (1.0 / s.pdf);
		return s;
	}

	Vec3 SlabSurfaceModel::Emission(Vec3 v) const {
		Vec3 e = m_surface.emission;
		for (int k = m_surface.emissionCover; k != kSurfaceNoCover; k = m_surface.covers[size_t(k)].parent) {
			const SurfaceCover& c = m_surface.covers[size_t(k)];
			e = e * (Splat(1.0 - c.coverage) + CoverTransmission(c, Dot(c.normal, v)) * m_coverScales[size_t(k)].emission * c.coverage);
		}
		return e;
	}

	SurfaceGuide SlabSurfaceModel::MakeGuide(Vec3 v) const {
		SurfaceGuide guide;
		for (const SurfaceClosure& closure : m_surface.closures) {
			const ClosureKindModel& kind = KindOf(closure);
			SurfaceGuideClosure g;
			g.normal = closure.normal;
			g.roughness = kind.Shape(m_tables, closure).roughness;
			const double muV = Dot(closure.normal, v);
			if (muV > 0.0) {
				const SurfaceResponse a = kind.Albedo(m_tables, closure, muV);
				const SurfaceResponse through = AlbedoThroughput(closure, v);
				g.diffuse = a.diffuse * through.diffuse;
				g.specular = a.specular * through.specular;
				g.inverseEss = kind.GuideInverseEss(m_tables, closure, muV);
				if (kind.Transmits()) g.transmission = Luminance(a.transmission * TransmissionThroughput(closure, v));
			}
			guide.closures.push_back(g);
		}
		return guide;
	}

	double SlabSurfaceModel::GuideImportance(const SurfaceGuide& guide, Vec3 l, Vec3 v) {
		double importance = 0.0;
		for (const SurfaceGuideClosure& g : guide.closures) {
			const LocalFrame frame = MakeLocalFrame(g.normal);
			const Vec3 ll = frame.ToLocal(l), vl = frame.ToLocal(v);
			if (vl.z <= 0.0) continue;
			// Below the horizon, the transmission lobe's Lambert (OP10.5).
			if (ll.z < 0.0) importance += g.transmission * -ll.z * kInvPi;
			if (ll.z <= 0.0) continue;
			const double alpha = g.roughness * g.roughness;
			const Vec3 h = Normalize(ll + vl);
			const double shape = GgxDLocal(alpha, h) / (1.0 + Lambda(alpha, ll.z) + Lambda(alpha, vl.z)) / (4.0 * vl.z);
			importance += Luminance(g.diffuse) * ll.z * kInvPi + Luminance(g.specular) * shape * g.inverseEss;
		}
		return importance;
	}

} // namespace slab
