#ifndef BR_HAIR_SAG_FREE_SHARED_H
#define BR_HAIR_SAG_FREE_SHARED_H

// The `sagfree` solver's bend constraint and the 2x2 blocks of its banded solve, written once for C++ and HLSL: the
// simulate pass includes it through hairSagFree.hlsli, the builder's sag-free solve (HairSagFree.cpp) and HairCoreTests'
// CPU version of the solver use this same text. Like HairBsdfShared.h the bodies use only spellings both languages have.
//
// Point i >= 2 of a guide has one bend constraint over itself, its parent p = i-1 and grandparent g = i-2:
//   C = x_i - x_p - o,  o = the rest offset (rigid_i - rigid_p, plus the sag-free shift) turned by the smallest rotation
//                         that takes the rest direction of segment (g, p) to its current direction
// (hairSimulate.hlsl's bend, which keeps a strand's curvature and its turn about itself in the root's frame). Its
// gradient is the identity at x_i, -(I + M) at x_p and M at x_g, M being how o turns with the parent segment
// (HairSfTurnGradient; hairSimulate.hlsl's bend takes the part of it that holds when the parent segment is near its rest
// direction, M v = ((d x v) x o) / L, d the parent segment's direction and L its length). The solver takes the two components of C
// across the goal direction o / |o| (B^T C with B two unit vectors across it): the component along it is the segment's
// length, which the stretch solve holds. So a constraint is two rows, each a vector at x_i, x_p and x_g.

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
#endif

// The stretch rows' compliance, s^2: small, for the rest tension's sake (above); the stretch solve that follows the
// combined one holds segments at their full rest length.
#define HAIR_SAGFREE_STRETCH_COMPLIANCE 1.0e-9f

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

// The bend constraint of a point at `x`, with parent and grandparent, and the same three in the rigid pose. `shift` is
// the sag-free shift of the rest offset in the rigid pose's frame (bend compliance times the turned rest multiplier).
// `fallback` is a direction for a parent segment of no length (the root's normal).
// The same from the reference direction of the parent segment (unit) and the offset to turn with it: the sagfree
// solver's are the rigid pose's, the rod solver's its parent's material frame at the substep's start (hairRod.hlsli).
HAIR_SHARED_INLINE HairBendRow HairMakeBendRowFrom(float3 x, float3 parent, float3 grand, float3 restDirection, float3 restOffset)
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
    row.grand0 = (g0 - direction * HAIR_SF_DOT(direction, g0)) * (1.0f / parentLength);
    row.grand1 = (g1 - direction * HAIR_SF_DOT(direction, g1)) * (1.0f / parentLength);
    row.parent0 = HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f) - b0 - row.grand0;
    row.parent1 = HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f) - b1 - row.grand1;
    row.value0 = HAIR_SF_DOT(b0, c);
    row.value1 = HAIR_SF_DOT(b1, c);
    row.goal = offset;
    row.direction = direction;
    return row;
}

