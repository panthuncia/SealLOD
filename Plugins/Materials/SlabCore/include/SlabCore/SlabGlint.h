#pragma once

// Glints (docs/material/Slab_Implementation_Plan.md P5b.2): Kemppinen, Paulin, Thonat, Thiery, Lehtinen and Boubekeur 2025,
// "Evaluating and Sampling Glinty NDFs in Constant Time" (TOG 44(6) 255), as a distribution variant of a closure's specular
// lobe (SlabKinds.h ExtensionKindModel, a Distribution extension): D(h) becomes D(h) S(x, T(h)), S a dimensionless modulation whose mean over the surface
// is 1, so the closure's F, G, albedos, sampler and every layering quantity stay the smooth lobe's. The GPU twin is
// shaders/include/slabExtensionGlint.hlsli with slabGlint.hlsli, formula for formula; SlabGlintTests checks this model, SlabSurfaceGpuTests the
// twin against it.
//
// Conventions (where the paper's printed normalizations are ambiguous, these are the ones its writeup recommends, §4.1):
//  - T maps a GGX normal to the unit disk, q = normalize(h.x / alpha, h.y / alpha, h.z).xy, under which the projected NDF
//    D(h) (n . h) is uniform (|dT / d omega_h| = pi D(h) (n . h)); inverse normalize(alpha q.x, alpha q.y, sqrt(1 - |q|^2)).
//  - One facet is a Gaussian in q of standard deviation sigma_a(q) = alpha* (1 - |q|^2) / (sqrt 2 alpha): a facet lobe whose
//    slopes have standard deviation alpha* / sqrt 2 per axis (Beckmann-equivalent), carried into q by T's local scale.
//  - The 4D lattice: level-0 spatial cells (the unit of the stored footprint at level 0; sqrt(density) per UV unit) times
//    one angular cell, the square [-1, 1]^2 around the disk. Level l has spatial cells 2^l level-0 cells wide and 2^l
//    angular cells per axis, one jittered candidate per 4D cell, so the candidate intensity is the same at every level.
//  - The level: lambda = max(0, log2(kGlintLevelScale sigma_max)), sigma_max the footprint's major standard deviation in
//    level-0 cells, so the 2 x 2 spatial neighbourhood holds the footprint with at least 2 sigma to spare at the lower level.
//  - S = sum over the levels l0, l0 + 1 of [ (1 / K) sum_i R(r_i, w_l) G_s(x - x_i) G_a(q - mu_i) + w_l C_l(q) ], K the
//    candidate intensity, R the softened roulette (eps 0.1), C_l the Gaussian's mass over the square outside the explicit
//    2 x 2 angular cells (the paper's square approximation of the disk). The sum is divided by the facet kernel's mass over
//    the square, I_Q(q), so a facet broader than the base lobe keeps the mean at 1.
//
// The stored context is in units of the lower level's cells (l0-cells): an integer cell and an 11-bit fraction per axis,
// wrapping every kGlintPeriodCells, so the GPU's float arithmetic never sees large coordinates.

#include <array>
#include <cstdint>

#include "SlabCore/SlabMath.h"

namespace slab {

	inline constexpr double kGlintLevelScale = 8.0;     // lambda = log2(kGlintLevelScale sigma_max)
	inline constexpr double kGlintRouletteSoftness = 0.1;
	inline constexpr uint32_t kGlintPeriodBits = 15;    // the lattice wraps every 2^15 l0-cells
	inline constexpr uint32_t kGlintPeriodCells = 1u << kGlintPeriodBits;
	inline constexpr uint32_t kGlintFractionBits = 11;
	inline constexpr uint32_t kGlintMaxExplicitLevel = 16; // past it the explicit angular cells hold no measurable mass
	inline constexpr double kGlintMinMicroRoughness = 1.0e-3;
	inline constexpr double kGlintMaxMicroRoughness = 1.0;
	inline constexpr double kGlintMinFootprintSigma = 1.0 / 64.0; // l0-cells: the footprint's regularization

	// A material's glint description (MaterialDescription's, after lowering).
	struct GlintParameters {
		double density = 1.0e6;    // candidate facets per unit UV area (the paper's K_P)
		double microRoughness = 0.02; // alpha*: one facet's lobe width
		double filterWidth = 1.0;  // f: the pixel filter's width in pixels (Sigma_s = f^2 J J^T)
	};

