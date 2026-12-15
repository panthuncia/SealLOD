#pragma once

// Composition of a slab surface: Mix, Weight and Layer evaluated literally (docs/material/Slab_Implementation_Plan.md §4.3,
// P2.1 and P2.2; Slab_Technical_Guide.md §3 and §4). This is the double-precision reference the GPU composer is tested
// against, so it favours clarity over speed: it walks the tree recursively, once per context a node appears in.
//
// Two passes, at one shading point (values already evaluated):
//
//   Statistics, bottom-up: each subtree's one-way straight-through coverage C and occupied transmission U = C T at normal
//   incidence (guide §3.1-3.4). Mix and Weight are linear; Layer assumes independent coverage,
//       C = C_t + C_b (1 - C_t),   U = U_t (1 - C_b) + (1 - C_t) U_b + U_t U_b,   so Q = 1 - C + U = Q_t Q_b.
//
//   Context, root to leaf: each slab becomes a closure with an area weight (the product of the Mix and Weight weights
//   above it) and the list of tops covering it. A cover keeps what lighting needs to recompute its transfer per light,
//   never a camera-only value (plan §4.3):
//       transfer(L, V) = (1 - C_t) + C_t tau_t(L) tau_t(V),   tau_t(w) = (1 - E_t(mu)) T_t(1)^(1 / mu_inside)
//   E_t is the top interface's compensated specular directional albedo (what it reflects is not transmitted; guide
//   §2.3), T_t(1) its media's transmittance through the layer's thickness, mu_inside the cosine refracted by the IOR
//   that the interface's mean F0 implies. Directions are not refracted for the lower BSDF, and the lower lobe is not
//   broadened (guide §2.6 roughness tracking is left out, plan P2.2; record any fit added later).
//
//   f(L, V) = sum_i weight_i * prod_covers [(1 - C_t) + C_t tau_t(L) tau_t(V) g_t] * f_i(L, V)
//   emission(V) = sum_i weight_i * prod_covers ((1 - C_t) + C_t tau_t(V) g_t,diffuse) * e_i
//
//   g_t is the cover's interreflection (CoverInterreflection, plan §4.3), split by lobe. Light that crossed the top and
//   was scattered by what lies below meets the top again from inside. Radiance leaving the denser medium is spread over
//   a wider solid angle: a diffuse lobe below keeps 1 / eta^2 of it, so its first pass escapes 1 - K_d with
//   K_d = 1 - (1 - E_avg) / eta^2, the rest reflecting back down (most of it by total internal reflection). A specular
//   lobe leaves at its mirror angle, inside the escape cone, and keeps its first pass whole (radiance compressed on
//   entering, spread on leaving), all but K_s = E_avg of it. What is trapped returns to the lower slabs, whose albedos
//   a_d (diffuse) and a_s (specular) scatter it again; each pass returns R and lets out e:
//       R = (a_d K_d + a_s K_s) T(1)^4,   e = a_d (1 - K_d) + a_s (1 - K_s),   later = R e / (1 - R)
//   The later passes leave diffusely whatever lobe scattered them (they light the slabs below from the whole
//   hemisphere), so their energy goes on the diffuse lobe:
//       g_diffuse = (1 + f later / (a_d (1 - K_d))) / eta^2,   g_specular = 1 + (1 - f) later / (a_s (1 - K_s))
//   with f = a_d / (a_d + kCoverDiffuseRoute), the specular lobe carrying them only where nothing below is diffuse (a
//   metal). Emission from below is diffuse: g_emission = (1 + K_d T(1)^4 e / ((1 - R)(1 - K_d))) / eta^2.
//   A white Lambertian base under a clear top then reflects what entered, and a dark one is darkened (OpenPBR's coat
//   darkening; Weidlich and Wilkie 2007). For a smooth top over a Lambertian base this is the exact series but for
//   Schlick's Fresnel and the absorbing path, taken as T(1)^2 per crossing (the mean path of diffuse light is twice the
//   thickness); SlabSurfaceTests bounds it against exact Fresnel, and SlabComposeTests' layered furnace the rest.
//   a_d and a_s are the lobes' cosine-weighted averages (AverageLobeAlbedo), the slabs below weighted by area within
//   the Layer and seen through any deeper covers' mean round trip ((1 - C) + C (1 - E_avg)^2 T(1)^4), without their own
//   interreflection. Lower lobes are still evaluated at unrefracted directions (above), which leaves a white base's
//   grazing albedo a few percent off 1.
//
// Fuzz slabs (SlabDesc::kind, P5b.1) are composed by their kinds (SlabKinds.h), as the lighting's SlabSurface composes
// them: a Layer whose top is W?(fuzz) is a Fuzz cover (tau(mu) = 1 - R(mu), its own interreflection and mean round trip),
// and the fuzz slab is a Fuzz closure (the sheen lobe), evaluated, averaged and sampled by its kind from the fuzz table.
// Its straight-through transmittance is tau(1).
//
// Choices the guide leaves open, made here:
//   - A Layer's thickness is the distance its top's media are crossed: a medium slab's T(1) is its mediumTransmittance
//     raised to thickness / mediumDistance. A medium slab under no Layer is crossed over zero distance (T = 1).
//   - A medium slab has no diffuse lobe (its medium absorbs, it does not scatter); an opaque slab transmits nothing.
//   - A top that is itself a mix is summarised as one interface: its slabs' F0, F90 and roughness averaged by area. This
//     is exact for a top with one slab and an approximation otherwise (guide §4.2 statistical aggregation).
//   - Correlated masks: Layer(Weight(X, w), Weight(Y, w)) with the same weight value is exactly Weight(Layer(X, Y), w)
//     and is composed that way. Other correlations (a weight shared between a top and a Mix below it, for example) are
//     composed as independent, which is wrong for them; EnumerateCoverageStatistics measures the error.

