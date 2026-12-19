#pragma once

// The rough dielectric interface (OP10.9, Materials_Overhaul_Plan.md §11.7): the CPU twin of the Slab closure's specular
// transmission lobe (slabDielectric.hlsli on the GPU). Walter, Marschner, Li and Torrance 2007's microfacet BTDF with the
// generalised half vector, GGX distribution, height-correlated Smith masking and the exact dielectric Fresnel, sampled through
// the visible normals (Heitz 2018) as reflection is. All in the local frame, v above the surface (v.z > 0), eta = n_below /
// n_above (above is v's side: eta > 1 entering a denser medium, eta < 1 leaving it).
//
// Transmission here is the flux form: the radiance scaling 1 / eta^2 across the interface is left out, so a white furnace over
// both lobes sums to the albedos below. A path that enters a medium and leaves it again takes eta^2 and 1 / eta^2, which cancel
// (Materials_Cutover.md W227).
//
// Energy compensation (Kulla and Conty 2017's scheme for a dielectric, as Sforza and Pellacini 2022 compare the options): the
// single-scattering albedos E_R(mu, alpha, eta) and E_T(mu, alpha, eta), tabulated offline from both sides of the interface
// (DielectricTables), scale the lobes so that reflection and transmission together carry all the energy at every mu.

#include "SlabCore/SlabMath.h"

#include <array>
#include <cstdint>
#include <vector>

namespace slab {

	// The exact dielectric Fresnel reflectance for cos of the angle of incidence cosI (> 0) and eta = n_t / n_i; 1 under total
	// internal reflection.
	double DielectricFresnel(double cosI, double eta);

	// The IOR whose normal-incidence reflectance is f0 ((ior - 1) / (ior + 1))^2, clamped to [1, 3].
	double DielectricIorFromF0(double f0);

	// The IOR at a wavelength (nanometres) of a material with IOR ior at the d line (587.56 nm) and dispersion 20 / V_d (OpenPBR's
	// transmission_dispersion_scale x 20 / transmission_dispersion_abbe_number, KHR_materials_dispersion's dispersion): Cauchy's
	// A + B / lambda^2 through the Abbe number's definition, V_d = (n_d - 1) / (n_F - n_C). dispersion 0 or wavelength 0 is ior.
	double DispersionIor(double ior, double dispersion, double wavelengthNm);

	struct DielectricResponse {
		double reflection = 0.0;   // f_R (no cosine), l above the surface
		double transmission = 0.0; // f_T (no cosine, flux form), l below the surface
	};

	// The single-scattering BRDF or BTDF at (l, v) for GGX alpha, by the side l lies on.
	DielectricResponse EvaluateDielectric(double alpha, double eta, Vec3 l, Vec3 v);

	// A transmitted direction: a visible normal (Heitz 2018) refracted, or false under total internal reflection.
	bool SampleDielectricTransmission(double alpha, double eta, Vec3 v, double u0, double u1, Vec3& l);

	// That sampler's density at l (below the surface): D_v(h) times the half vector's Jacobian, eta^2 |l.h| / (v.h + eta l.h)^2.
	double DielectricTransmissionPdf(double alpha, double eta, Vec3 l, Vec3 v);

	struct DielectricAlbedo {
		double reflection = 0.0;
		double transmission = 0.0;
		double Sum() const { return reflection + transmission; }
	};

	// E_R and E_T at mu by quadrature on a grid^2 stratified visible-normal grid (the reflection and the refraction of each).
	DielectricAlbedo DielectricAlbedoDirect(double alpha, double eta, double mu, uint32_t grid = 64);

	// The albedo tables: [ior][roughness][mu] for the side entering the medium (eta = ior) and the side leaving it
	// (eta = 1 / ior). Axes: ior in [1, kDielectricIorMax], perceptual roughness in [kMinPerceptualRoughness, 1], mu in
	// [kDielectricMuMin, 1], all with their endpoints.
	inline constexpr double kDielectricIorMax = 3.0;
	inline constexpr double kDielectricMuMin = 0.02;
	struct DielectricTables {
		uint32_t iorCount = 16;
		uint32_t roughnessCount = 16;
		uint32_t muCount = 32;
		std::vector<std::array<float, 2>> entering; // (E_R, E_T)
		std::vector<std::array<float, 2>> leaving;
		size_t Index(uint32_t ior, uint32_t roughness, uint32_t mu) const { return (size_t(ior) * roughnessCount + roughness) * muCount + mu; }
	};

	// Builds the tables (in parallel) by DielectricAlbedoDirect at each node.
	DielectricTables BuildDielectricTables(uint32_t grid = 64);

	// The tables the renderer uploads: BuildDielectricTables' output baked into SlabCore/src/SlabDielectricTablesBaked.inc by
	// SlabDielectricTests (SLAB_WRITE_DIELECTRIC_TABLES=1), which also checks them against a fresh build.
	const DielectricTables& BakedDielectricTables();

	// Trilinear, clamped to the axes: entering when eta >= 1 (ior = eta), else leaving (ior = 1 / eta).
	DielectricAlbedo LookupDielectric(const DielectricTables& tables, double roughness, double eta, double mu);

	// The baked tables as one array of float2, as the renderer's texture holds them: the entering table, then the leaving one
	// (DielectricTables::Index within each).
	std::vector<std::array<float, 2>> DielectricTableTexels(const DielectricTables& tables);

} // namespace slab
