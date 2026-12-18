#pragma once

// The shared closure lighting API (docs/material/Slab_Implementation_Plan.md P4.0): what every lighting path asks of an
// evaluated slab surface. The GPU twin is shaders/Include/slab/slabSurface.hlsli, formula for formula; both read the same
// GPU-sized directional-albedo tables (SlabTables.h), so SlabSurfaceGpuTests compares them at float32 precision, and
// SlabSurfaceTests checks this model against quadrature.
//
// An evaluated surface is what a pixel stores after composition (P3.5): closures, each of a closure kind (SlabKinds.h; the
// slab BSDF is the Slab kind) with its own shading normal and area weight, optionally under a cover of a cover kind. A cover is a Layer's top summarised as one interface (SlabCompose.h
// CoverSummary) with its own normal; the closures below it see the per-light transfer, per lobe, the product over the covers
// above them (a cover names the one above it when Layers nest: a fuzz over a coat),
//     transfer(L, V) = (1 - C) + C tau(n_c . L) tau(n_c . V) g,   tau(mu) = (1 - E_c(mu)) T(1)^(1 / mu_inside)
// g the cover's interreflection (SlabCompose.h CoverInterreflection: 1 / eta^2 and the internal-reflection series for the
// diffuse, the series for the specular) from the closures beneath it, by their area within the cover's Layer (weight) and
// through the mean round trip of any covers between (MeanRoundTrip).
// The cover's kind supplies tau and g (the Dielectric kind's are above). The cover's own reflection is a separate closure
// (weight C, no diffuse). A one-closure surface with no cover is the
// legacy surface (P4.1 builds it from FragmentInfo).
//
// The API (world-space unit directions, L and V pointing away from the surface):
//   Evaluate(L, V)          f(L, V) cos: each closure's BSDF times its own n . L, split diffuse/specular for denoisers; for L below
//                           a closure's horizon its transmission lobe times abs(n . L) in the transmission channel (OP10.4).
//   DirectionalAlbedo(V)    the cosine-weighted hemispherical integral of Evaluate, approximated in closed form for guides
//                           and DLSS-RR's albedos (the approximations are listed at the function; SlabSurfaceTests bounds them).
//   Sample(V, u)            a direction from the lobe mixture: lobe k chosen with probability p_k (its albedo's luminance,
//                           floored), then the closure kind's sampler for that lobe in the closure's frame.
//   Pdf(L, V)               the full mixture marginal sum_k p_k pdf_k(L), never the chosen lobe's alone.
//   Emission(V)             the emission under its cover's view throughput.
//   MakeGuide(V) / GuideImportance(guide, L, V)
//                           the stochastic importance proxy: sum over closures of the diffuse albedo times n . L / pi plus
//                           the specular albedo times the lobe's shape without Fresnel, D G2 / (4 mu_v Ess), so every
//                           contributing closure has support and the proxy integrates to the surface's total albedo.

#include <array>
#include <cstdint>
#include <vector>

#include "SlabCore/SlabKinds.h"

namespace slab {

	// slabSurface.hlsli's capacities.
	inline constexpr uint32_t kSurfaceMaxClosures = 3;
	inline constexpr uint32_t kSurfaceMaxCovers = 2;

	struct EvaluatedSurface {
		std::vector<SurfaceClosure> closures;
		std::vector<SurfaceCover> covers;
		// At most kMaxExtensionsPerClosure per closure; Evaluate applies each extension, by its interface, to its closure's specular
		// (S' = 1 + strength (S - 1)).
		std::vector<SurfaceExtension> extensions;
		Vec3 emission;
		int emissionCover = kSurfaceNoCover;
	};

	struct SurfaceSample {
		Vec3 l;
		double pdf = 0.0;  // the mixture marginal at l
		Vec3 value;        // Evaluate(l, V).Total() / pdf; zero when the sample is invalid
		uint32_t lobe = 0; // kLobesPerClosure i + kSpecularLobe, kDiffuseLobe or kTransmissionLobe: closure i's lobe
		bool valid = false;
	};

	struct SurfaceGuideClosure {
		Vec3 normal;
		double roughness = 0.0;
		Vec3 diffuse;  // directional albedos at V, weight and cover included
		Vec3 specular;
		double inverseEss = 1.0; // 1 / Ess(mu_v): normalizes the specular shape D G2 / (4 mu_v) to integrate to 1
		double transmission = 0.0; // OP10.5: the transmission albedo's luminance at V, view-side throughput included (Lambert below)
	};

	struct SurfaceGuide {
		std::vector<SurfaceGuideClosure> closures;
	};

	// The surface's lobe-selection floor: a lobe's probability is at least this fraction of the largest lobe's, so a lobe
	// whose albedo approximation is low still gets samples (PathBsdfContext floors its lobes the same way).
	inline constexpr double kSurfaceLobeFloor = 0.02;
	// A Frame lobe's isotropic share in its specular sampler (SlabSurfaceModel::SpecularMixture; MATERIALS_SAMPLING_MIXTURE_*).
	inline constexpr double kSurfaceSpecularMixtureMin = 0.1;
	inline constexpr double kSurfaceSpecularMixtureMax = 0.5;

