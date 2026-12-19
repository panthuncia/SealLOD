#pragma once
// Subsurface scattering's per-channel math (Materials_Overhaul_Plan.md §11.7 OP10.6): how OpenPBR's subsurface inputs become a
// homogeneous medium, the analytic reflectance profiles a real-time tier would use, and the offline random walk both are
// checked against. Per channel and in doubles, so a colour is three of these.
//
//   SubsurfaceSingleScatteringAlbedo     OpenPBR's albedo conversion (Portsmouth, Kutz and Hill 2025, §3.1.2, as the OpenPBR
//                                        reference implementation's openpbr_volume_utils.h does it): the subsurface colour is the
//                                        multiple-scattering albedo A of a semi-infinite medium under diffuse light. Van de
//                                        Hulst's formula for that albedo, inverted, gives the reduced single-scattering albedo
//                                        alpha* = 1 - s^2; the similarity relation alpha = alpha* / (1 - g (1 - alpha*)) gives
//                                        the albedo of the anisotropic medium. SubsurfaceMultipleScatteringAlbedo is its exact
//                                        forward.
//   SubsurfaceKullaConty*                Kulla and Conty 2017 ("Revisiting Physically Based Shading at Imageworks"): another
//                                        albedo inversion and an extinction scale, kept as a recorded cross-check only.
//   SubsurfaceMediumFromOpenPbr          the medium: sigma_t = 1 / mean free path, sigma_s = alpha sigma_t. OpenPBR applies the
//                                        similarity relation to the albedo only, not to the extinction, and so does this.
//   Burley*                              Christensen and Burley 2015 ("Approximate Reflectance Profiles for Efficient
//                                        Subsurface Scattering"): normalized diffusion, the radial profile R(r) and its CDF,
//                                        with the shape factor s fitted for the searchlight and diffuse-transmission setups
//                                        (distances in mean free paths: d = mfp / s).
//   SubsurfaceSemiInfiniteWalk           the offline reference: a random walk in an index-matched semi-infinite medium of unit
//                                        extinction (lengths in mean free paths), the escaping energy binned by exit radius.
//
// SlabSubsurfaceTests checks the conversion's round trip, the walk's reflectance against A (van de Hulst's and the similarity
// relation's errors measured), the walk's radial profile against Burley's fit, and records Kulla-Conty against OpenPBR.

#include <cstdint>
#include <vector>

namespace slab {

	// OpenPBR's input clamps: A to [1e-3, 1] (a black medium has no single-scattering albedo to speak of), g to +-0.999.
	constexpr double kSubsurfaceMinAlbedo = 1.0e-3;
	constexpr double kSubsurfaceMaxAnisotropy = 0.999;
	// The mean free path's floor, in metres. OpenPBR's reference clamps input distances at 1e-3 scene units; our scenes are in
	// metres, where a millimetre is a real skin's red mean free path, so the floor is smaller: it only keeps sigma_t finite.
	constexpr double kSubsurfaceMinMeanFreePath = 1.0e-5;

	// Multiple-scattering albedo A (the subsurface colour) to single-scattering albedo alpha under Henyey-Greenstein g:
	// s = 4.09712 + 4.20863 A - sqrt(9.59217 + 41.6808 A + 17.7126 A^2), alpha = (1 - s^2) / (1 - g s^2), clamped to [0, 1].
	// Those constants are the root of van de Hulst's quadratic 0.139 s^2 - (1.139 + 1.17 A) s + (1 - A) = 0 printed to six
	// digits; this solves the quadratic itself (in its cancellation-free form), so the forward below inverts it to rounding.
	double SubsurfaceSingleScatteringAlbedo(double A, double g);
	// The exact forward: alpha* = alpha (1 - g) / (1 - alpha g), s = sqrt(1 - alpha*), A = (1 - s)(1 - 0.139 s) / (1 + 1.17 s).
	double SubsurfaceMultipleScatteringAlbedo(double alpha, double g);

	// Kulla and Conty 2017: alpha = 1 - exp(-5.09406 A + 2.61188 A^2 - 4.31805 A^3), and their sigma_t = 1 / (mfp * scale) with
	// scale = 1.9 - A + 3.5 (A - 0.8)^2 (OpenPBR uses the mean free path directly: scale 1).
	double SubsurfaceKullaContyAlbedo(double A);
	double SubsurfaceKullaContyExtinctionScale(double A);

