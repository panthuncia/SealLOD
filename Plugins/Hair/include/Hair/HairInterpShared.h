#ifndef BR_HAIR_INTERP_SHARED_H
#define BR_HAIR_INTERP_SHARED_H

// Physically guided interpolation of render strands (step S8b; Hsu, Wang, Pan, Gao, Yuksel and Wu 2024, "Real-Time
// Physically Guided Hair Interpolation"), written once for C++ and HLSL like HairRodShared.h: the evaluate pass
// (hairSelectEvaluate.hlsl) and HairGroomCheck's CPU interpolation run this same text.
//
// A render strand is rebuilt from its root to its tip, one segment at a time, in one Gauss-Seidel sweep. Segment i gets
// the frame Q_i (a unit quaternion from the groom's rest space to the world, as the rod's frames are) that balances
//
// - its bend toward a preferred frame P, the frame before it turned by what its guides' joints turned there, and
// - a normalized force s acting on its far end: the drift correction toward where frame skinning puts that end, and a
//   penalty pushing it out of the colliders,
//
// and its far end is x_{i+1} = x_i + l_i Q_i t_i, with l_i and t_i its rest length and rest direction. The strand keeps
// its own rest shape (its curl) and its own arc length; nothing is stored for it beyond its rest points.
//
// Rest Darboux vectors. Hsu et al. measure bend and twist as q_i* q_{i+1} against its rest value q0_i* q0_{i+1}, with
// q the segments' material frames. With Q_i = q_i q0_i* (the rod's frames are of this kind: rest space to world), that
// difference has the norm of Q_i* Q_{i+1} - 1, so in this form every rest Darboux vector is the identity and the rest
// shape lives in the rest directions t_i, which the strand's stored points already give.
//
// The local solve (their Eq. 15-17, with Theorem 4.1 for a rest direction t that is not a frame axis). Maximize
// 4 P.q + s.(q t q*) over unit q (bend weight 4 per segment, so that a small force s across the segment turns it by |s|
// radians). The second term is q^T M q with M q = -s q t (quaternion products of the pure quaternions s and t); M is
// symmetric and (2M)^2 = 4 |s|^2 I, so (2M - lambda I)^-1 = (2M + lambda I) / (4 |s|^2 - lambda^2) and
// q is proportional to (lambda I + 2M) P. lambda = 2 |s| + 4 is their over-estimate of the multiplier (the largest
// eigenvalue plus the bend weight): it always gives the maximum and slightly under-turns a large force.
//
// Guides have no shear (the rod is unshearable), so what a guide gives its strands is its joints' turns: joint k's world
// rotation R_k = Q_k Q_{k-1}*, as a rotation vector per unit of curve parameter, interpolated along the guide by
// parameter and over the strand's guides by weight. HAIR_PGI_TRANSFER_ROTATION puts it into P (P = R Q_{i-1}).
// HAIR_PGI_TRANSFER_FORCE turns its bend into the force that, acting on the guide's own segment, gives that turn
// (HairPgiForceFromTurn), and applies the force to the strand's own segment; the twist goes into P.
// HAIR_PGI_TRANSFER_FRAMES (an option on the GPU) takes the turn of the guides' interpolated frames between the middles of
// two segments instead. The evaluate pass uses ROTATION by default (docs/hair.md, "Render strands by guided interpolation
// (S8b)", has the comparison).

#include "Hair/HairRodShared.h"

