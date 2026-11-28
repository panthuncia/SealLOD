#pragma once

#include "Hair/HairGPUTypes.h"
#include "Hair/HairMath.h"

#include <span>
#include <vector>

namespace br::hair {

// The sag-free rest state of a guide for the `sagfree` solver (hairSagFree.hlsli; docs/hair.md, "The sag-free solver").
//
// The solver's constraints are the bend constraint of every point i >= 2 (HairSagFreeShared.h: two rows across the
// point's goal direction, over the point, its parent and grandparent) and the stretch constraint of every segment. A
// strand held at its root is statically determinate under them: at the tip, point n-1's bend multiplier (two numbers)
// and its segment's tension (one) are what balance its weight, and every point toward the root is the same 3x3 solve
// with the forces of the constraints beyond it known. So, from the tip:
//   B_j lambda_j - t_j e_j = -g - J_{j+1,j}^T lambda_{j+1} - J_{j+2,j}^T lambda_{j+2} - t_{j+1} e_{j+1}
// with B_j the two directions across segment j's goal (here the segment itself, e_j), J_{k,j} constraint k's rows at
// point j, and t_j the tension of segment (j-1, j). [B_j, e_j] is orthonormal, so each step is three dot products.
//
// The solver's bend has compliance alpha: at rest its constraint value is -alpha lambda. The rest offset of point j is
// moved by alpha B_j lambda_j (the `bend` vector stored here, times the compliance at run time), so that the groomed
// shape gives that value; the tensions go in as a force (stretch is inextensible, so its multipliers are free and the
// solver must be told what they are at rest for the groomed shape to be its fixed point). Both scale with gravity's
// magnitude. This is the global (forces) and local (rest shape) split of Hsu et al. 2023, for a rod with no twist of its
// own, where the forces need no global solve.

// The build gravity: rest states are solved for this, along the groom's -Y.
inline constexpr float kSagFreeBuildGravity = 9.81f;

struct SagFreeRest {
    std::vector<Float3> bend;    // by point: B_j lambda_j, groom space; zero for j < 2
    std::vector<float> tensions; // by point: segment (j-1, j), positive pulling; zero for j < 2
};

// Solves a guide's groom-space points (at least 3) for gravity `gravity` (per unit mass); `fallback` is the root's
// normal (HairMakeBendRow's, for a segment of no length). Returns false for fewer than 3 points.
bool SolveSagFreeRest(std::span<const Float3> points, Float3 gravity, Float3 fallback, SagFreeRest& rest);

// The largest force per unit mass left at a free point when the rest state's multipliers and tensions and gravity are
// added at the groomed shape: what the statics did not balance.
float SagFreeResidual(std::span<const Float3> points, Float3 gravity, Float3 fallback, const SagFreeRest& rest);

// Appends one HairGuideRest row per point; and back.
void PackSagFreeRest(const SagFreeRest& rest, std::vector<HairGuideRest>& rows);
SagFreeRest UnpackSagFreeRest(std::span<const HairGuideRest> rows);

} // namespace br::hair