HAIR_SHARED_INLINE HairBendRow HairMakeBendRow(float3 x, float3 parent, float3 grand, float3 rigid, float3 rigidParent, float3 rigidGrand,
    float3 shift, float3 fallback)
{
    return HairMakeBendRowFrom(x, parent, grand, HairSfNormalize(rigidParent - rigidGrand, fallback), rigid - rigidParent + shift);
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

HAIR_SHARED_INLINE HairSolveRows HairMakeSolveRows(float3 x, float3 parent, float3 grand, float3 rigid, float3 rigidParent, float3 rigidGrand,
    float3 shift, float lengthShift, float3 fallback)
{
    const HairBendRow bend = HairMakeBendRow(x, parent, grand, rigid, rigidParent, rigidGrand, shift, fallback);
    return HairMakeSolveRowsFrom(bend, x, parent, rigid - rigidParent, lengthShift, fallback);
}

// The block two points' rows make at a point they share: u v^T, entry (r, c) = u_r . v_c.
HAIR_SHARED_INLINE HairBlock3 HairBlockOuter(HairBlock3 u, HairBlock3 v)
{
    HairBlock3 b;
    b.r0 = HAIR_SF_FLOAT3(HAIR_SF_DOT(u.r0, v.r0), HAIR_SF_DOT(u.r0, v.r1), HAIR_SF_DOT(u.r0, v.r2));
    b.r1 = HAIR_SF_FLOAT3(HAIR_SF_DOT(u.r1, v.r0), HAIR_SF_DOT(u.r1, v.r1), HAIR_SF_DOT(u.r1, v.r2));
    b.r2 = HAIR_SF_FLOAT3(HAIR_SF_DOT(u.r2, v.r0), HAIR_SF_DOT(u.r2, v.r1), HAIR_SF_DOT(u.r2, v.r2));
    return b;
}

HAIR_SHARED_INLINE HairBlock3 HairBlockAdd(HairBlock3 a, HairBlock3 b)
{
    HairBlock3 r;
    r.r0 = a.r0 + b.r0;
    r.r1 = a.r1 + b.r1;
    r.r2 = a.r2 + b.r2;
    return r;
}

HAIR_SHARED_INLINE HairBlock3 HairBlockSub(HairBlock3 a, HairBlock3 b)
{
    HairBlock3 r;
    r.r0 = a.r0 - b.r0;
    r.r1 = a.r1 - b.r1;
    r.r2 = a.r2 - b.r2;
    return r;
}

HAIR_SHARED_INLINE HairBlock3 HairBlockTranspose(HairBlock3 a)
{
    HairBlock3 r;
    r.r0 = HAIR_SF_FLOAT3(a.r0.x, a.r1.x, a.r2.x);
    r.r1 = HAIR_SF_FLOAT3(a.r0.y, a.r1.y, a.r2.y);
    r.r2 = HAIR_SF_FLOAT3(a.r0.z, a.r1.z, a.r2.z);
    return r;
}

HAIR_SHARED_INLINE float3 HairBlockApply(HairBlock3 a, float3 v)
{
    return HAIR_SF_FLOAT3(HAIR_SF_DOT(a.r0, v), HAIR_SF_DOT(a.r1, v), HAIR_SF_DOT(a.r2, v));
}

// a b
HAIR_SHARED_INLINE HairBlock3 HairBlockMul(HairBlock3 a, HairBlock3 b)
{
    const HairBlock3 t = HairBlockTranspose(b);
    HairBlock3 r;
    r.r0 = HAIR_SF_FLOAT3(HAIR_SF_DOT(a.r0, t.r0), HAIR_SF_DOT(a.r0, t.r1), HAIR_SF_DOT(a.r0, t.r2));
    r.r1 = HAIR_SF_FLOAT3(HAIR_SF_DOT(a.r1, t.r0), HAIR_SF_DOT(a.r1, t.r1), HAIR_SF_DOT(a.r1, t.r2));
    r.r2 = HAIR_SF_FLOAT3(HAIR_SF_DOT(a.r2, t.r0), HAIR_SF_DOT(a.r2, t.r1), HAIR_SF_DOT(a.r2, t.r2));
    return r;
}

HAIR_SHARED_INLINE HairBlock3 HairBlockDiagonal(float3 d)
{
    HairBlock3 r;
    r.r0 = HAIR_SF_FLOAT3(d.x, 0.0f, 0.0f);
    r.r1 = HAIR_SF_FLOAT3(0.0f, d.y, 0.0f);
    r.r2 = HAIR_SF_FLOAT3(0.0f, 0.0f, d.z);
    return r;
}

// The banded system is factored by block Cholesky, A = L L^T, L block lower triangular with bandwidth two: for each
// point, the lower triangular factor of its diagonal block (L_ii) and the blocks L(i, i-1) and L(i, i-2). It is scalar
// Cholesky done three rows at a time, so it keeps that method's stability on SPD systems, which matters: the system is
// badly conditioned (bend's rows are second differences along the strand, and the compliances are small), and an LDL^T
// with explicit 3x3 inverses lost the solution in float.

// The lower triangular Cholesky factor of a symmetric positive definite block (its upper part zero).
HAIR_SHARED_INLINE HairBlock3 HairBlockCholesky(HairBlock3 a)
{
    const float l00 = HAIR_SF_SQRT(HAIR_SF_MAX(a.r0.x, 1.0e-30f));
    const float l10 = a.r1.x / l00;
    const float l20 = a.r2.x / l00;
    const float l11 = HAIR_SF_SQRT(HAIR_SF_MAX(a.r1.y - l10 * l10, 1.0e-30f));
    const float l21 = (a.r2.y - l20 * l10) / l11;
    const float l22 = HAIR_SF_SQRT(HAIR_SF_MAX(a.r2.z - l20 * l20 - l21 * l21, 1.0e-30f));
    HairBlock3 l;
    l.r0 = HAIR_SF_FLOAT3(l00, 0.0f, 0.0f);
    l.r1 = HAIR_SF_FLOAT3(l10, l11, 0.0f);
    l.r2 = HAIR_SF_FLOAT3(l20, l21, l22);
    return l;
}

// L y = b and L^T x = y for a lower triangular block L.
HAIR_SHARED_INLINE float3 HairLowerSolve(HairBlock3 l, float3 b)
{
    const float y0 = b.x / l.r0.x;
    const float y1 = (b.y - l.r1.x * y0) / l.r1.y;
    const float y2 = (b.z - l.r2.x * y0 - l.r2.y * y1) / l.r2.z;
    return HAIR_SF_FLOAT3(y0, y1, y2);
}

HAIR_SHARED_INLINE float3 HairUpperSolve(HairBlock3 l, float3 y)
{
    const float x2 = y.z / l.r2.z;
    const float x1 = (y.y - l.r2.y * x2) / l.r1.y;
    const float x0 = (y.x - l.r1.x * x1 - l.r2.x * x2) / l.r0.x;
    return HAIR_SF_FLOAT3(x0, x1, x2);
}

// B L^-T: each row b of B becomes x with L x = b.
HAIR_SHARED_INLINE HairBlock3 HairRightSolveTransposed(HairBlock3 b, HairBlock3 l)
{
    HairBlock3 r;
    r.r0 = HairLowerSolve(l, b.r0);
    r.r1 = HairLowerSolve(l, b.r1);
    r.r2 = HairLowerSolve(l, b.r2);
    return r;
}

// One point of the forward sweep: from its blocks (diagonal, with the point before, with the point two before) and its
// right side, and the factors of the two points before (their diagonal factors, L(i-1, i-2), and their forward
// solutions y), the point's L(i, i-1), L_ii and y_i.
HAIR_SHARED_INLINE void HairFactorRow(HairBlock3 diagonal, HairBlock3 nearBlock, HairBlock3 farBlock, float3 rhs, HairBlock3 lDiag1,
    HairBlock3 lBefore1, float3 y1, HairBlock3 lDiag2, float3 y2, HAIR_SF_OUT(HairBlock3) lNear, HAIR_SF_OUT(HairBlock3) lDiag, HAIR_SF_OUT(float3) y)
{
    const HairBlock3 lFar = HairRightSolveTransposed(farBlock, lDiag2);
    lNear = HairRightSolveTransposed(HairBlockSub(nearBlock, HairBlockMul(lFar, HairBlockTranspose(lBefore1))), lDiag1);
    const HairBlock3 schur = HairBlockSub(HairBlockSub(diagonal, HairBlockMul(lFar, HairBlockTranspose(lFar))), HairBlockMul(lNear, HairBlockTranspose(lNear)));
    lDiag = HairBlockCholesky(schur);
    y = HairLowerSolve(lDiag, rhs - HairBlockApply(lNear, y1) - HairBlockApply(lFar, y2));
}

// One point of the back sweep: its multipliers from its forward solution and the multipliers of the two points after.
// `farAfterT` is A(i+2, i)^T and `lNearAfter` L(i+1, i).
HAIR_SHARED_INLINE float3 HairBackRow(HairBlock3 lDiag, float3 y, HairBlock3 lNearAfter, float3 lambda1, HairBlock3 farAfterT, float3 lambda2)
{
    // L(i+2, i) = A(i+2, i) L_ii^-T, so L(i+2, i)^T lambda2 = L_ii^-1 A(i+2, i)^T lambda2.
    const float3 t = y - HairBlockApply(HairBlockTranspose(lNearAfter), lambda1) - HairLowerSolve(lDiag, HairBlockApply(farAfterT, lambda2));
    return HairUpperSolve(lDiag, t);
}

#ifdef __cplusplus
} // namespace br::hair
#endif

#endif // BR_HAIR_SAG_FREE_SHARED_H
