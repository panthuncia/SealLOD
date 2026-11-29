#ifndef BR_HAIR_BEND_ROW_SHARED_H
#define BR_HAIR_BEND_ROW_SHARED_H

// The bend constraint of a guide point and the three rows (two bend, one stretch) it adds to the rod solver's banded
// solve, written once for C++ and HLSL: HairRodShared.h builds the rod's rows from these, and the shader and HairCoreTests'
// CPU version of the solver use this same text. Like HairBsdfShared.h the bodies use only spellings both languages have.
// (The HAIR_SF_ prefix of the spellings is historical: the sag-free solver of stage 2, deleted in step S1, wrote them.)
//
// Point i >= 2 of a guide has one bend constraint over itself, its parent p = i-1 and grandparent g = i-2:
//   C = x_i - x_p - o,  o = the rest offset turned by the smallest rotation that takes the reference direction of
//                         segment (g, p) to its current direction
// (the rod solver's reference direction is the parent segment's material frame at the substep's start). Its gradient is
// the identity at x_i, -(I + M) at x_p and M at x_g, M being how o turns with the parent segment (HairSfTurnGradient).
// The solver takes the two components of C across the goal direction o / |o| (B^T C with B two unit vectors across it):
// the component along it is the segment's length, which the stretch row holds. So a constraint is two rows, each a
// vector at x_i, x_p and x_g.

#ifdef __cplusplus
#include "Hair/HairMath.h"

#include <cmath>

#define HAIR_SHARED_INLINE inline
#define HAIR_SF_DOT(a, b) Dot(a, b)
#define HAIR_SF_CROSS(a, b) Cross(a, b)
#define HAIR_SF_SQRT(x) std::sqrt(x)
#define HAIR_SF_ABS(x) std::abs(x)
#define HAIR_SF_MAX(a, b) ((a) > (b) ? (a) : (b))
#define HAIR_SF_FLOAT3(x, y, z) Float3{ x, y, z }
#define HAIR_SF_OUT(type) type&
#define HAIR_SF_ATAN2(y, x) std::atan2(y, x)

