#pragma once

// Double-precision reference for one opaque slab (docs/material/Slab_Implementation_Plan.md P1.1). It is the oracle the
// GPU evaluator is tested against, so every directional-albedo term is integrated numerically here rather than fitted.
//
// The model, in a local frame with the shading normal on +z (mu = cos theta):
//
//   f(L, V) = f_spec(L, V) + f_diff(L, V)
//
//   f_spec  = D G2 F / (4 mu_l mu_v) + F_ms (1 - Ess(mu_l)) (1 - Ess(mu_v)) / (pi (1 - Ess_avg))
//             GGX D with alpha = r^2, height-correlated Smith G2, Schlick F with F0 and F90, and Kulla and Conty's reciprocal
//             multiple-scattering compensation [Kulla and Conty 2017]. Ess is the directional albedo of the single-scattering
//             lobe with F = 1, Ess_avg its cosine-weighted average, F_ms = F_avg^2 Ess_avg / (1 - F_avg (1 - Ess_avg)) with
//             F_avg = F0 + (F90 - F0) / 21 Schlick's cosine-weighted average.
//
//   f_diff  = EON(rho, sigma)(L, V) * (1 - Es(mu_l)) (1 - Es(mu_v)) / (1 - Es_avg)
//             Energy-preserving Oren-Nayar [OpenPBR's EON], albedo-scaled under the specular so the pair conserves energy
//             reciprocally [Kulla and Conty 2017]. Es is the specular directional albedo above (per channel) and Es_avg
//             its cosine-weighted hemispherical average.
//
// With rho = 1, sigma = 0 and F0, F90 <= 1, the white furnace is exactly 1 for every view and roughness. The structure
// matches BR's EvaluateOpenPBRBaseLayerDirectView, but with RGB F0 instead of an IOR-indexed dielectric table.

#include <cstdint>
#include <filesystem>
#include <functional>

#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabMath.h"

namespace slab {

	// BR's MIN_PERCEPTUAL_ROUGHNESS (shaders/Include/constants.hlsli).
	inline constexpr double kMinPerceptualRoughness = 0.06;

	inline double PerceptualRoughnessToAlpha(double perceptualRoughness) {
		const double r = std::clamp(perceptualRoughness, kMinPerceptualRoughness, 1.0);
		return r * r;
	}

	// Inputs of a single slab after value evaluation.
	struct SlabParameters {
		ClosureKind kind = ClosureKind::Slab; // a fuzz slab's colour is diffuseAlbedo, its fuzz roughness roughness
		KindWords kindRecord{}; // a registered kind's record (SlabDesc::kindRecord), RecordWords() of it used
		Vec3 diffuseAlbedo = Splat(0.8);
		Vec3 f0 = Splat(0.04);
		Vec3 f90 = Splat(1.0);
		double roughness = 0.5;        // perceptual
		double diffuseRoughness = 0.0; // EON sigma, [0, 1]
		Vec3 emission = Splat(0.0);
		// The medium (SlabDesc::mediumTransmittance): uncollided transmittance at normal incidence through mediumDistance
		// meters. Without one the slab is opaque.
		bool hasMedium = false;
		Vec3 mediumTransmittance = Splat(1.0);
		double mediumDistance = 1.0;
	};

	// Evaluates a slab's inputs to parameters with a CPU texel sampler (SlabGraph.h EvaluateValue).
	SlabParameters ResolveSlabParameters(const SlabGraph& graph, uint32_t slabIndex, const TexelSampler& sampler);

	// --- Microfacet terms (local frame) ---------------------------------------------------------------------------

	double GgxD(double alpha, double cosThetaH);
	double SmithLambda(double alpha, double cosTheta);
	double SmithG1(double alpha, double cosTheta);
	double SmithG2HeightCorrelated(double alpha, double cosL, double cosV);
	Vec3 SchlickFresnel(Vec3 f0, Vec3 f90, double cosTheta);

	// Heitz 2018 visible-normal sample for view V (local frame, V.z > 0), u in [0,1)^2. Returns the microfacet normal.
	Vec3 SampleGgxVisibleNormal(Vec3 v, double alpha, double u1, double u2);

	// --- Directional albedo by deterministic quadrature ------------------------------------------------------------

	// The GGX single-scattering lobe's directional albedo at mu split by Schlick's weights: E(F0, F90) = F0 * a + F90 * b,
	// so Ess (F = 1) = a + b.
	// c (OP10.2) is the F82 model's term, the albedo with F = vh (1 - vh)^6, vh = v . h (OpenPBR's eq. 67 subtracts b times it
	// for the split sum): GgxDirectionalAlbedoTermsDirect and the tables (SlabTables.h LookupGgx) carry it;
	// GgxDirectionalAlbedoTerms' cached per-alpha tables do not (zero).
	struct GgxAlbedoTerms {
		double a = 0.0;
		double b = 0.0;
		double c = 0.0;
		double Ess() const { return a + b; }
	};

