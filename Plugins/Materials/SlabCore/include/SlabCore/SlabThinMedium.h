#pragma once
// The thin scattering medium (Materials_Overhaul_Plan.md §11.7 OP10.5): a plane-parallel slab of a homogeneous medium of single-
// scattering albedo a and optical thickness tau = thickness / mean free path, index-matched at both faces (the interface's own
// Fresnel is its closure's), Henyey-Greenstein phase g. Per channel, so a colour is three of these.
//
//   ThinMediumKubelkaMunk    the low tier: the two-flux Kubelka-Munk closed form for diffuse light, R and T of the slab
//                            (K = 2 (1 - a), S = a per unit optical depth: diffuse flux travels twice the normal depth, and an
//                            isotropic scatter sends half of it back).
//   ThinMediumWalk           the offline reference: a random walk through the slab from incidence mu_i, the escaping energy
//                            binned by exit cosine, split by scattering order (0, 1, more). Checked against the closed-form
//                            unscattered and single-scattered energy and, thick, against Chandrasekhar's H-function.
//   ThinMediumTable          the high tier: a 4D table of the back-scattered (and transmitted) energy, R and T over albedo,
//                            optical thickness, mu_i and mu_o, built from the walk; Lookup interpolates it quadrilinearly.
//
// SlabThinMediumTests checks the walk's unscattered and single-scattered energy against their closed forms, the table's
// reciprocity and interpolation, and measures the Kubelka-Munk tier's error and the table's size and lookup cost. The
// medium's cover kind (the GPU side) is not built yet (Materials_Cutover.md D139).

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace slab {

	struct ThinMediumFlux {
		double reflectance = 0.0;   // energy back out of the lit face
		double transmittance = 0.0; // energy out of the other face (unscattered included)
	};

	// Two-flux Kubelka-Munk for diffuse incidence: albedo a in [0, 1], optical thickness tau >= 0.
	ThinMediumFlux ThinMediumKubelkaMunk(double albedo, double tau);

	struct ThinMediumWalkResult {
		uint32_t bins = 0;                 // exit cosine bins, uniform in mu over (0, 1]
		std::vector<double> reflected;     // per bin, energy fraction leaving the lit face (all orders)
		std::vector<double> transmitted;   // per bin, energy fraction leaving the other face, scattered at least once
		double unscattered = 0.0;          // energy through without scattering (direction mu_i)
		double singleReflected = 0.0;      // energy back out after exactly one scattering
		double singleTransmitted = 0.0;    // energy through after exactly one scattering
		double absorbed = 0.0;
		uint64_t paths = 0;
		double Reflectance() const;
		double Transmittance() const; // scattered and unscattered
	};

	// `paths` walks from incidence mu_i (cosine to the normal, in (0, 1]), Russian roulette free (weights carry the albedo),
	// reproducible from `seed`.
	ThinMediumWalkResult ThinMediumWalk(double albedo, double tau, double g, double muI, uint64_t paths, uint32_t bins, uint64_t seed);

	// Single scattering, isotropic phase, in closed form: the energy back out of the lit face, and out of the other face, after
	// exactly one scattering from incidence mu_i (quadrature over the exit cosine).
	double ThinMediumSingleReflected(double albedo, double tau, double muI);
	double ThinMediumSingleTransmitted(double albedo, double tau, double muI);

	// The 4D table: R and T per (albedo, thickness, mu_i, mu_o) as the escaping energy per unit mu_o (so f = value / (2 pi mu_o)
	// is the BRDF, or BTDF, of the slab), isotropic phase; T is the scattered part (the unscattered beam is e^{-tau / mu_i}). Axes: albedo as 1 - sqrt(1 - a) uniform over [0, 0.999]; thickness as tau / (1 + tau)
	// uniform up to tau 64 (beyond, the last sample); mu_i and mu_o at bin centres over (0, 1]. Half-float storage is
	// what a GPU texture would hold: Bytes() counts that.
	class ThinMediumTable {
	public:
		uint32_t albedos = 0, thicknesses = 0, cosines = 0;
		std::vector<float> reflected, transmitted; // [a][t][i][o]

		static ThinMediumTable Build(uint32_t albedos, uint32_t thicknesses, uint32_t cosines, uint64_t pathsPerEntry, uint64_t seed);
		size_t Bytes() const { return 2u * reflected.size() * sizeof(uint16_t); }
		// Albedo axis: 1 - sqrt(1 - a) uniform (a thick medium's R goes as 1 - H sqrt(1 - a): steep near 1 in a, straight in this).
		double AlbedoAt(uint32_t k) const {
			const double u = albedos > 1 ? (1.0 - std::sqrt(1.0 - kMaxAlbedo)) * double(k) / double(albedos - 1) : 0.0;
			return 1.0 - (1.0 - u) * (1.0 - u);
		}
		static constexpr double kMaxAlbedo = 0.999; // a conservative medium's walks have unbounded length
		double TauAt(uint32_t k) const; // tau / (1 + tau) uniform up to tau 64 (the semi-infinite limit's stand-in)
		double CosineAt(uint32_t k) const { return (double(k) + 0.5) / double(cosines); }
		// Quadrilinear: 16 taps (as a GPU would read a 3D texture twice: albedo and thickness folded, or 16 point loads).
		ThinMediumFlux Lookup(double albedo, double tau, double muI, double muO) const;
		size_t Index(uint32_t a, uint32_t t, uint32_t i, uint32_t o) const { return ((size_t(a) * thicknesses + t) * cosines + i) * cosines + o; }
	};

} // namespace slab
