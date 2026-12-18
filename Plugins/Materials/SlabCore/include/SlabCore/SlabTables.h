#pragma once

// The slab BSDF's GPU-sized directional-albedo tables (shaders/Include/slab/slabTables.hlsli), built from SlabCore's
// quadratures, and their bilinear lookups in double. The renderer uploads them; the WARP tests bind them; SlabSurface's
// model reads them so the CPU and GPU evaluate the same closed forms from the same data, and differ only by float32.
//
// Axes: perceptual roughness clamped to [minRoughness, 1] in roughnessCount steps, EON sigma in [0, 1] in sigmaCount steps,
// mu in [0, 1] in muCount steps (node 0 at mu = 1e-4); all endpoints included.

#include <array>
#include <cstdint>
#include <vector>

#include "SlabCore/SlabMath.h"
#include "SlabCore/SlabReference.h"

namespace slab {

	struct SlabTables {
		uint32_t roughnessCount = 64;
		uint32_t sigmaCount = 16;
		uint32_t muCount = 128;
		double minRoughness = kMinPerceptualRoughness;
		std::vector<std::array<float, 2>> ggx;     // [roughness][mu]: GGX single-scattering albedo split (a, b)
		std::vector<float> ggxF82;                 // [roughness][mu]: the F82 term c (GgxAlbedoTerms::c; OP10.2), the GPU table's z
		std::vector<float> fon;                    // [sigma][mu]: E_FON for rho = 1
		std::vector<std::array<float, 2>> average; // [roughness]: 2 int mu (a, b) dmu; their sum is E_avg, Ess's cosine-weighted average
		// The fuzz (sheen) lobe: Zeltner, Burley and Chiang 2022's LTC fit as OpenPBR publishes it (openpbr-bsdf
		// impl/data/openpbr_ltc_data.h), [fuzz roughness][mu] on its own axes (both [0, 1], endpoints included): the inverse
		// transform (aInv, bInv), the LTC lobe's directional albedo R, and in w the directional albedo A = (R + X) / 2 of the
		// reciprocal lobe the fuzz closure evaluates, (f(l, v) + f(v, l)) / 2, X(mu) being the LTC lobe's albedo with light
		// and view swapped. Then one more row of fuzzRoughnessCount entries: x is A's cosine-weighted
		// average 2 int A mu dmu at each roughness (which equals R's: X and R have the same average by reciprocity).
		uint32_t fuzzRoughnessCount = 32;
		uint32_t fuzzMuCount = 32;
		std::vector<std::array<float, 4>> fuzz;
	};

	// Builds the tables in parallel. grid is the visible-normal (and cosine) quadrature grid per node, momentSteps the
	// midpoint steps of the moments. The grid is the f64 reference's (GgxDirectionalAlbedoTermsDirect's default, 128): the
	// compensation lobe reads 1 - Ess, whose quadrature error at 64 was 2% at roughness 0.35, mu 0.95 (OP9.3b).
	SlabTables BuildSlabTables(uint32_t grid = 128, uint32_t momentSteps = 256);

	// The tables the renderer uploads: BuildSlabTables' output baked into SlabCore/src/SlabTablesBaked.inc by
	// tools/SlabTablesBake.cpp, which SlabCore compiles (its own lookups read these). SlabSurfaceGpuTests checks them against a
	// fresh build.
	const SlabTables& BakedSlabTables();

	// The tables as slabTables.hlsli reads them: bilinear, clamped to the axes. LookupGgx's c is zero when ggxF82 is empty.
	GgxAlbedoTerms LookupGgx(const SlabTables& tables, double roughness, double mu);
	double LookupFon(const SlabTables& tables, double sigma, double mu);
	// The single-scattering albedo split's cosine-weighted averages (A, B) at a roughness, linear in roughness: E_avg = A + B.
	GgxAlbedoTerms LookupGgxAverage(const SlabTables& tables, double roughness);
	// The compensated specular albedo's cosine-weighted average: F0 A + F90 B + F_ms (1 - E_avg) (SlabKindMath.h
	// MultipleScatteringFresnel).
	Vec3 LookupSpecularAverage(const SlabTables& tables, Vec3 f0, Vec3 f90, double roughness);

	// The fuzz table from OpenPBR's data, the reciprocal lobe's albedo and its averages (BuildSlabTables and BakedSlabTables both
	// call it; a few milliseconds of quadrature over OpenPBR's source data, so it is not baked).
	std::vector<std::array<float, 4>> BuildFuzzTable(uint32_t roughnessCount, uint32_t muCount);
	struct FuzzLtc {
		double aInv = 0.0;
		double bInv = 0.0;
		double reflectance = 0.0; // R(mu): the LTC lobe's directional albedo (the lobe's normalisation)
		double albedo = 0.0;      // A(mu) = (R + X) / 2: the reciprocal lobe's directional albedo
	};
	// The fuzz lobe at (fuzz roughness, mu), bilinear; and the reciprocal lobe's albedo's cosine-weighted average, linear in
	// roughness.
	FuzzLtc LookupFuzz(const SlabTables& tables, double roughness, double mu);
	double LookupFuzzAverage(const SlabTables& tables, double roughness);

} // namespace slab
