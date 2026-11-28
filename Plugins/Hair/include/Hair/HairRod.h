#pragma once

#include "Hair/HairGPUTypes.h"
#include "Hair/HairMath.h"

#include <span>
#include <vector>

namespace br::hair {

// The sag-free rest state of a guide for the `rod` solver (hairRod.hlsli; docs/hair.md, "The rod solver").
//
// The rod solver's constraints at point i >= 2 are four rows over the point, its parent and its grandparent
// (HairRodShared.h): the two bend rows (the rest offset carried by the parent segment's material frame), the stretch row
// of segment (i-1, i) and the twist row of joint i-1. Its frames' turns about their segments are not points: they are
// at the energy's minimum over them (quasistatic twist), so each frame's turn balances the twist rows of its two
// joints against the bend rows whose goal it carries. As for the sagfree solver (HairSagFree.h) a strand held at its
// root is statically determinate, so the solve walks from the tip: at point j the twist multiplier of joint j-1 is the
// one of joint j plus the bend torque on frame j-1 (from point j+1's bend rows), then a 3x3 orthonormal system gives
// point j's bend multipliers and its segment's tension from its weight and every other row's force on it. The rest
// frames are the groomed strand's Bishop frames, so at the groomed shape every frame is the identity in groom space and
// every joint's twist is 0.
//
// At run time the rest state moves each rest offset by alpha_b times `bend`, shortens each rest length by the stretch
// rows' compliance times `tension`, and sets each joint's rest twist to alpha_t times `twist`: the groomed shape is then
// the solve's fixed point and the twist step's minimum. All three scale with gravity's magnitude.

struct RodRest {
    std::vector<Float3> bend;    // by point: the bend rows' multipliers as a groom-space vector; zero for j < 2
    std::vector<float> tensions; // by point: segment (j-1, j), positive pulling; zero for j < 2
    std::vector<float> twists;   // by point: joint j-1's twist multiplier (per radian of twist); zero for j < 2
};

// Solves a guide's groom-space points (at least 3) for gravity `gravity` (per unit mass); `fallback` is the root's normal.
bool SolveRodRest(std::span<const Float3> points, Float3 gravity, Float3 fallback, RodRest& rest);

// The largest force per unit mass left at a free point, and the largest generalized force left on a frame's turn,
// when the rest state's multipliers and gravity are added at the groomed shape: what the statics did not balance.
struct RodRestResidual {
    float force = 0.0f;
    float torque = 0.0f;
};
RodRestResidual RodRestResidualAt(std::span<const Float3> points, Float3 gravity, Float3 fallback, const RodRest& rest);

// Appends one HairGuideRodRest row per point; and back.
void PackRodRest(const RodRest& rest, std::vector<HairGuideRodRest>& rows);
RodRest UnpackRodRest(std::span<const HairGuideRodRest> rows);

} // namespace br::hair