	struct SubsurfaceMedium {
		double sigmaT = 0.0; // extinction, per metre
		double sigmaS = 0.0; // scattering
		double sigmaA = 0.0; // absorption (sigmaT - sigmaS)
		double g = 0.0;      // Henyey-Greenstein anisotropy, clamped
	};

	// OpenPBR's subsurface inputs (colour A, mean free path = subsurface_radius * subsurface_radius_scale, anisotropy g) to the
	// medium. The similarity relation is in the albedo only: sigma_t is 1 / mfp whatever g is.
	SubsurfaceMedium SubsurfaceMediumFromOpenPbr(double A, double meanFreePath, double g);

	// Christensen and Burley's shape factors (d = mfp / s): searchlight (normal incidence, all scattering orders) and diffuse
	// surface transmission.
	inline double BurleyShapeSearchlight(double A) {
		const double x = A < 0.8 ? 0.8 - A : A - 0.8;
		return 1.85 - A + 7.0 * x * x * x;
	}
	inline double BurleyShapeDiffuse(double A) { return 1.9 - A + 3.5 * (A - 0.8) * (A - 0.8); }
	// OP10.7, the multiple-scattering-only profile (Zhang and d'Eon 2025, slides 71-77): the hybrid estimator traces orders 0
	// and 1 and takes orders 2 and up from normalized diffusion with its own shape factor, refitted to the walk's order >= 2
	// exits under diffuse incidence (SlabSubsurfaceTests TestMultipleProfile), and its own energy: the share of A that scattered
	// twice or more. Burley's full profile added to traced single scattering would count single scattering twice (slide 71).
	// d_ms = mfp_r / BurleyShapeMultiple(A, g), mfp_r the reduced mean free path 1 / (sigma_t - g sigma_s); the profile's energy is
	// A * SubsurfaceMultipleScatteringShare(A, g). HLSL twin: slabSubsurfaceHybrid.hlsli.
	double BurleyShapeMultiple(double A, double g = 0.0);
	double SubsurfaceMultipleScatteringShare(double A, double g = 0.0);
	// R(r) = A (e^{-r/d} + e^{-r/(3d)}) / (8 pi d r): integrates to A over the plane.
	double BurleyProfile(double r, double A, double d);
	// The fraction of R within radius r: 1 - e^{-r/d}/4 - 3 e^{-r/(3d)}/4.
	double BurleyRadialCdf(double r, double d);

	enum class SubsurfaceIncidence {
		Normal,  // searchlight: a pencil beam along the normal
		Diffuse, // cosine-distributed directions (uniform diffuse light)
	};

	struct SubsurfaceWalkResult {
		double reflectance = 0.0;       // energy back out of the face, all orders (beyond maxRadius included)
		double singleScattering = 0.0;  // the part that scattered exactly once
		double multipleScattering = 0.0; // the part that scattered twice or more (reflectance - singleScattering - unscattered: 0 here)
		double standardError = 0.0;     // the Monte Carlo standard error of `reflectance`
		uint32_t radiusBins = 0;        // uniform over [0, maxRadius]
		double maxRadius = 0.0;
		std::vector<double> radial;     // per bin, energy out at that exit radius
		std::vector<double> radialMultiple; // the same for the paths that scattered twice or more (OP10.7's multiple-scattering profile)
		double beyondMultiple = 0.0;    // their energy out beyond maxRadius
		double beyond = 0.0;            // energy out beyond maxRadius
		double cut = 0.0;               // energy dropped by the step cap (should be negligible)
		uint64_t paths = 0;
		uint64_t cutPaths = 0;
		double RadialCdf(uint32_t bin) const; // fraction of `reflectance` within the bin's outer edge
	};

	// `paths` walks into a semi-infinite index-matched medium of unit extinction, single-scattering albedo alpha and HG g.
	// Weighted: each scattering multiplies the weight by alpha (no absorption sampling); Russian roulette only once the weight
	// is small (unbiased); a step cap far beyond any walk that matters, whose dropped energy is reported in `cut`.
	// Reproducible from `seed` whatever the thread count (paths run in fixed blocks, each its own stream, summed in order).
	SubsurfaceWalkResult SubsurfaceSemiInfiniteWalk(double alpha, double g, SubsurfaceIncidence incidence, uint64_t paths, uint32_t radiusBins,
		double maxRadius, uint64_t seed);

} // namespace slab
