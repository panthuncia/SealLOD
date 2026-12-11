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
	double EvaluateCoverageRow(const CoverageRow& row, std::array<double, 2> uv,
		const std::function<std::array<double, 4>(uint32_t role, std::array<double, 2> uv)>& texel);

} // namespace slab::mg