namespace br::hair {
using float3 = Float3;
#else
#ifndef HAIR_SHARED_INLINE
#define HAIR_SHARED_INLINE
#endif
#define HAIR_SF_DOT(a, b) dot(a, b)
#define HAIR_SF_CROSS(a, b) cross(a, b)
#define HAIR_SF_SQRT(x) sqrt(x)
#define HAIR_SF_ABS(x) abs(x)
#define HAIR_SF_MAX(a, b) max(a, b)
#define HAIR_SF_FLOAT3(x, y, z) float3(x, y, z)
#define HAIR_SF_OUT(type) out type
#define HAIR_SF_ATAN2(y, x) atan2(y, x)
#endif

// The stretch rows' compliance, s^2: small, for the rest tension's sake (the sag-free rest state shortens a segment's rest
// length by this times its tension); the stretch solve that follows the combined one holds segments at their full rest
// length.
#define HAIR_ROD_STRETCH_COMPLIANCE 1.0e-9f

// One bend constraint, linearized: its two rows (at x_i, at the parent, at the grandparent) and its value.
struct HairBendRow {
    float3 point0;
    float3 point1;
    float3 parent0;
    float3 parent1;
    float3 grand0;
    float3 grand1;
    float value0;
    float value1;
    float3 goal;      // the turned rest offset o (the rod solver's twist torque needs it)
    float3 direction; // the parent segment's current direction
};

HAIR_SHARED_INLINE float3 HairSfNormalize(float3 v, float3 fallback)
{
    const float lengthSquared = HAIR_SF_DOT(v, v);
    return lengthSquared > 1.0e-20f ? v * (1.0f / HAIR_SF_SQRT(lengthSquared)) : fallback;
}

// hairCommon.hlsli's HairRotateBetween: `v` turned by the smallest rotation that takes unit `from` to unit `to`.
HAIR_SHARED_INLINE float3 HairSfRotateBetween(float3 from, float3 to, float3 v)
{
    float3 axis = HAIR_SF_CROSS(from, to);
    float w = 1.0f + HAIR_SF_DOT(from, to);
    if (w < 1.0e-4f) {
        const float3 helper = HAIR_SF_ABS(from.x) < 0.9f ? HAIR_SF_FLOAT3(1.0f, 0.0f, 0.0f) : HAIR_SF_FLOAT3(0.0f, 1.0f, 0.0f);
        const float3 across = HairSfNormalize(HAIR_SF_CROSS(from, helper), helper);
        return across * (2.0f * HAIR_SF_DOT(across, v)) - v;
    }
    const float scale = 1.0f / HAIR_SF_SQRT(HAIR_SF_DOT(axis, axis) + w * w);
    axis = axis * scale;
    w *= scale;
    return v + HAIR_SF_CROSS(axis, HAIR_SF_CROSS(axis, v) + v * w) * 2.0f;
}

// Two unit vectors across the unit vector n. Any pair will do (the solve does not depend on which), but the same
// inputs must give the same pair: the forward and back sweeps both build it.
HAIR_SHARED_INLINE void HairSfAcross(float3 n, HAIR_SF_OUT(float3) b0, HAIR_SF_OUT(float3) b1)
{
    const float3 helper = HAIR_SF_ABS(n.y) < 0.9f ? HAIR_SF_FLOAT3(0.0f, 1.0f, 0.0f) : HAIR_SF_FLOAT3(1.0f, 0.0f, 0.0f);
    b0 = HairSfNormalize(HAIR_SF_CROSS(helper, n), HAIR_SF_FLOAT3(1.0f, 0.0f, 0.0f));
    b1 = HAIR_SF_CROSS(n, b0);
}

// u^T d(R o)/dd for R the smallest rotation from unit r to unit d (R = I + [v]x + [v]x^2 / (1 + c), v = r x d,
// c = r . d), o fixed: the gradient over the parent segment's direction of u . (R o), including the turn about d that a
// change of d brings when d is away from r. Not yet projected across d.
HAIR_SHARED_INLINE float3 HairSfTurnGradient(float3 r, float3 d, float3 o, float3 u)
{
    const float3 v = HAIR_SF_CROSS(r, d);
    const float onePlusC = 1.0f + HAIR_SF_DOT(r, d);
    const float3 first = HAIR_SF_CROSS(HAIR_SF_CROSS(o, u), r);
    if (onePlusC < 0.1f) {
        // Near half a turn from the rest direction the smallest rotation, and its twist, are ill defined: keep the part
        // that holds near the rest direction, about the turned offset (hairSimulate.hlsl's M).
        return HAIR_SF_CROSS(HAIR_SF_CROSS(HairSfRotateBetween(r, d, o), u), d);
    }
    const float3 vo = HAIR_SF_CROSS(v, o);
    const float3 second = (HAIR_SF_CROSS(HAIR_SF_CROSS(vo, u), r) + HAIR_SF_CROSS(HAIR_SF_CROSS(o, HAIR_SF_CROSS(u, v)), r)) * (1.0f / onePlusC);
    const float third = HAIR_SF_DOT(u, HAIR_SF_CROSS(v, vo)) / (onePlusC * onePlusC);
    return first + second - r * third;
}

// The bend constraint of a point at `x`, with parent and grandparent, from the reference direction of the parent segment
// (unit) and the offset to turn with it: the rod solver's are its parent's material frame at the substep's start
// (hairRod.hlsli).
//
// `exact` (step S4b): the rows are the exact gradient of the bend energy |C across the goal|^2 / (2 alpha). Without it
// they are the derivatives of the two values across a fixed pair of directions (Gauss-Newton): they leave out that the
// pair turns with the goal, so the force -J^T C / alpha is not the gradient of any energy (S0's derivative checks) and
// can feed a prestressed strand energy round a cycle. With C = s - o, s = x - parent and o = |o| o^, the value b . C has
// the extra term (s . o^ - |o|) (-b . do^) from the pair's turn (the pair's turn about o^ itself cancels between the
// two rows in the energy's gradient), and do^ = do / |o|: so the goal's part of the rows (at the grandparent, and its
// share at the parent) is scaled by (o^ . s) / |o|, which is 1 at the goal and falls as the point leaves it.
HAIR_SHARED_INLINE HairBendRow HairMakeBendRowExact(float3 x, float3 parent, float3 grand, float3 restDirection, float3 restOffset, bool exact)
{
    const float3 parentSegment = parent - grand;
    const float parentLength = HAIR_SF_MAX(HAIR_SF_SQRT(HAIR_SF_DOT(parentSegment, parentSegment)), 1.0e-9f);
    const float3 direction = HairSfNormalize(parentSegment, restDirection);
    const float3 offset = HairSfRotateBetween(restDirection, direction, restOffset);
    float3 b0;
    float3 b1;
    HairSfAcross(HairSfNormalize(offset, direction), b0, b1);
    const float3 c = x - parent - offset;
    HairBendRow row;
    row.point0 = b0;
    row.point1 = b1;
    // d(R o)/dx_g = -d(R o)/dx_p = -(I - d d^T) d(R o)/dd / L.
    const float3 g0 = HairSfTurnGradient(restDirection, direction, restOffset, b0);
    const float3 g1 = HairSfTurnGradient(restDirection, direction, restOffset, b1);
    float goalScale = 1.0f / parentLength;
    if (exact) {
        const float offsetLength = HAIR_SF_SQRT(HAIR_SF_DOT(offset, offset));
        goalScale *= offsetLength > 1.0e-12f ? HAIR_SF_DOT(offset, x - parent) / (offsetLength * offsetLength) : 1.0f;
    }
    row.grand0 = (g0 - direction * HAIR_SF_DOT(direction, g0)) * goalScale;
    row.grand1 = (g1 - direction * HAIR_SF_DOT(direction, g1)) * goalScale;
    row.parent0 = HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f) - b0 - row.grand0;
    row.parent1 = HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f) - b1 - row.grand1;
    row.value0 = HAIR_SF_DOT(b0, c);
    row.value1 = HAIR_SF_DOT(b1, c);
    row.goal = offset;
    row.direction = direction;
    return row;
}

