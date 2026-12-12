#pragma once

// A program's coverage row (docs/material/Materials_Cutover.md stage 10): the data-driven alpha test raster and inline rays run
// for one material, derived from the program and its instance. Coverage classes are the compiler's (Materials_Compiler.md §5,
// CoverageInfo). The row is the canonical form of class 1:
//
//   coverage(uv) = factor * read0(T(uv)).channel0 * read1(T(uv)).channel1,   tested against cutoff
//
// with T one affine map of one UV set, in D3D space (language reference §1.2: T_d3d = F T_mx F), and at most two reads (a
// base colour alpha times an opacity texture is today's content). The row is found by evaluating the coverage slice with the
// reference interpreter (MaterialReference.h) at probe coordinates and texels: the factor with every texel 1, each read's channel
// with a probe texel, T from where the samples land, then a check at other coordinates and texels. A coverage the row does not
// reproduce (class 2 or 3, or a class 1 shape outside the form) keeps the row's projection: the factor, the first two reads and
// the transform found at the probe point, with exact false and the reason. Per-frame values in the factor or the transform take
// their defaults: the row does not follow them.

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "SlabCore/MaterialProgram.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReference.h"

namespace slab::mg {

	inline constexpr uint32_t kMaxCoverageReads = 2u;

	struct CoverageRead {
		uint32_t role = kInvalid; // the instance's binding role sampled
		uint32_t channel = 3u;	  // the channel the coverage takes
	};

	struct CoverageRow {
		bool test = false; // not opaque: the material is alpha tested (or blended)
		CoverageClass cls = CoverageClass::Opaque;
		bool exact = true;  // the row reproduces the program's coverage
		std::string reason; // why not, when it does not
		double factor = 1.0;
		double cutoff = 0.5;
		uint32_t uvSet = 0;
		// u' = t[0] u + t[1] v + t[2], v' = t[3] u + t[4] v + t[5], D3D space.
		std::array<double, 6> transform{ 1.0, 0.0, 0.0, 0.0, 1.0, 0.0 };
		std::vector<CoverageRead> reads;
	};

	CoverageRow DeriveCoverageRow(const Program& program, const Instance& instance, const ProviderRegistry& registry);

	// The row's coverage at a D3D coordinate, with `texel(role, uv)` giving a role's decoded texel: what the GPU's row test computes.
	// A baked mask's read (kCoverageMaskRole) asks for the mask's texel.
	double EvaluateCoverageRow(const CoverageRow& row, std::array<double, 2> uv,
		const std::function<std::array<double, 4>(uint32_t role, std::array<double, 2> uv)>& texel);

	// A coverage baked into a mask (Materials_Overhaul_Plan.md §5.4 class 2, §17 OP6.2b). The reference interpreter evaluates the
	// coverage at the texel centres of the unit square of the one UV set it reads, with `texels` giving the textures' decoded
	// texels (TexelFixture: the reference applies the address modes first). The mask then runs as class 1: its row reads the
	// mask's red channel (role kCoverageMaskRole) on that set with the identity transform, factor 1 and the program's cutoff, so
	// raster, rays and the opacity micromap bake test it as they test any row. A coverage periodic in the unit square samples
	// the mask with wrap and is exact up to the mask's resolution; any other is held in the unit square and clamped outside it
	// (the row is not exact). Classes 1 and 2 bake; opaque coverage, class 3 (per-frame, per-instance or non-UV inputs), a
	// coverage reading two UV sets and a constant coverage do not (`reason`). Evaluates width x height points on `threads`
	// threads; `texels` must be thread safe.
	inline constexpr uint32_t kCoverageMaskRole = 0xFFFFFFFEu;

	struct CoverageMaskOptions {
		uint32_t width = 256;
		uint32_t height = 256;
		uint32_t threads = 0; // 0: the hardware's
	};

	struct CoverageMask {
		bool ok = false;
		std::string reason; // why there is no mask
		uint32_t width = 0;
		uint32_t height = 0;
		bool wrap = true;            // periodic in the unit square: sample with wrap, else clamp
		std::vector<uint8_t> texels; // the coverage, clamped to [0, 1], unorm8, row-major from v = 0 (D3D)
		CoverageRow row;             // class 1, reading the mask
	};

	CoverageMask BakeCoverageMask(const Program& program, const Instance& instance, const ProviderRegistry& registry, const TexelFixture& texels,
		const CoverageMaskOptions& options = {});

	// The mask's bilinear sample at a D3D coordinate, as a linear sampler reads its top level with the mask's address mode.
	double SampleCoverageMask(const CoverageMask& mask, std::array<double, 2> uv);

} // namespace slab::mg