#ifdef __cplusplus
namespace br::hair {
#endif

#define HAIR_PGI_TRANSFER_ROTATION 0u
#define HAIR_PGI_TRANSFER_FORCE 1u
#define HAIR_PGI_TRANSFER_FRAMES 2u

// The most times a segment is solved again for the penalty.
#define HAIR_PGI_PENALTY_SOLVES 2u

// The bend weight of the local solve (see above).
#define HAIR_PGI_BEND_WEIGHT 4.0f
// Force transfer: a guide joint's bend is converted only up to this tangent of half its angle (about 84 degrees).
#define HAIR_PGI_MAX_HALF_TURN_TAN 0.9f

// The rotation vector of a unit quaternion (axis times angle, the shorter way round).
HAIR_SHARED_INLINE float3 HairQuatRotationVector(HairQuat q)
{
    const float sign = q.w < 0.0f ? -1.0f : 1.0f;
    const float3 v = q.v * sign;
    const float s = HAIR_SF_SQRT(HAIR_SF_DOT(v, v));
    if (s < 1.0e-8f) {
        return v * 2.0f;
    }
    return v * (2.0f * HAIR_ROD_ATAN2(s, q.w * sign) / s);
}

HAIR_SHARED_INLINE HairQuat HairQuatFromRotationVector(float3 r)
{
    const float angle = HAIR_SF_SQRT(HAIR_SF_DOT(r, r));
    if (angle < 1.0e-8f) {
        return HairQuatNormalize(HairQuatMake(r * 0.5f, 1.0f));
    }
    return HairQuatAxisAngle(r * (1.0f / angle), angle);
}

// A guide joint's turn: frame k against frame k-1, as a world rotation vector.
HAIR_SHARED_INLINE float3 HairPgiJointTurn(HairQuat before, HairQuat frame)
{
    return HairQuatRotationVector(HairQuatMul(frame, HairQuatConjugate(before)));
}

// Force transfer: the force that turns a segment whose preferred direction is `direction` (unit) by the bend part of
// `turn` (a rotation vector) in the local solve below, and the turn's twist about `direction`.
HAIR_SHARED_INLINE float3 HairPgiForceFromTurn(float3 turn, float3 direction, HAIR_SF_OUT(float) twist)
{
    twist = HAIR_SF_DOT(turn, direction);
    const float3 bend = turn - direction * twist;
    const float angle = HAIR_SF_SQRT(HAIR_SF_DOT(bend, bend));
    if (angle < 1.0e-8f) {
        return HAIR_SF_CROSS(bend, direction);
    }
    // tan(angle / 2) = |s| / (|s| + 2) for lambda = 2 |s| + 4 and s across the segment.
    float t = HAIR_ROD_SIN(0.5f * angle) / HAIR_ROD_COS(0.5f * angle);
    t = t > HAIR_PGI_MAX_HALF_TURN_TAN ? HAIR_PGI_MAX_HALF_TURN_TAN : t;
    const float size = 2.0f * t / (1.0f - t);
    return HAIR_SF_CROSS(bend * (1.0f / angle), direction) * size;
}

// The local solve: the frame that balances the bend toward `preferred` against the normalized force `force` on the
// segment's far end, for a segment of rest direction `rest` (unit, groom space).
HAIR_SHARED_INLINE HairQuat HairPgiSolveSegment(HairQuat preferred, float3 rest, float3 force)
{
    const HairQuat sq = HairQuatMul(HairQuatMul(HairQuatMake(force, 0.0f), preferred), HairQuatMake(rest, 0.0f));
    const float lambda = 2.0f * HAIR_SF_SQRT(HAIR_SF_DOT(force, force)) + HAIR_PGI_BEND_WEIGHT;
    return HairQuatNormalize(HairQuatMake(preferred.v * lambda - sq.v * 2.0f, preferred.w * lambda - sq.w * 2.0f));
}

// The drift correction's force (their Eq. 22): the segment from `position` toward `target` (where frame skinning puts its
// far end), against the direction the preferred frame gives it, per unit of its length.
HAIR_SHARED_INLINE float3 HairPgiDriftForce(float3 position, float3 target, float3 preferredDirection, float length)
{
    return (target - position) * (1.0f / HAIR_SF_MAX(length, 1.0e-9f)) - preferredDirection;
}

// The penalty's force (their Eq. 19-20): out along the collider's normal, by the depth below `margin` over the segment's
// length, times `gain` (1: in the small-angle limit the end comes back to the margin).
HAIR_SHARED_INLINE float3 HairPgiPenaltyForce(float gap, float3 normal, float margin, float gain, float length)
{
    return normal * (gain * (margin - gap) / HAIR_SF_MAX(length, 1.0e-9f));
}

#ifdef __cplusplus
} // namespace br::hair
#endif

#endif // BR_HAIR_INTERP_SHARED_H