HAIR_SHARED_INLINE HairBendRow HairMakeBendRowFrom(float3 x, float3 parent, float3 grand, float3 restDirection, float3 restOffset)
{
    return HairMakeBendRowExact(x, parent, grand, restDirection, restOffset, false);
}

// The fold-aware bend constraint (step S4c, hair.sim rod_fold; docs/hair.md, "Lingering fixes (S4c)"). The rows above
// measure the segment s across its goal o^ (|s| sin theta, theta the turn from the goal), so their energy
// |s|^2 sin^2(theta) / (2 alpha) is as small at a segment turned right back (theta = 180 degrees) as at the goal, and a
// guide folded back on itself at a joint stays there. These rows measure the turn itself: r = l theta q^ (q = s - o^ f the
// segment across the goal, f = o^ . s, q^ = q / |q|, l the segment's rest length), whose energy l^2 theta^2 / (2 alpha) is
// a circular arc's, EI theta^2 / (2 l), at any turn: the same as the rows above for small turns, the largest at a
// reversal, and pushing a reversed segment forward with the full force l^2 theta / alpha (the rows above push with
// nothing). As two rows across the goal: r_k = rho b_k . (s - o^ f), rho = l theta / |q|, the pair (b0, b1) held: with
// o^ f in the value, the rows' derivative through the goal is the exact gradient of the energy (the pair's own turn
// cancels between the two rows, as for HairMakeBendRowExact). theta = atan2(|q|, f); rho depends on |s| and f, and its
// derivatives are taken as series where |q| << f. The direction q^ is undefined at an exact reversal only (|q| is held
// at HAIR_ROD_FOLD_ACROSS_FLOOR of |s| there). Bergou et al. 2008's curvature 2 tan(theta / 2) was the other candidate:
// it also charges a reversal (without bound), but is 1.6 times the arc's energy at 90 degrees and 8 times at 150.
#define HAIR_ROD_FOLD_ACROSS_FLOOR 1.0e-4f
#define HAIR_ROD_FOLD_SERIES 0.05f

// theta / |q| for a segment of length `length` with `along` = f and `across` = |q| (theta = atan2(across, along)), and
// its derivatives in f and |s| (the segment's length) at fixed other: what rho is over l.
HAIR_SHARED_INLINE float HairRodTurnRatio(float along, float across, float length, HAIR_SF_OUT(float) byAlong, HAIR_SF_OUT(float) byLength)
{
    if (along > 0.0f && across < HAIR_ROD_FOLD_SERIES * along) {
        const float t = across / along;
        const float t2 = t * t;
        byAlong = (t2 * 0.2f - 1.0f / 3.0f) / (along * along);
        byLength = (t2 * (2.0f / 15.0f) - 2.0f / 3.0f) / (length * along);
        return (1.0f - t2 * (1.0f / 3.0f) + t2 * t2 * 0.2f) / along;
    }
    const float theta = HAIR_SF_ATAN2(across, along);
    const float ratio = theta / across;
    byAlong = (ratio * along - 1.0f) / (across * across);
    byLength = (along / length - ratio * length) / (across * across);
    return ratio;
}