#include <array>
#include <cstdint>
#include <vector>

#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabMath.h"
#include "SlabCore/SlabReference.h"

namespace slab {

	// One-way straight-through statistics of a subtree at normal incidence (guide §3.1).
	struct CoverageStatistics {
		double coverage = 0.0; // C
		Vec3 occupied;         // U = C T
		Vec3 Throughput() const { return Splat(1.0 - coverage) + occupied; }
		Vec3 Transmittance() const { return coverage > 0.0 ? occupied * (1.0 / coverage) : Splat(0.0); }
	};

	// A covering top as the closures beneath it see it.
	struct CoverSummary {
		// Fuzz: top.diffuseAlbedo is the fuzz colour, roughness its roughness. A registered cover kind (a registered closure
		// kind's cover role, ids 16-31): kindPayload is its SurfaceCover payload, and its kind answers (CoverModel).
		CoverKind kind = CoverKind::Dielectric;
		double coverage = 0.0;         // C_t
		Vec3 transmittance;            // T_t(1), given the top is present
		SlabParameters top;            // the top's interface, area-averaged over its slabs (not "interface": a Windows macro)
		NodeId node = kInvalidId;      // the Layer this cover comes from
		double weight = 0.0;           // the Layer's area weight from the root: the closures beneath sum to at most this
		uint32_t instance = 0;         // distinct per Layer context, so closures under the same cover share its interreflection
		std::array<double, 12> kindPayload{};
	};

	// A cover's interreflection factors g (see above), for the closures beneath it.
	struct CoverScale {
		Vec3 diffuse = Splat(1.0);
		Vec3 specular = Splat(1.0);
		Vec3 emission = Splat(1.0);
	};
	// The bound on R, and the diffuse albedo below which the later passes move to the specular lobe.
	inline constexpr double kCoverMaxReturn = 0.999;
	inline constexpr double kCoverDiffuseRoute = 0.01;

	// g from the top's mean specular albedo E_avg, the IOR its F0 implies, T(1), and the hemispherical albedos below.
	CoverScale CoverInterreflection(Vec3 coverAverageAlbedo, double ior, Vec3 transmittance, Vec3 belowDiffuse, Vec3 belowSpecular);

	// A slab's lobes averaged over the hemisphere of views: a_s = E_avg (the compensated specular's cosine-weighted
	// average), a_d = EON's average albedo (1 - E_avg) (exact for a Lambertian diffuse under the reciprocal albedo scaling).
	struct LobeValues {
		Vec3 diffuse;
		Vec3 specular;
	};
	LobeValues AverageLobeAlbedo(const SlabParameters& p, Vec3 specularAverage);

	struct ContextClosure {
		uint32_t slab = kInvalidId;
		NodeId leaf = kInvalidId;
		SlabParameters parameters;         // a medium slab's diffuse albedo is zero here
		double weight = 0.0;               // area weight from the root
		std::vector<CoverSummary> covers;  // outermost first
	};

	struct ComposedSurface {
		std::vector<ContextClosure> closures;
		CoverageStatistics root;           // the root's coverage and throughput, for compositing over the background
	};

	// Both passes at one shading point. Closures whose weight is exactly zero are not emitted. The graph must be valid.
	ComposedSurface ComposeSurface(const SlabGraph& graph, const TexelSampler& sampler);