	// A shading point's glint context: what deferred storage holds and the variant's payload carries.
	struct GlintContext {
		std::array<uint32_t, 2> cell{};   // the point's l0-cell, mod kGlintPeriodCells
		std::array<double, 2> fraction{}; // its position within that cell, [0, 1)
		uint32_t level = 0;               // l0 = floor(lambda)
		double blend = 0.0;               // t = lambda - l0: the upper level's weight
		std::array<double, 3> sigma{ 1.0, 0.0, 1.0 }; // the footprint covariance in l0-cells: xx, xy, yy
		double microRoughness = 0.02;
	};

	// The context at uv with screen-space UV gradients (the visibility buffer's, or a ray cone's).
	GlintContext PrepareGlintContext(const GlintParameters& p, std::array<double, 2> uv, std::array<double, 2> dUVdx, std::array<double, 2> dUVdy);

	// T and its inverse (tangent frame, normal on +z).
	std::array<double, 2> GlintToDisk(Vec3 h, double alpha);
	Vec3 GlintFromDisk(std::array<double, 2> q, double alpha);
	// One facet's standard deviation in the disk at q, from 1 - |q|^2: that is v.z^2 for v = normalize(h.x / alpha, h.y / alpha,
	// h.z), which GlintDiskComplement takes without the cancellation 1 - |q|^2 suffers in float at grazing half vectors
	// (6e-4 relative on WARP at |q| = 0.99 before).
	double GlintAngularSigma(double oneMinusQ2, double alpha, double microRoughness);
	double GlintDiskComplement(Vec3 h, double alpha);

	// One candidate of the lattice: its jitter within the spatial and angular cells and its roulette threshold. cellS is
	// wrapped by the caller to the level's period; cellA in [0, 2^level).
	struct GlintCandidate {
		std::array<double, 2> spatial;
		std::array<double, 2> angular;
		double roulette = 0.0;
	};
	GlintCandidate GlintCandidateAt(uint32_t level, std::array<uint32_t, 2> cellS, std::array<uint32_t, 2> cellA);
	// The hash the candidates come from (pcg4d, Jarzynski and Olano 2020), shared bit for bit with the GPU.
	std::array<uint32_t, 4> GlintHash(std::array<uint32_t, 4> v);

	double GlintRoulette(double r, double w);
	// The normalized Gaussian's mass over [lo, hi] (per axis, isotropic sigma), centred at q.
	double GlintGaussianRectangle(std::array<double, 2> q, double sigma, std::array<double, 2> lo, std::array<double, 2> hi);

	// S(x, T(h)) for h in the closure's frame (alpha its GGX alpha). Zero below the horizon.
	double GlintModulation(const GlintContext& c, double alpha, Vec3 h);

	// The parts of one level's term, for tests: the explicit sum over the 2 x 2 x 2 x 2 neighbourhood (roulette weight w)
	// and the compensation C (unweighted).
	struct GlintLevelTerms {
		double explicitSum = 0.0;
		double compensation = 0.0;
	};
	GlintLevelTerms GlintLevel(const GlintContext& c, uint32_t level, double w, std::array<double, 2> q, double sigmaA);

	// The brute-force reference at one level, no roulette (w = 1): the explicit sum over every candidate within spatialRadius
	// cells of the level around the point and over every angular cell of the level, no compensation.
	double GlintLevelBruteForce(const GlintContext& c, uint32_t level, std::array<double, 2> q, double sigmaA, int spatialRadius);

	// Deferred storage (SlabStorage.h layout 4, Builtin::Surface::SlabGlint, R32G32B32A32_UInt):
	//   x, y = cell (15 bits) << 11 | fraction (11 bits), x bits 26-31 the level
	//   z = half(sigma.xx) | half(sigma.xy) << 16
	//   w = half(sigma.yy) | unorm8(blend) << 16 | microRoughness code (8 bits, log scale over [1e-3, 1]) << 24
	std::array<uint32_t, 4> EncodeGlint(const GlintContext& c);
	GlintContext DecodeGlint(const std::array<uint32_t, 4>& bits);

} // namespace slab