// The fold-aware bend rows of a point (the arguments as HairMakeBendRowExact's, and the segment's rest length).
HAIR_SHARED_INLINE HairBendRow HairMakeBendRowFold(float3 x, float3 parent, float3 grand, float3 restDirection, float3 restOffset, float restLength)
{
    const float3 parentSegment = parent - grand;
    const float parentLength = HAIR_SF_MAX(HAIR_SF_SQRT(HAIR_SF_DOT(parentSegment, parentSegment)), 1.0e-9f);
    const float3 direction = HairSfNormalize(parentSegment, restDirection);
    const float3 offset = HairSfRotateBetween(restDirection, direction, restOffset);
    const float offsetLength = HAIR_SF_MAX(HAIR_SF_SQRT(HAIR_SF_DOT(offset, offset)), 1.0e-12f);
    const float3 goal = offset * (1.0f / offsetLength);
    float3 b0;
    float3 b1;
    HairSfAcross(goal, b0, b1);
    const float3 s = x - parent;
    const float length = HAIR_SF_MAX(HAIR_SF_SQRT(HAIR_SF_DOT(s, s)), 1.0e-12f);
    const float along = HAIR_SF_DOT(goal, s);
    const float3 q = s - goal * along;
    const float across = HAIR_SF_MAX(HAIR_SF_SQRT(HAIR_SF_DOT(q, q)), HAIR_ROD_FOLD_ACROSS_FLOOR * length);
    float byAlong;
    float byLength;
    const float ratio = HairRodTurnRatio(along, across, length, byAlong, byLength);
    const float rho = restLength * ratio;
    const float n0 = HAIR_SF_DOT(b0, q);
    const float n1 = HAIR_SF_DOT(b1, q);
    // d r_k = rho (b_k . ds - f b_k . do^) + n_k l (byLength s^ . ds + byAlong (o^ . ds + s . do^)).
    const float3 radial = s * (restLength * byLength / length) + goal * (restLength * byAlong);
    HairBendRow row;
    row.point0 = b0 * rho + radial * n0;
    row.point1 = b1 * rho + radial * n1;
    // Through the goal: u_k . do, do^ = do / |o|, u_k = (n_k l byAlong s - rho f b_k) / |o|; d(R o)/dx_g = -(I - d d^T) d(R o)/dd / L.
    const float3 turnB0 = HairSfTurnGradient(restDirection, direction, restOffset, b0);
    const float3 turnB1 = HairSfTurnGradient(restDirection, direction, restOffset, b1);
    const float3 turnS = HairSfTurnGradient(restDirection, direction, restOffset, s);
    const float scale = 1.0f / (offsetLength * parentLength);
    const float3 g0 = (turnS * (n0 * restLength * byAlong) - turnB0 * (rho * along)) * scale;
    const float3 g1 = (turnS * (n1 * restLength * byAlong) - turnB1 * (rho * along)) * scale;
    row.grand0 = HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f) - (g0 - direction * HAIR_SF_DOT(direction, g0));
    row.grand1 = HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f) - (g1 - direction * HAIR_SF_DOT(direction, g1));
    row.parent0 = HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f) - row.point0 - row.grand0;
    row.parent1 = HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f) - row.point1 - row.grand1;
    row.value0 = rho * n0;
    row.value1 = rho * n1;
    row.goal = offset;
    row.direction = direction;
    return row;
}

// The rows a point i >= 2 adds to the solve: its bend constraint's two rows and the stretch row of segment (i-1, i), each
// a vector at the point, its parent and its grandparent (a 3x3 block each, rows as below), and the three values. The
// stretch row's rest length is `restLength - lengthShift` (the sag-free rest state holds a segment's rest tension t by
// a stretch compliance alpha_s and a rest length shorter by alpha_s t).
struct HairBlock3 {
    float3 r0;
    float3 r1;
    float3 r2;
};

struct HairSolveRows {
    HairBlock3 own; // at the point itself ("point" is a word HLSL keeps)
    HairBlock3 parent;
    HairBlock3 grand;
    float3 value;
    float3 goal;      // HairBendRow's
    float3 direction;
};

// From a bend row and the segment's rest vector (its direction is the stretch row's when the segment has no length).
HAIR_SHARED_INLINE HairSolveRows HairMakeSolveRowsFrom(HairBendRow bend, float3 x, float3 parent, float3 restSegment, float lengthShift, float3 fallback)
{
    const float3 segment = x - parent;
    const float length = HAIR_SF_SQRT(HAIR_SF_DOT(segment, segment));
    const float3 e = HairSfNormalize(segment, HairSfNormalize(restSegment, fallback));
    const float3 zero = HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f);
    HairSolveRows rows;
    rows.own.r0 = bend.point0;
    rows.own.r1 = bend.point1;
    rows.own.r2 = e;
    rows.parent.r0 = bend.parent0;
    rows.parent.r1 = bend.parent1;
    rows.parent.r2 = zero - e;
    rows.grand.r0 = bend.grand0;
    rows.grand.r1 = bend.grand1;
    rows.grand.r2 = zero;
    rows.value = HAIR_SF_FLOAT3(bend.value0, bend.value1, length - HAIR_SF_SQRT(HAIR_SF_DOT(restSegment, restSegment)) + lengthShift);
    rows.goal = bend.goal;
    rows.direction = bend.direction;
    return rows;
}

#ifdef __cplusplus
} // namespace br::hair
#endif

#endif // BR_HAIR_BEND_ROW_SHARED_H