	// Direct quadrature on a gridSize^2 stratified visible-normal grid.
	GgxAlbedoTerms GgxDirectionalAlbedoTermsDirect(double alpha, double mu, uint32_t gridSize = 128);

	// The same, read from a per-alpha table of direct quadratures at 1025 mu nodes (denser toward grazing), linearly
	// interpolated. The table is built on first use and shared; tests bound its interpolation error.
	GgxAlbedoTerms GgxDirectionalAlbedoTerms(double alpha, double mu);

	// Fujii Oren-Nayar single-scattering directional albedo for rho = 1 (EON's E_FON), by cosine-grid quadrature.
	double FonDirectionalAlbedoDirect(double sigma, double mu, uint32_t gridSize = 128);

	// Where the reference's GGX and FON tables are cached on disk (SlabReference.cpp). In order: SLAB_REFERENCE_CACHE ("off"
	// disables the cache), the host's provider, then %TEMP%/slab_reference_tables (tests and tools). A renderer installs a
	// provider under its cache root, so a shipping host never writes to %TEMP%. The provider is called per table build and
	// may return an empty path to disable the cache.
	void SetReferenceTableCacheProvider(std::function<std::filesystem::path()> provider);

	// The same through a per-sigma table, as for the GGX terms.
	double FonDirectionalAlbedo(double sigma, double mu);

	// Closed-form hemispherical average of E_FON (EON paper): A (1 + B sigma), A = 1 / (1 + (1/2 - 2/(3 pi)) sigma),
	// B = 2/3 - 28/(15 pi).
	double FonAverageAlbedo(double sigma);

	// BR's polynomial fit of E_FON (OpenPBRDirectionalAlbedoFONApprox in IBL.hlsli), for measuring its error.
	double FonDirectionalAlbedoApprox(double sigma, double mu);

	// --- The slab model ---------------------------------------------------------------------------------------------

	class SlabReferenceModel {
	public:
		explicit SlabReferenceModel(const SlabParameters& parameters);

		const SlabParameters& Parameters() const { return m_parameters; }
		double Alpha() const { return m_alpha; }

		// BRDF value (not multiplied by the cosine). Zero when either direction is below the horizon.
		Vec3 Evaluate(Vec3 l, Vec3 v) const;
		Vec3 EvaluateSpecular(Vec3 l, Vec3 v) const;
		// The specular's two parts: the single-scattering microfacet lobe and the compensation lobe.
		Vec3 EvaluateSpecularSingle(Vec3 l, Vec3 v) const;
		Vec3 EvaluateSpecularMultiple(Vec3 l, Vec3 v) const;
		Vec3 EvaluateDiffuse(Vec3 l, Vec3 v) const;

		// Closed-form (from the memoized terms) directional albedo of the compensated specular lobe at mu.
		Vec3 SpecularDirectionalAlbedo(double mu) const;
		Vec3 SpecularAverageAlbedo() const { return m_specularAverage; }
		// Ess_avg: the cosine-weighted average of the single-scattering lobe's albedo with F = 1.
		double GgxAverageAlbedo() const { return m_ggxAverage; }

		// Integral of f(L, V) cos(theta_L) over the hemisphere, computed generically from Evaluate with importance
		// sampling (visible normals for the specular's microfacet lobe, cosine for its compensation lobe and the diffuse). Independent of SpecularDirectionalAlbedo's
		// shortcut, so the two checking each other tests D, G and the sampling densities.
		Vec3 DirectionalAlbedo(Vec3 v, uint32_t gridSize = 192) const;
		// The same integral of f(L, V) w(L) cos(theta_L), for a per-light weight w (a covering layer's transfer).
		Vec3 DirectionalAlbedo(Vec3 v, const std::function<Vec3(Vec3)>& lightWeight, uint32_t gridSize = 192) const;
		// With separate weights for the specular and the diffuse lobe.
		Vec3 DirectionalAlbedo(Vec3 v, const std::function<Vec3(Vec3)>& specularWeight, const std::function<Vec3(Vec3)>& diffuseWeight,
			uint32_t gridSize = 192) const;

	private:
		Vec3 EonDiffuse(Vec3 l, Vec3 v) const;

		SlabParameters m_parameters;
		double m_alpha = 0.25;
		Vec3 m_specularAverage;
		double m_ggxAverage = 1.0; // Ess_avg
		Vec3 m_multipleFresnel;    // F_ms
		double m_fonAverage = 1.0;
	};

} // namespace slab