	// The stratified points (a 3 x 3 grid) at which DirectionalAlbedo averages the covers' transfer over each lobe below them,
	// weighted by each sample's f cos / pdf. Four unweighted points left a metal under a coat 2% bright at grazing views and
	// under a fuzz and a coat 4%; the weighted grid is within 1% (SlabSurfaceTests AlbedoAndFurnace).
	inline constexpr std::array<std::array<double, 2>, 9> kSurfaceAlbedoTransferPoints{ { { 1.0 / 6.0, 1.0 / 6.0 }, { 0.5, 1.0 / 6.0 }, { 5.0 / 6.0, 1.0 / 6.0 },
		{ 1.0 / 6.0, 0.5 }, { 0.5, 0.5 }, { 5.0 / 6.0, 0.5 }, { 1.0 / 6.0, 5.0 / 6.0 }, { 0.5, 5.0 / 6.0 }, { 5.0 / 6.0, 5.0 / 6.0 } } };

	class SlabSurfaceModel {
	public:
		SlabSurfaceModel(const SlabTables& tables, EvaluatedSurface surface);

		SurfaceResponse Evaluate(Vec3 l, Vec3 v) const;
		SurfaceResponse DirectionalAlbedo(Vec3 v) const;
		// u in [0, 1)^3: u.z picks the lobe, u.x and u.y sample it.
		SurfaceSample Sample(Vec3 v, Vec3 u) const;
		double Pdf(Vec3 l, Vec3 v) const;
		Vec3 Emission(Vec3 v) const;
		SurfaceGuide MakeGuide(Vec3 v) const;
		static double GuideImportance(const SurfaceGuide& guide, Vec3 l, Vec3 v);

		// The lobe probabilities Sample and Pdf use, kLobesPerClosure per closure (specular, diffuse, transmission); zero for a closure
		// V cannot see and for a lobe its kind calls ineligible (transmission only for a kind that Transmits()).
		std::vector<double> LobeProbabilities(Vec3 v) const;
		// tau(mu) of a cover, its interreflection g, and the transfer a closure sees per lobe.
		Vec3 CoverTransmission(const SurfaceCover& cover, double mu) const;
		const CoverScale& CoverInterreflectionOf(size_t cover) const { return m_coverScales[cover]; }
		SurfaceResponse ClosureTransfer(const SurfaceClosure& closure, Vec3 l, Vec3 v) const;
		// The transfer DirectionalAlbedo and MakeGuide apply to each lobe: weight times the mean, over the lobe's four directions
		// at kSurfaceAlbedoTransferPoints weighted by f cos / pdf, of the product over its covers of ((1 - C) + C tau(V) tau(L) g).
		SurfaceResponse AlbedoThroughput(const SurfaceClosure& closure, Vec3 v) const;
		// The transfer of a closure's transmission (OP10.4): its weight times, over its covers, (1 - C) + C tau(V): light from beneath
		// leaves through the covers above it once.
		Vec3 TransmissionThroughput(const SurfaceClosure& closure, Vec3 v) const;
		// Closure i with its Fresnel and Frame extensions baked by each kind's Bake, in order (a Slab closure; others as they are):
		// where Evaluate takes such a closure's compensation lobe and diffuse from, and what Sample and Pdf sample.
		SurfaceClosure BakedClosure(size_t i) const;
		// Closure i's specular lobe as its Frame extension shapes it (OP10.1; surfaceLighting.hlsli MaterialsLightingClosureLobe):
		// the turned frame and the GGX alphas along its t and b (LobeAlphas at the extension's strength). False, with the closure's
		// frame and alpha, without one; Sample and Pdf then take the kind's specular sampler.
		bool SpecularLobe(size_t i, LocalFrame& frame, std::array<double, 2>& alphas) const;
		// A Slab closure's specular density as Sample draws it (OP10.1): bounded spherical caps of SpecularLobe's lobe, mixed for
		// a Frame lobe with the baked (RMS) isotropic lobe at SpecularMixture's share, which covers the compensation lobe the
		// narrow axis of an anisotropic one misses.
		double SpecularPdf(size_t i, Vec3 l, Vec3 v) const;
		// That share: 1 - Ess of the baked roughness at the view, clamped to [kSurfaceSpecularMixtureMin, ...Max]; 0 without a
		// Frame extension.
		double SpecularMixture(size_t i, Vec3 v) const;
		// Closure i's albedo at muV as the lobe choice takes it (surfaceLighting.hlsli MaterialsLightingImageAlbedo): the baked
		// closure's, with a Slab closure's single-scattering albedo from its own F0 and F90 times its Fresnel extensions' factors
		// filtered over the lobe (FilteredFresnelFactor).
		SurfaceResponse LobeAlbedo(size_t i, double muV) const;

		const EvaluatedSurface& Surface() const { return m_surface; }
		const SlabTables& Tables() const { return m_tables; }

	private:
		const SlabTables& m_tables;
		EvaluatedSurface m_surface;
		std::vector<CoverScale> m_coverScales;
	};

	// The building blocks, shared with the tests. Local frame: the closure's normal on +z.
	struct LocalFrame {
		Vec3 t, b, n;
		Vec3 ToLocal(Vec3 d) const { return { Dot(d, t), Dot(d, b), Dot(d, n) }; }
		Vec3 ToWorld(Vec3 d) const { return t * d.x + b * d.y + n * d.z; }
	};
	LocalFrame MakeLocalFrame(Vec3 n); // Duff et al. 2017, as slabSurface.hlsli

	// Each cover's interreflection: its kind's, from the closures beneath it by their kinds' average albedos.
	std::vector<CoverScale> ResolveCoverInterreflection(const SlabTables& tables, const EvaluatedSurface& surface);

} // namespace slab