	// The bottom-up statistics of one node.
	CoverageStatistics ComposeStatistics(const SlabGraph& graph, NodeId node, const TexelSampler& sampler);

	// The IOR whose normal-incidence Fresnel is f0 (the inverse of ((n - 1) / (n + 1))^2), capped for f0 near 1.
	double F0ToIor(double f0);

	// The cosine inside a medium of relative IOR ior for an outside cosine mu (Snell); 1 when mu is 1.
	double RefractedCosine(double mu, double ior);

	// A cover as the reference's summary: a Dielectric cover's interface and T(1), a Fuzz cover's colour and roughness, any
	// other kind's payload. Coverage and weight are the cover's.
	struct SurfaceCover; // SlabKinds.h
	CoverSummary SummaryOfCover(const SurfaceCover& cover);
	// The tables a registered cover kind is evaluated with in the reference (CoverModel): BuildSlabTables' output, built once on
	// first use (SlabCore does not link the baked tables; built-in covers never need them; Materials_Cutover.md W82).
	struct SlabTables;
	const SlabTables& KindReferenceTables();

	// A cover with its interface model built once, for per-light evaluation.
	class CoverModel {
	public:
		explicit CoverModel(const CoverSummary& cover);

		// tau(w) for a direction with cosine mu outside the cover.
		Vec3 Transmission(double mu) const;
		// (1 - C) + C tau(L) tau(V).
		Vec3 Transfer(double muL, double muV) const;
		// (1 - C) + C tau(V): what emission from below keeps on its way out, before interreflection.
		Vec3 ViewThroughput(double muV) const;
		// E_avg, the interface's mean specular albedo.
		Vec3 AverageAlbedo() const { return m_interface.SpecularAverageAlbedo(); }
		// tau(L) tau(V) averaged over cosine-weighted directions, given the cover is present, without its interreflection:
		// what an outer cover sees of the closures beneath this one.
		Vec3 MeanRoundTrip() const;
		// g from the area-weighted average albedos beneath it.
		CoverScale Interreflection(Vec3 belowDiffuse, Vec3 belowSpecular) const;

		const CoverSummary& Summary() const { return m_cover; }
		double Ior() const { return m_ior; }

	private:
		CoverSummary m_cover;
		SlabReferenceModel m_interface;
		double m_ior = 1.5;
	};

	// The composed surface's BSDF, emission and directional albedo.
	struct SurfaceClosure; // SlabKinds.h

	class SurfaceReference {
	public:
		explicit SurfaceReference(ComposedSurface surface);

		// The BSDF value (not multiplied by the cosine).
		Vec3 Evaluate(Vec3 l, Vec3 v) const;
		// One closure's contribution to Evaluate, weight and covers included.
		Vec3 EvaluateClosure(size_t closure, Vec3 l, Vec3 v) const;
		Vec3 Emission(Vec3 v) const;
		// Integral of Evaluate(L, V) cos(theta_L) over the hemisphere, by each closure's importance sampling.
		Vec3 DirectionalAlbedo(Vec3 v, uint32_t gridSize = 128) const;

		const ComposedSurface& Surface() const { return m_surface; }

		// The transfer closure i sees, per lobe, interreflection included.
		LobeValues ClosureTransfer(size_t closure, double muL, double muV) const;
		// The interreflection of closure i's k-th cover (outermost first).
		const CoverScale& ClosureCoverScale(size_t closure, size_t cover) const { return m_scales[closure][cover]; }

	private:
		// Whether closure i is a kind's own closure rather than a Slab one (SlabReferenceModel): the Fuzz sheen, or a registered
		// closure kind (P5b.5), which KindClosure builds as the kind's model sees it.
		bool IsKindClosure(size_t closure) const { return m_surface.closures[closure].parameters.kind != ClosureKind::Slab; }
		SurfaceClosure KindClosure(size_t closure) const;

		ComposedSurface m_surface;
		std::vector<SlabReferenceModel> m_models;
		std::vector<std::vector<CoverModel>> m_covers;
		std::vector<std::vector<CoverScale>> m_scales; // per closure, per cover
	};

	// The enumerated-path reference for the straight-through statistics (plan P2.1): every distinct weight value read
	// by a reachable Mix or Weight is one independent Bernoulli variable (a Mix takes b when it is true), and every
	// assignment is enumerated with its probability. A value shared by two operators is one variable, so correlation is
	// exact here. Fails (returns false) past maxVariables.
	bool EnumerateCoverageStatistics(const SlabGraph& graph, const TexelSampler& sampler, CoverageStatistics& result, uint32_t maxVariables = 16);

} // namespace slab
