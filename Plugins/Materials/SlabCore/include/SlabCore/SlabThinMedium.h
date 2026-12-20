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
// reciprocity and interpolation, and measures the Kubelka-Munk tier's error and the table's size and lookup cost.
//
// The renderer's side (Materials_Cutover.md D139, pre-OP11): the closure kind THIN_MEDIUM and its cover role (ThinMediumKind;
// HLSL MaterialsShaders/include/slabClosureThinMedium.hlsli), reading the baked table (BakedThinMediumTable: built once from
// the walk, symmetrised, half floats in SlabThinMediumTableBaked.inc) through the texels ThinMediumTexels lays out, which
// materials::LookupTables appends to the dielectric albedo texture's (no new GPU resource: the path tracer's library is at its
// 64 named resources, W236).

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace slab {

	class ClosureKindModel;
	class CoverKindModel;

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

	// The renderer's table (D139). kThinMediumNodes nodes on each of the four axes, as ThinMediumTable's: albedo as
	// 1 - sqrt(1 - a) uniform up to ThinMediumTable::kMaxAlbedo, optical thickness as tau / (1 + tau) uniform up to 64, the cosines
	// at bin centres; every axis read linearly between nodes and clamped outside them (Cell). Five blocks of (R, T) pairs,
	// in this order (ThinMediumTexels; offsets in pairs):
	//   BRDF            [a][t][i][o] (S_R, S_T): the slab's BRDF and BTDF times 2 pi (f = S / (2 pi), S = R / mu_o of the
	//                   walk), symmetrised in (i, o) so the interpolated lobe is exactly reciprocal; isotropic phase
	//   directional     [a][t][i] (R_dir, T_dir): int_0^1 S(i, mu_o) mu_o dmu_o of the interpolated S, exact: the energy back out
	//                   of the lit face and, scattered, out of the other (the unscattered beam e^{-tau / mu_i} is apart)
	//   hemispherical   [a][t] (R_hem, T_hem): 2 int_0^1 (.) mu dmu of the directional block's interpolant, T_hem with the
	//                   unscattered beam (2 E_3(tau)): what diffuse light meets from either side
	//   Fresnel moments [a][t][i][r] (M_a, M_b): int_0^1 S_R(i, mu_o) x(mu_o; r) mu_o dmu_o for x the GGX albedo split's a and b
	//                   (SlabTables' rows) at kThinMediumRoughnessNodes perceptual roughnesses from kMinPerceptualRoughness to 1:
	//                   with E_spec = F_ms + (F0 - F_ms) a + (F90 - F_ms) b, the body's albedo under the interface,
	//                   int S_R (1 - E_spec(mu_o)) mu_o dmu_o, exact but for the roughness's interpolation
	//   hemispherical Fresnel moments [a][t][r] (M_a, M_b): 2 int_0^1 (.) mu dmu of the Fresnel moments block's interpolant:
	//                   the body's average albedo in one lookup (the closure's AverageAlbedo)
	// Interpolation commutes with the integrals, so each block is exactly the integral of the one above at any albedo and
	// thickness, not just at nodes.
	inline constexpr uint32_t kThinMediumNodes = 16;
	inline constexpr uint32_t kThinMediumRoughnessNodes = 8; // every ninth of SlabTables' 64 rows
	inline constexpr size_t kThinMediumBrdfPairs = size_t(kThinMediumNodes) * kThinMediumNodes * kThinMediumNodes * kThinMediumNodes;
	inline constexpr size_t kThinMediumDirectionalPairs = size_t(kThinMediumNodes) * kThinMediumNodes * kThinMediumNodes;
	inline constexpr size_t kThinMediumHemisphericalPairs = size_t(kThinMediumNodes) * kThinMediumNodes;
	inline constexpr size_t kThinMediumFresnelPairs = kThinMediumDirectionalPairs * kThinMediumRoughnessNodes;
	inline constexpr size_t kThinMediumHemisphericalFresnelPairs = kThinMediumHemisphericalPairs * kThinMediumRoughnessNodes;
	inline constexpr size_t kThinMediumPairs =
		kThinMediumBrdfPairs + kThinMediumDirectionalPairs + kThinMediumHemisphericalPairs + kThinMediumFresnelPairs + kThinMediumHemisphericalFresnelPairs;
	// The bake's walks per (albedo, thickness, mu_i) node (SlabThinMediumTests, SLAB_WRITE_THIN_MEDIUM_TABLE=1).
	inline constexpr uint64_t kThinMediumBakePaths = 400000;
	inline constexpr uint64_t kThinMediumBakeSeed = 139;

	// The bake's BRDF block from a fresh table: S = R / mu_o (and T), symmetrised in (i, o), rounded to half floats (the bits).
	std::vector<uint16_t> ThinMediumBakeBits(const ThinMediumTable& table);
	// The baked BRDF block (half bits, kThinMediumBrdfPairs x 2) and all five blocks the renderer uploads, derived from it.
	const std::vector<uint16_t>& BakedThinMediumBits();
	const std::vector<std::array<float, 2>>& ThinMediumTexels();
	// The five blocks derived from a BRDF block's half bits (what ThinMediumTexels holds for the baked bits).
	std::vector<std::array<float, 2>> ThinMediumTexelsFrom(const std::vector<uint16_t>& brdfBits);
	// The blocks as the GPU reads them (D176; slabClosureThinMedium.hlsli SLAB_THIN_MEDIUM_*_BASE), the same values laid out so
	// that a lookup's last linear axis takes one load per corner: a texel holds a value at a node and at the next node of that axis
	// (the last node's next is itself). In this order (offsets in pairs):
	//   BRDF reflection  [a][t][i][o] (S_R(o), S_R(o + 1)); the BTDF (S_T) is not read on the GPU
	//   directional R    [a][t][i] (R_dir(i), R_dir(i + 1))
	//   directional T    [a][t][i] (T_dir(i), T_dir(i + 1))
	//   hemispherical, Fresnel moments, hemispherical Fresnel moments: as ThinMediumTexels
	inline constexpr size_t kThinMediumGpuPairs = kThinMediumBrdfPairs + 2 * kThinMediumDirectionalPairs + kThinMediumHemisphericalPairs
		+ kThinMediumFresnelPairs + kThinMediumHemisphericalFresnelPairs;
	const std::vector<std::array<float, 2>>& ThinMediumGpuTexels();
	std::vector<std::array<float, 2>> ThinMediumGpuTexelsFrom(const std::vector<std::array<float, 2>>& texels);

	// Lookups over ThinMediumTexels, as slabClosureThinMedium.hlsli reads them (per channel: one albedo, one thickness).
	struct ThinMediumPair {
		double r = 0.0;
		double t = 0.0;
	};
	ThinMediumPair ThinMediumBrdf(double albedo, double tau, double muI, double muO); // (S_R, S_T)
	ThinMediumPair ThinMediumDirectional(double albedo, double tau, double mu);       // (R_dir, T_dir scattered)
	ThinMediumPair ThinMediumHemispherical(double albedo, double tau);                // (R_hem, T_hem with the unscattered)
	ThinMediumPair ThinMediumFresnelMoments(double albedo, double tau, double mu, double roughness); // (M_a, M_b)
	ThinMediumPair ThinMediumHemisphericalFresnelMoments(double albedo, double tau, double roughness); // 2 int (M_a, M_b) mu dmu

	// THIN_MEDIUM (D139): a registered closure kind of the materials module (id kThinMediumClosureKindId, SlabKindIds.h), a film
	// of a scattering medium behind a specular interface, and its cover role (the same id): what the film lets through to the
	// base beneath it in a Layer and how it returns the base's light. Its record (32 bytes): the medium's single-scattering albedo
	// (colour), the film's thickness and the medium's mean free path (colour, the thickness's units); tau = thickness / mean
	// free path per channel. Its base Slab inputs give the interface (F0, F90, roughness, normal); the base's diffuse albedo and
	// diffuse roughness are unused (the film's body replaces the diffuse). The closure reflects (the interface's GGX and the
	// medium's BRDF, scaled by the interface's energy complement at both directions, as the Slab kind's diffuse is) and does not
	// transmit: alone it is an opaque film whose transmitted light is lost; over a base, the cover passes it on.
	const ClosureKindModel& ThinMediumKind();
	const CoverKindModel& ThinMediumCover();

} // namespace slab
