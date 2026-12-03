#ifndef BR_HAIR_ROD_SHARED_H
#define BR_HAIR_ROD_SHARED_H

// The `rod` solver's material frames, its rows and its block arithmetic, written once for C++ and HLSL like
// HairBendRowShared.h (whose spellings and bend rows it uses): hairRod.hlsli and HairCoreTests' CPU version run this same
// text.
//
// A guide is a Kirchhoff rod: an inextensible, unshearable Cosserat rod. Each segment k (points k and k+1) carries a
// material frame, kept as the unit quaternion Q_k that turns the groom's rest space into it: Q_k applied to the rest
// direction of segment k is the segment's direction (the frame is adapted), and the rest frames are the Bishop frames of
// the groomed strand (parallel transported from the root, so they have no twist). Between neighbouring frames the
// Darboux vector splits into bend (where segment k+1 points in frame k) and twist (frame k+1's turn about its tangent
// against frame k parallel transported to it): Bergou et al. 2008, sections 4 and 5; Kugelstadt and Schoemer 2016,
// section 5, for the Darboux vector of two quaternion frames.
//
// - Bend: point i >= 2 belongs at x_{i-1} + Q_{i-2} (rest offset of point i from its parent, plus the sag-free shift):
//   its parent segment's frame carries the rest offset, so the bend is measured against the neighbouring frame and not
//   against the root's (stage 2's sag-free solver's goal, which stopped being a good linearization once a curl was
//   pulled far from its rest shape). The rows are HairBendRowShared.h's, linearized about the frame's direction at the
//   substep's start.
// - Twist of joint k (frame k against frame k-1 transported across the joint) is a fourth row of point k+1 in the same
//   banded solve: with the frames carried by time-parallel transport while the points move, the twist still changes
//   with the points through the discrete holonomy (Bergou et al. 2008, section 6), and that row is how the twist energy
//   pushes on them (left out, any finite twist stiffness fed the strands energy).
// - The frames' turns about their segments have no inertia: the twist is quasistatic (Bergou et al. 2008, section 5:
//   twist waves are much faster than bending waves). After a substep the frames are carried to where their segments
//   went and turned by one Newton step of the energy over the turns, the points held: a tridiagonal system along the
//   strand (HairRodTwistLoad, HairRodTwistAngle).

#include "Hair/HairBendRowShared.h"

#ifdef __cplusplus
namespace br::hair {
#ifndef BR_HAIR_FLOAT4_DEFINED // HairRuntimeGPUTypes.h's too: whichever comes first defines it
#define BR_HAIR_FLOAT4_DEFINED
struct Float4 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};
#endif
inline Float4 operator+(Float4 a, Float4 b) { return { a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w }; }
inline Float4 operator-(Float4 a, Float4 b) { return { a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w }; }
inline Float4 operator*(Float4 a, float s) { return { a.x * s, a.y * s, a.z * s, a.w * s }; }
inline float Dot(Float4 a, Float4 b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
using float4 = Float4;
#define HAIR_ROD_FLOAT4(x, y, z, w) Float4{ x, y, z, w }
#define HAIR_ROD_SIN(x) std::sin(x)
#define HAIR_ROD_COS(x) std::cos(x)
#define HAIR_ROD_ATAN2(y, x) std::atan2(y, x)
#else
#define HAIR_ROD_FLOAT4(x, y, z, w) float4(x, y, z, w)
#define HAIR_ROD_SIN(x) sin(x)
#define HAIR_ROD_COS(x) cos(x)
#define HAIR_ROD_ATAN2(y, x) atan2(y, x)
#endif

// The twist compliance of a joint against the bend compliance, from the fibre's GJ / EI (the rod solver's
// `rod_twist_ratio`): with bend rows measured in length (the segment's length times the turn), a joint's bend stiffness
// is l^2 / alpha_b and its twist stiffness 1 / alpha_t.
HAIR_SHARED_INLINE float HairRodTwistCompliance(float bendCompliance, float twistRatio, float segmentLength)
{
    return bendCompliance / HAIR_SF_MAX(twistRatio * segmentLength * segmentLength, 1.0e-20f);
}

// A bend row's compliance from the solver's, which is for segments of HAIR_ROD_REFERENCE_LENGTH: the same fibre is
// stiffer per joint on a finer strand. With bend rows measured in length (l times the joint's turn) and unit point
// masses, a joint's bend energy EI turn^2 / (2 l) is |C|^2 / (2 alpha) for alpha = rho A l^4 / EI (Bergou et al. 2008's
// discrete bending energy, per point mass rho A l): so alpha goes with l^4. Without it the curly groom (half the
// straight groom's segment length) was sixteen times softer at the same setting, and its sag-free rest state unstable.
#define HAIR_ROD_REFERENCE_LENGTH 0.01f

HAIR_SHARED_INLINE float HairRodBendCompliance(float compliance, float segmentLength)
{
    const float r = segmentLength / HAIR_ROD_REFERENCE_LENGTH;
    return compliance * (r * r) * (r * r);
}

// Step S4f: the same for a segment whose chord `segmentLength` stands for `materialLength` of fibre. Every point is a unit
// mass standing for rho A L of fibre (L the material length a segment holds, the same for every segment of a strand
// resampled at equal arc length), and the row measures l times the turn (l the chord), so the joint's bend energy
// EI turn^2 / (2 L) is |C|^2 / (2 alpha) for alpha = rho A l^2 L^2 / EI: compliance (l / l_ref)^2 (L / l_ref)^2. With
// l = L it is HairRodBendCompliance. A chord much shorter than the fibre it stands for (a hairpin of a curl folded
// within one segment: 0.34 mm of chord for 3.7 mm of fibre) was given l^4, ten thousand times the joint stiffness of
// its neighbours, which the substep cannot resolve (docs/hair.md, "Guide geometry and shape binding").
// The twist compliance from it (HairRodTwistCompliance with the chord) is then rho A L^2 / GJ: the material's.
HAIR_SHARED_INLINE float HairRodBendComplianceOf(float compliance, float segmentLength, float materialLength)
{
    const float r = segmentLength / HAIR_ROD_REFERENCE_LENGTH;
    const float m = materialLength / HAIR_ROD_REFERENCE_LENGTH;
    return compliance * (r * r) * (m * m);
}

// The sag-free rest state as the solver applies it: point i's rest offset is moved by its bend compliance times the rest
// multiplier (`bend`, per unit gravity), and joint i-1's rest twist is its twist compliance times its rest twist
// multiplier, both times gravity over the build gravity. On soft, long-segmented strands the moves the statics ask for
// are larger than the segments (hair_sim.cs's 0.9 m strands of 2.8 cm segments: seven times), the prestressed rest shape
// is then far from stable, and the strands thrashed. So a move is held to HAIR_ROD_MAX_REST_SHIFT of its segment's
// length and a rest twist to HAIR_ROD_MAX_REST_TWIST radians: where that binds, the groomed shape is not quite the
// equilibrium and the strand sags toward it as far as the cap leaves (the stress grooms' largest moves are 13 to 16% of
// a segment, under the cap).
#define HAIR_ROD_MAX_REST_SHIFT 0.25f
#define HAIR_ROD_MAX_REST_TWIST 0.25f

HAIR_SHARED_INLINE float3 HairRodRestShift(float3 bend, float bendCompliance, float forceScale, float segmentLength)
{
    const float3 shift = bend * (bendCompliance * forceScale);
    const float size = HAIR_SF_SQRT(HAIR_SF_DOT(shift, shift));
    const float limit = HAIR_ROD_MAX_REST_SHIFT * segmentLength;
    return size > limit ? shift * (limit / size) : shift;
}

HAIR_SHARED_INLINE float HairRodRestTwist(float twist, float twistCompliance, float forceScale)
{
    const float rest = twist * twistCompliance * forceScale;
    return rest > HAIR_ROD_MAX_REST_TWIST ? HAIR_ROD_MAX_REST_TWIST : (rest < -HAIR_ROD_MAX_REST_TWIST ? -HAIR_ROD_MAX_REST_TWIST : rest);
}

// A unit quaternion: vector part v, scalar part w.
struct HairQuat {
    float3 v;
    float w;
};

HAIR_SHARED_INLINE HairQuat HairQuatMake(float3 v, float w)
{
    HairQuat q;
    q.v = v;
    q.w = w;
    return q;
}

HAIR_SHARED_INLINE HairQuat HairQuatIdentity()
{
    return HairQuatMake(HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f), 1.0f);
}

// a b: b first, then a.
HAIR_SHARED_INLINE HairQuat HairQuatMul(HairQuat a, HairQuat b)
{
    return HairQuatMake(b.v * a.w + a.v * b.w + HAIR_SF_CROSS(a.v, b.v), a.w * b.w - HAIR_SF_DOT(a.v, b.v));
}

HAIR_SHARED_INLINE HairQuat HairQuatConjugate(HairQuat q)
{
    return HairQuatMake(HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f) - q.v, q.w);
}

HAIR_SHARED_INLINE HairQuat HairQuatNormalize(HairQuat q)
{
    const float lengthSquared = HAIR_SF_DOT(q.v, q.v) + q.w * q.w;
    const float scale = lengthSquared > 1.0e-20f ? 1.0f / HAIR_SF_SQRT(lengthSquared) : 0.0f;
    if (lengthSquared > 1.0e-20f) return HairQuatMake(q.v * scale, q.w * scale);
    return HairQuatIdentity();
}

HAIR_SHARED_INLINE float3 HairQuatRotate(HairQuat q, float3 v)
{
    return v + HAIR_SF_CROSS(q.v, HAIR_SF_CROSS(q.v, v) + v * q.w) * 2.0f;
}

#ifdef __cplusplus
#define HAIR_SF_BRANCH
#else
#define HAIR_SF_BRANCH [branch]
#endif

// Step S12b: HairSfNormalize(v, HairQuatRotate(frame, rest)), the fallback turned only for a segment of no length (the same result;
// the shader otherwise turns it for every call).
HAIR_SHARED_INLINE float3 HairSfNormalizeOrTurned(float3 v, HairQuat frame, float3 rest)
{
    const float lengthSquared = HAIR_SF_DOT(v, v);
    HAIR_SF_BRANCH if (lengthSquared > 1.0e-20f)
    {
        return v * (1.0f / HAIR_SF_SQRT(lengthSquared));
    }
    return HairQuatRotate(frame, rest);
}

// The smallest rotation that takes unit `from` to unit `to` (HairSfRotateBetween's).
HAIR_SHARED_INLINE HairQuat HairQuatBetween(float3 from, float3 to)
{
    const float w = 1.0f + HAIR_SF_DOT(from, to);
    if (w < 1.0e-4f) {
        const float3 helper = HAIR_SF_ABS(from.x) < 0.9f ? HAIR_SF_FLOAT3(1.0f, 0.0f, 0.0f) : HAIR_SF_FLOAT3(0.0f, 1.0f, 0.0f);
        return HairQuatMake(HairSfNormalize(HAIR_SF_CROSS(from, helper), helper), 0.0f);
    }
    return HairQuatNormalize(HairQuatMake(HAIR_SF_CROSS(from, to), w));
}

HAIR_SHARED_INLINE HairQuat HairQuatAxisAngle(float3 axis, float angle)
{
    return HairQuatMake(axis * HAIR_ROD_SIN(0.5f * angle), HAIR_ROD_COS(0.5f * angle));
}

// The rotation whose matrix has these columns (the images of x, y and z), for an orthonormal right-handed basis.
HAIR_SHARED_INLINE HairQuat HairQuatFromColumns(float3 c0, float3 c1, float3 c2)
{
    const float trace = c0.x + c1.y + c2.z;
    HairQuat q;
    if (trace > 0.0f) {
        const float s = 2.0f * HAIR_SF_SQRT(trace + 1.0f);
        q = HairQuatMake(HAIR_SF_FLOAT3((c1.z - c2.y) / s, (c2.x - c0.z) / s, (c0.y - c1.x) / s), 0.25f * s);
    } else if (c0.x > c1.y && c0.x > c2.z) {
        const float s = 2.0f * HAIR_SF_SQRT(HAIR_SF_MAX(1.0f + c0.x - c1.y - c2.z, 1.0e-12f));
        q = HairQuatMake(HAIR_SF_FLOAT3(0.25f * s, (c1.x + c0.y) / s, (c2.x + c0.z) / s), (c1.z - c2.y) / s);
    } else if (c1.y > c2.z) {
        const float s = 2.0f * HAIR_SF_SQRT(HAIR_SF_MAX(1.0f + c1.y - c0.x - c2.z, 1.0e-12f));
        q = HairQuatMake(HAIR_SF_FLOAT3((c1.x + c0.y) / s, 0.25f * s, (c2.y + c1.z) / s), (c2.x - c0.z) / s);
    } else {
        const float s = 2.0f * HAIR_SF_SQRT(HAIR_SF_MAX(1.0f + c2.z - c0.x - c1.y, 1.0e-12f));
        q = HairQuatMake(HAIR_SF_FLOAT3((c2.x + c0.z) / s, (c2.y + c1.z) / s, 0.25f * s), (c0.y - c1.x) / s);
    }
    return HairQuatNormalize(q);
}

// Normalized linear interpolation along the shorter way.
HAIR_SHARED_INLINE HairQuat HairQuatNlerp(HairQuat a, HairQuat b, float t)
{
    const float sign = HAIR_SF_DOT(a.v, b.v) + a.w * b.w < 0.0f ? -1.0f : 1.0f;
    return HairQuatNormalize(HairQuatMake(a.v * (1.0f - t) + b.v * (sign * t), a.w * (1.0f - t) + b.w * (sign * t)));
}

// Frame k from frame k-1, both groom rest space -> world: frame k-1 parallel transported across the joint (the
// smallest rotation from its direction to segment k's), its rest twist taken out (the rest frames are each other's
// transports, so the rest space's turn from segment k's rest direction back to segment k-1's), then turned by `twist`
// about segment k. `previous` is frame k-1, `restPrevious` and `rest` the two segments' rest directions (groom space,
// unit), `direction` segment k's current direction (unit).
HAIR_SHARED_INLINE HairQuat HairRodNextFrame(HairQuat previous, float3 restPrevious, float3 rest, float3 direction, float twist)
{
    const float3 previousDirection = HairQuatRotate(previous, restPrevious);
    const HairQuat transported = HairQuatMul(HairQuatMul(HairQuatBetween(previousDirection, direction), previous), HairQuatBetween(rest, restPrevious));
    return HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(direction, twist), transported));
}

// The root's frame (segment 0): the root's orientation `root` (groom rest space -> world), turned by the smallest
// rotation from where it puts the rest direction to the segment's current direction (the kinematic points are not
// always exactly on it within a frame).
HAIR_SHARED_INLINE HairQuat HairRodRootFrame(HairQuat root, float3 rest, float3 direction)
{
    return HairQuatNormalize(HairQuatMul(HairQuatBetween(HairQuatRotate(root, rest), direction), root));
}

// Time-parallel transport: frame k turned by the smallest rotation from its direction to the segment's current one,
// with no turn about the segment (the frame the bend rows assumed while the solve moved the points).
HAIR_SHARED_INLINE HairQuat HairRodTransportFrame(HairQuat frame, float3 rest, float3 direction)
{
    return HairQuatNormalize(HairQuatMul(HairQuatBetween(HairQuatRotate(frame, rest), direction), frame));
}

// Joint k's twist: frame k's turn about its direction against frame k-1 parallel transported across the joint (the
// angle of HairRodNextFrame's `twist` that gives frame k).
HAIR_SHARED_INLINE float HairRodTwistAngle(HairQuat previous, float3 restPrevious, HairQuat frame, float3 rest, float3 direction)
{
    const HairQuat untwisted = HairRodNextFrame(previous, restPrevious, rest, direction, 0.0f);
    const HairQuat turn = HairQuatMul(frame, HairQuatConjugate(untwisted));
    const float sign = turn.w < 0.0f ? -1.0f : 1.0f;
    return 2.0f * HAIR_ROD_ATAN2(sign * HAIR_SF_DOT(turn.v, direction), sign * turn.w);
}

// What the bend constraint of a point does to its parent frame's angle about the frame's direction d, as a quadratic in
// a turn delta of the frame: the bend energy |C across the goal|^2 / (2 alpha_b), C = s - o (s the point's segment, o the
// goal, which the turn takes to o + delta d x o and whose across directions turn with it), has the slope
// -(o^ . s) (d x o^) . C_across / alpha_b in delta, o^ the goal's direction. `stiffness` is its curvature: the energy is
// (|s|^2 - f^2) / (2 alpha_b), f = o^(delta) . s = (a - c) cos delta + b sin delta + c with a = o^ . s, b = (d x o^) . s
// and c = (d . o^)(d . s), so its second derivative at delta = 0 is (a (a - c) - b^2) / alpha_b (with `exact`).
// Otherwise it is the Gauss-Newton curvature a^2 |d x o^|^2 / alpha_b (stage 2's), the same at the goal and larger away
// from it: a safe but short step, so one step did not reach the minimum and several converge only linearly. The exact
// one converges in two or three steps near the minimum, but is small or negative where a segment is far from its goal
// (the energy is not convex in the turn there). The frames' update takes exact steps, the curvature held at
// HAIR_ROD_TWIST_CURVATURE_FLOOR of the Gauss-Newton one or above, with a line search on the energy (docs/hair.md, "The rod
// solver").
#define HAIR_ROD_TWIST_CURVATURE_FLOOR 0.01f
// Step S10c: the frames' update takes the exact curvature from its first step, floored at 0.01 of Gauss-Newton's (was
// 0.1, after Gauss-Newton steps until the turns were under 0.15 rad: at GJ / EI 0.075 those steps oscillated between
// states 3.9 rad apart or crept), and a step that turns a frame by more than HAIR_ROD_FRAMES_SEARCH_ABOVE radians is
// halved, up to HAIR_ROD_FRAMES_SEARCH_HALVINGS times, while it raises the frames' energy (HairRodBendEnergy plus the
// joints' twist) by more than HAIR_ROD_FRAMES_SEARCH_TOLERANCE of it.
#define HAIR_ROD_FRAMES_SEARCH_ABOVE 0.1f
#define HAIR_ROD_FRAMES_SEARCH_HALVINGS 4
#define HAIR_ROD_FRAMES_SEARCH_TOLERANCE 1.0e-6f

struct HairRodTwistLoad {
    float force;
    float stiffness;
};

// The bend energy of the arc bend rows (HairMakeBendRowFold) in a frame's turn about its segment: E = l^2 theta^2 / (2 alpha_b), theta =
// atan2(|q|, f), f(delta) = (a - c) cos delta + b sin delta + c as above and |q|^2 = |s|^2 - f^2. With R = theta / |q|
// (HairRodTurnRatio): the slope -dE/ddelta = l^2 R b / alpha_b, the second derivative l^2 ((b / |q|)^2 (1 - R a) +
// R (a - c)) / alpha_b, and the Gauss-Newton curvature of the two rows l^2 ((b / |q|)^2 + R^2 (a^2 (|d x o^|^2 -
// (b / |q|)^2) + b^2)) / alpha_b (|d r / ddelta|^2 / alpha_b), both l^2 |d x o^|^2 / alpha_b at the goal as above.
HAIR_SHARED_INLINE HairRodTwistLoad HairRodBendTwistLoad(float3 direction, float3 goal, float3 segment, float restLength, float bendCompliance, bool exact)
{
    const float3 across = HairSfNormalize(goal, direction);
    const float3 turned = HAIR_SF_CROSS(direction, across);
    const float a = HAIR_SF_DOT(across, segment);
    const float b = HAIR_SF_DOT(turned, segment);
    const float c = HAIR_SF_DOT(direction, across) * HAIR_SF_DOT(direction, segment);
    const float length = HAIR_SF_MAX(HAIR_SF_SQRT(HAIR_SF_DOT(segment, segment)), 1.0e-12f);
    const float3 q = segment - across * a;
    const float q2 = HAIR_SF_DOT(q, q);
    const float acrossLength = HAIR_SF_MAX(HAIR_SF_SQRT(q2), HAIR_ROD_FOLD_ACROSS_FLOOR * length);
    float byAlong;
    float byLength;
    const float ratio = HairRodTurnRatio(a, acrossLength, length, byAlong, byLength);
    const float bq = b / acrossLength; // |b| <= |d x o^| |q|
    const float l2 = restLength * restLength / bendCompliance;
    HairRodTwistLoad load;
    load.force = l2 * ratio * b;
    const float gaussNewton = l2 * (bq * bq + ratio * ratio * (a * a * HAIR_SF_MAX(HAIR_SF_DOT(turned, turned) - bq * bq, 0.0f) + b * b));
    load.stiffness = exact ? HAIR_SF_MAX(l2 * (bq * bq * (1.0f - ratio * a) + ratio * (a - c)), HAIR_ROD_TWIST_CURVATURE_FLOOR * gaussNewton) : gaussNewton;
    return load;
}

// The arc bend energy l^2 theta^2 / (2 alpha_b) of a segment against its goal (HairRodBendTwistLoad's energy; step S10c's
// line search of the frames' update).
HAIR_SHARED_INLINE float HairRodBendEnergy(float3 direction, float3 goal, float3 segment, float restLength, float bendCompliance)
{
    const float3 across = HairSfNormalize(goal, direction);
    const float a = HAIR_SF_DOT(across, segment);
    const float3 q = segment - across * a;
    const float theta = HAIR_SF_ATAN2(HAIR_SF_SQRT(HAIR_SF_DOT(q, q)), a);
    return 0.5f * restLength * restLength * theta * theta / bendCompliance;
}

// Contact in the solve (docs/hair.md, "The rod solver"). A point on a collider's surface may not move into it during
// the solve: it meets the rows through W = I - e0 e0^T - e1 e1^T instead of the identity (Baraff and Witkin 1998's
// constrained directions), e0 and e1 an orthonormal span of the normals of the colliders it touches (at most two; a
// third is left to the projections after the solve), zero for directions it is free along. The constraint is
// unilateral: the force that holds the point, -(W's complement applied to the move the rows give it), is a sum of the
// normals with coefficients that must not be negative (a collider can push, not pull). A solve that would pull a point
// onto a surface lets go of that normal and is taken again without it (hairRod.hlsli's HairRodSolve): the active set
// from the sign of the normal reaction.
struct HairRodContact {
    float3 e0;
    float3 e1;
    float keep; // 1; 0 for a point held by static friction: W = 0, the solve does not move it at all (step S3)
};

HAIR_SHARED_INLINE HairRodContact HairRodNoContact()
{
    HairRodContact c;
    c.e0 = HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f);
    c.e1 = c.e0;
    c.keep = 1.0f;
    return c;
}

// Two normals closer than this to parallel count as one.
#define HAIR_ROD_CONTACT_PARALLEL 1.0e-3f
// A normal is let go of when the solve would pull on it by more than this (metres a substep).
#define HAIR_ROD_RELEASE_TOLERANCE 1.0e-7f

// The span of a point's contact normals `a` and `b` (unit, or zero for none) that are kept.
HAIR_SHARED_INLINE HairRodContact HairRodContactSpan(float3 a, float3 b, bool keepA, bool keepB)
{
    HairRodContact c = HairRodNoContact();
    const bool hasA = keepA && HAIR_SF_DOT(a, a) > 0.5f;
    const bool hasB = keepB && HAIR_SF_DOT(b, b) > 0.5f;
    if (hasA) {
        c.e0 = a;
        if (hasB) {
            const float3 t = b - a * HAIR_SF_DOT(a, b);
            const float s = HAIR_SF_SQRT(HAIR_SF_DOT(t, t));
            if (s > HAIR_ROD_CONTACT_PARALLEL) c.e1 = t * (1.0f / s);
        }
    } else if (hasB) {
        c.e0 = b;
    }
    return c;
}

// Which of the kept normals the solve's move `moved` (before the filter) would pull on: the reaction -P moved, P the
// projection onto their span, written as alpha a + beta b. Each normal must push (alpha, beta >= 0).
HAIR_SHARED_INLINE void HairRodContactRelease(float3 moved, float3 a, float3 b, bool keepA, bool keepB, HAIR_SF_OUT(bool) releaseA,
    HAIR_SF_OUT(bool) releaseB)
{
    releaseA = false;
    releaseB = false;
    const bool hasA = keepA && HAIR_SF_DOT(a, a) > 0.5f;
    bool hasB = keepB && HAIR_SF_DOT(b, b) > 0.5f;
    if (hasA && hasB) {
        const float c = HAIR_SF_DOT(a, b);
        const float3 t = b - a * c;
        const float s = HAIR_SF_SQRT(HAIR_SF_DOT(t, t));
        if (s > HAIR_ROD_CONTACT_PARALLEL) {
            const float beta = -HAIR_SF_DOT(moved, t) / (s * s);
            const float alpha = -HAIR_SF_DOT(moved, a) - beta * c;
            releaseA = alpha < -HAIR_ROD_RELEASE_TOLERANCE;
            releaseB = beta < -HAIR_ROD_RELEASE_TOLERANCE;
            return;
        }
        hasB = false; // parallel to a: it adds nothing
    }
    if (hasA) releaseA = HAIR_SF_DOT(moved, a) > HAIR_ROD_RELEASE_TOLERANCE;
    else if (hasB) releaseB = HAIR_SF_DOT(moved, b) > HAIR_ROD_RELEASE_TOLERANCE;
}

// A move through W.
HAIR_SHARED_INLINE float3 HairContactFilter(float3 move, HairRodContact c)
{
    return (move - c.e0 * HAIR_SF_DOT(move, c.e0) - c.e1 * HAIR_SF_DOT(move, c.e1)) * c.keep;
}

// The normal reaction the contact gave the point in a solve, as a length (the move into the surface W took out): what
// bounds its friction.
HAIR_SHARED_INLINE float HairContactReaction(float3 move, HairRodContact c)
{
    return HAIR_SF_MAX(0.0f - HAIR_SF_DOT(move, c.e0), 0.0f) + HAIR_SF_MAX(0.0f - HAIR_SF_DOT(move, c.e1), 0.0f);
}

// Coulomb friction for a point in contact, in positions (Macklin et al. 2014, "Unified particle physics", section 6.1):
// `relative` is its move over the substep against the collider's material point under it, `n` the contact normal and
// `reaction` the normal correction the contact made in the substep, both per unit mass, so mu times it bounds the
// tangential correction in the same units. Static: a slide within mu_s times the reaction is taken back whole, so the
// point stays on the material point it lay on. Kinetic: at most mu_k times the reaction is taken off it. The correction
// to add to the point; it only ever shortens the slide against the surface, so friction takes energy out of the motion
// relative to the collider and never puts any in.
HAIR_SHARED_INLINE float3 HairRodFrictionMove(float3 relative, float3 n, float reaction, float staticFriction, float kineticFriction)
{
    const float3 tangential = relative - n * HAIR_SF_DOT(relative, n);
    const float slide = HAIR_SF_SQRT(HAIR_SF_DOT(tangential, tangential));
    if (slide <= staticFriction * reaction) return HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f) - tangential;
    const float share = kineticFriction * reaction / slide;
    return tangential * (0.0f - (share < 1.0f ? share : 1.0f));
}

// The generalized force a bend constraint puts on its parent frame's turn (about the frame's direction d, which turns
// the goal o by d x o), from its multiplier as a vector across the goal: the rod rest solve's (HairRod.cpp), at the
// groomed shape.
HAIR_SHARED_INLINE float HairRodTwistTorque(float3 direction, float3 goal, float3 force)
{
    return 0.0f - HAIR_SF_DOT(HAIR_SF_CROSS(direction, goal), force);
}

// Twist in the solve. Joint k's twist (frame k against frame k-1 transported across the joint) depends on the points
// as well as on the frames' turns: moving x_{k-1}, x_k or x_{k+1} changes how a frame is transported across the joint,
// by the discrete holonomy (Bergou et al. 2008, section 6, eq. 9): d psi = kb / (2 |e_{k-1}|) at x_{k-1},
// -kb / (2 |e_k|) at x_{k+1} and minus their sum at x_k, kb the joint's curvature binormal 2 e_{k-1} x e_k /
// (|e_{k-1}| |e_k| + e_{k-1} . e_k). Left out of the solve, the twist energy pushed on the points with no reaction and
// any finite twist stiffness fed the strands energy (curls blew up at rest). So point i >= 2 has a fourth row, the twist
// of joint i-1 (over points i-2, i-1 and i, like its bend rows), with the frames held as the solve found them: carried
// by time-parallel transport. The row is multiplied by the segment's rest length l, which puts it in length like the
// others (the solve is badly conditioned enough without mixed units); its compliance is then alpha_t l^2 = alpha_b / r.
#define HAIR_ROD_HOLONOMY_SIGN -1.0f
// kb grows without bound as the joint folds back on itself (2 tan(phi / 2)), where the twist is undefined. The guard
// (step S4c; the only one since step S4e) is a weight w = min(1, (1 + cos phi) / guard) on the joint's twist energy,
// w (twist - rest)^2 / (2 alpha_t), so the twist row is sqrt(w) times the unguarded one (its value too) and the frames'
// solve sees w / alpha_t. (Stage 2's guard of 0.25 shrank only the row's gradient while the frames' solve saw the full
// twist: docs/hair.md, "The rod solver".) sqrt(w) kb stays bounded (by
// 2 sqrt(2 / guard)) as the joint folds.
// The derivative of w itself is left out of the rows (it is zero wherever the guard does not bind).
#define HAIR_ROD_FOLD_GUARD_SMALL 0.005f

// The weight a joint's twist energy keeps as it folds (the fold-aware rows'; 1 below the guard).
HAIR_SHARED_INLINE float HairRodFoldWeight(float3 before, float3 after, float guard)
{
    const float bound = HAIR_SF_SQRT(HAIR_SF_DOT(before, before) * HAIR_SF_DOT(after, after));
    const float open = bound > 1.0e-20f ? 1.0f + HAIR_SF_DOT(before, after) / bound : 1.0f;
    return open >= guard ? 1.0f : HAIR_SF_MAX(open, 0.0f) / guard;
}

struct HairRodTwistRow {
    float3 grand;
    float3 parent;
    float3 own;
    float value;
};

// The twist row of joint i-1 at points i-2, i-1 and i. `frameBefore` and `frame` are frames i-2 and i-1 at the
// substep's start, `restBefore` and `rest` the two segments' rest directions, `restTwist` the joint's rest twist and
// `scale` the segment's rest length.
HAIR_SHARED_INLINE HairRodTwistRow HairMakeRodTwistRow(float3 grandX, float3 parentX, float3 x, HairQuat frameBefore, float3 restBefore,
    HairQuat frame, float3 rest, float restTwist, float scale)
{
    const float3 before = parentX - grandX;
    const float3 after = x - parentX;
    const float lengthBefore = HAIR_SF_MAX(HAIR_SF_SQRT(HAIR_SF_DOT(before, before)), 1.0e-9f);
    const float lengthAfter = HAIR_SF_MAX(HAIR_SF_SQRT(HAIR_SF_DOT(after, after)), 1.0e-9f);
    const float3 directionBefore = HairSfNormalizeOrTurned(before, frameBefore, restBefore);
    const float3 direction = HairSfNormalizeOrTurned(after, frame, rest);
    const HairQuat carriedBefore = HairRodTransportFrame(frameBefore, restBefore, directionBefore);
    const HairQuat carried = HairRodTransportFrame(frame, rest, direction);
    const float twist = HairRodTwistAngle(carriedBefore, restBefore, carried, rest, direction);
    // The row and its value times sqrt(w) (HAIR_ROD_FOLD_GUARD_SMALL), kb unguarded. Without a guard, strands whose first
    // segments the wind folded back over their root tore.
    const float bound = lengthBefore * lengthAfter;
    const float weight = HAIR_SF_SQRT(HairRodFoldWeight(before, after, HAIR_ROD_FOLD_GUARD_SMALL));
    const float3 binormal = HAIR_SF_CROSS(before, after) * (2.0f * weight / HAIR_SF_MAX(bound + HAIR_SF_DOT(before, after), 1.0e-12f * bound));
    HairRodTwistRow row;
    row.grand = binormal * (HAIR_ROD_HOLONOMY_SIGN * 0.5f * scale / lengthBefore);
    row.own = binormal * (-HAIR_ROD_HOLONOMY_SIGN * 0.5f * scale / lengthAfter);
    row.parent = HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f) - row.grand - row.own;
    row.value = (twist - restTwist) * scale * weight;
    return row;
}

// A point's four rows at one point (bend, bend, stretch, twist): a 3-vector each.
struct HairGrad4 {
    float3 r0;
    float3 r1;
    float3 r2;
    float3 r3;
};

// A 4x4 block of the banded system.
struct HairBlock4 {
    float4 r0;
    float4 r1;
    float4 r2;
    float4 r3;
};

HAIR_SHARED_INLINE HairGrad4 HairGrad4From(HairBlock3 b, float3 twist)
{
    HairGrad4 g;
    g.r0 = b.r0;
    g.r1 = b.r1;
    g.r2 = b.r2;
    g.r3 = twist;
    return g;
}

// sum_r rows_r * lambda_r: the move the rows' multipliers give the point.
HAIR_SHARED_INLINE float3 HairGrad4Apply(HairGrad4 g, float4 lambda)
{
    return g.r0 * lambda.x + g.r1 * lambda.y + g.r2 * lambda.z + g.r3 * lambda.w;
}

HAIR_SHARED_INLINE float4 HairGrad4Normal(HairGrad4 g, float3 n)
{
    return HAIR_ROD_FLOAT4(HAIR_SF_DOT(g.r0, n), HAIR_SF_DOT(g.r1, n), HAIR_SF_DOT(g.r2, n), HAIR_SF_DOT(g.r3, n));
}

HAIR_SHARED_INLINE float4 HairGrad4Row(float3 u, float un, HairGrad4 v, float4 vn)
{
    return HAIR_ROD_FLOAT4(HAIR_SF_DOT(u, v.r0), HAIR_SF_DOT(u, v.r1), HAIR_SF_DOT(u, v.r2), HAIR_SF_DOT(u, v.r3)) - vn * un;
}

// u W v^T with W = I - e0 e0^T - e1 e1^T (zero vectors for a point not in contact): entry (r, c) = u_r . W v_c.
HAIR_SHARED_INLINE HairBlock4 HairGrad4Outer(HairGrad4 u, HairGrad4 v, HairRodContact c)
{
    const float4 un = HairGrad4Normal(u, c.e0);
    const float4 vn = HairGrad4Normal(v, c.e0);
    const float4 um = HairGrad4Normal(u, c.e1);
    const float4 vm = HairGrad4Normal(v, c.e1);
    HairBlock4 b;
    b.r0 = HairGrad4Row(u.r0, un.x, v, vn) - vm * um.x;
    b.r1 = HairGrad4Row(u.r1, un.y, v, vn) - vm * um.y;
    b.r2 = HairGrad4Row(u.r2, un.z, v, vn) - vm * um.z;
    b.r3 = HairGrad4Row(u.r3, un.w, v, vn) - vm * um.w;
    b.r0 = b.r0 * c.keep;
    b.r1 = b.r1 * c.keep;
    b.r2 = b.r2 * c.keep;
    b.r3 = b.r3 * c.keep;
    return b;
}

HAIR_SHARED_INLINE HairBlock4 HairBlock4Add(HairBlock4 a, HairBlock4 b)
{
    HairBlock4 r;
    r.r0 = a.r0 + b.r0;
    r.r1 = a.r1 + b.r1;
    r.r2 = a.r2 + b.r2;
    r.r3 = a.r3 + b.r3;
    return r;
}

HAIR_SHARED_INLINE HairBlock4 HairBlock4Sub(HairBlock4 a, HairBlock4 b)
{
    HairBlock4 r;
    r.r0 = a.r0 - b.r0;
    r.r1 = a.r1 - b.r1;
    r.r2 = a.r2 - b.r2;
    r.r3 = a.r3 - b.r3;
    return r;
}

HAIR_SHARED_INLINE HairBlock4 HairBlock4Zero()
{
    HairBlock4 r;
    r.r0 = HAIR_ROD_FLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
    r.r1 = r.r0;
    r.r2 = r.r0;
    r.r3 = r.r0;
    return r;
}

HAIR_SHARED_INLINE HairBlock4 HairBlock4Diagonal(float4 d)
{
    HairBlock4 r = HairBlock4Zero();
    r.r0.x = d.x;
    r.r1.y = d.y;
    r.r2.z = d.z;
    r.r3.w = d.w;
    return r;
}

HAIR_SHARED_INLINE HairBlock4 HairBlock4Transpose(HairBlock4 a)
{
    HairBlock4 r;
    r.r0 = HAIR_ROD_FLOAT4(a.r0.x, a.r1.x, a.r2.x, a.r3.x);
    r.r1 = HAIR_ROD_FLOAT4(a.r0.y, a.r1.y, a.r2.y, a.r3.y);
    r.r2 = HAIR_ROD_FLOAT4(a.r0.z, a.r1.z, a.r2.z, a.r3.z);
    r.r3 = HAIR_ROD_FLOAT4(a.r0.w, a.r1.w, a.r2.w, a.r3.w);
    return r;
}

HAIR_SHARED_INLINE float4 HairBlock4Apply(HairBlock4 a, float4 v)
{
    return HAIR_ROD_FLOAT4(HAIR_SF_DOT(a.r0, v), HAIR_SF_DOT(a.r1, v), HAIR_SF_DOT(a.r2, v), HAIR_SF_DOT(a.r3, v));
}

// a b^T: entry (r, c) = a_r . b_c (both blocks by rows).
HAIR_SHARED_INLINE HairBlock4 HairBlock4MulTransposed(HairBlock4 a, HairBlock4 b)
{
    HairBlock4 r;
    r.r0 = HairBlock4Apply(b, a.r0);
    r.r1 = HairBlock4Apply(b, a.r1);
    r.r2 = HairBlock4Apply(b, a.r2);
    r.r3 = HairBlock4Apply(b, a.r3);
    return r;
}

HAIR_SHARED_INLINE HairBlock4 HairBlock4Cholesky(HairBlock4 a)
{
    const float l00 = HAIR_SF_SQRT(HAIR_SF_MAX(a.r0.x, 1.0e-30f));
    const float l10 = a.r1.x / l00;
    const float l20 = a.r2.x / l00;
    const float l30 = a.r3.x / l00;
    const float l11 = HAIR_SF_SQRT(HAIR_SF_MAX(a.r1.y - l10 * l10, 1.0e-30f));
    const float l21 = (a.r2.y - l20 * l10) / l11;
    const float l31 = (a.r3.y - l30 * l10) / l11;
    const float l22 = HAIR_SF_SQRT(HAIR_SF_MAX(a.r2.z - l20 * l20 - l21 * l21, 1.0e-30f));
    const float l32 = (a.r3.z - l30 * l20 - l31 * l21) / l22;
    const float l33 = HAIR_SF_SQRT(HAIR_SF_MAX(a.r3.w - l30 * l30 - l31 * l31 - l32 * l32, 1.0e-30f));
    HairBlock4 l;
    l.r0 = HAIR_ROD_FLOAT4(l00, 0.0f, 0.0f, 0.0f);
    l.r1 = HAIR_ROD_FLOAT4(l10, l11, 0.0f, 0.0f);
    l.r2 = HAIR_ROD_FLOAT4(l20, l21, l22, 0.0f);
    l.r3 = HAIR_ROD_FLOAT4(l30, l31, l32, l33);
    return l;
}

HAIR_SHARED_INLINE float4 HairLowerSolve4(HairBlock4 l, float4 b)
{
    const float y0 = b.x / l.r0.x;
    const float y1 = (b.y - l.r1.x * y0) / l.r1.y;
    const float y2 = (b.z - l.r2.x * y0 - l.r2.y * y1) / l.r2.z;
    const float y3 = (b.w - l.r3.x * y0 - l.r3.y * y1 - l.r3.z * y2) / l.r3.w;
    return HAIR_ROD_FLOAT4(y0, y1, y2, y3);
}

HAIR_SHARED_INLINE float4 HairUpperSolve4(HairBlock4 l, float4 y)
{
    const float x3 = y.w / l.r3.w;
    const float x2 = (y.z - l.r3.z * x3) / l.r2.z;
    const float x1 = (y.y - l.r2.y * x2 - l.r3.y * x3) / l.r1.y;
    const float x0 = (y.x - l.r1.x * x1 - l.r2.x * x2 - l.r3.x * x3) / l.r0.x;
    return HAIR_ROD_FLOAT4(x0, x1, x2, x3);
}

HAIR_SHARED_INLINE HairBlock4 HairRightSolveTransposed4(HairBlock4 b, HairBlock4 l)
{
    HairBlock4 r;
    r.r0 = HairLowerSolve4(l, b.r0);
    r.r1 = HairLowerSolve4(l, b.r1);
    r.r2 = HairLowerSolve4(l, b.r2);
    r.r3 = HairLowerSolve4(l, b.r3);
    return r;
}

// HairFactorRow and HairBackRow for four rows a point.
HAIR_SHARED_INLINE void HairFactorRow4(HairBlock4 diagonal, HairBlock4 nearBlock, HairBlock4 farBlock, float4 rhs, HairBlock4 lDiag1,
    HairBlock4 lBefore1, float4 y1, HairBlock4 lDiag2, float4 y2, HAIR_SF_OUT(HairBlock4) lNear, HAIR_SF_OUT(HairBlock4) lDiag, HAIR_SF_OUT(float4) y)
{
    const HairBlock4 lFar = HairRightSolveTransposed4(farBlock, lDiag2);
    lNear = HairRightSolveTransposed4(HairBlock4Sub(nearBlock, HairBlock4MulTransposed(lFar, lBefore1)), lDiag1);
    const HairBlock4 schur = HairBlock4Sub(HairBlock4Sub(diagonal, HairBlock4MulTransposed(lFar, lFar)), HairBlock4MulTransposed(lNear, lNear));
    lDiag = HairBlock4Cholesky(schur);
    y = HairLowerSolve4(lDiag, rhs - HairBlock4Apply(lNear, y1) - HairBlock4Apply(lFar, y2));
}

HAIR_SHARED_INLINE float4 HairBackRow4(HairBlock4 lDiag, float4 y, HairBlock4 lNearAfter, float4 lambda1, HairBlock4 farAfterT, float4 lambda2)
{
    const float4 t = y - HairBlock4Apply(HairBlock4Transpose(lNearAfter), lambda1) - HairLowerSolve4(lDiag, HairBlock4Apply(farAfterT, lambda2));
    return HairUpperSolve4(lDiag, t);
}

// A point's rows for the rod solver at its own point, its parent and its grandparent, their values, and the bend
// constraint's goal and parent direction (the frames' twist step needs them).
struct HairRodRows {
    HairGrad4 own;
    HairGrad4 parent;
    HairGrad4 grand;
    float4 value;
    float3 goal;
    float3 direction;
};

// Point i >= 2's rows. `frameBefore` and `frame` are frames i-2 and i-1 at the substep's start, `restBefore` and `rest`
// the rest directions of segments i-2 and i-1 (groom space, unit), `restOffset` the rest offset of point i from its
// parent (groom space, in world lengths), `bendShift` the sag-free shift of it (groom space), `lengthShift` the stretch
// row's, `restTwist` joint i-1's rest twist; `fallback` a direction for a segment of no length.
// The bend rows are the arc rows (HairMakeBendRowFold, step S4c), the exact gradient of the arc bend energy; the twist
// row has the small, consistent fold guard (HAIR_ROD_FOLD_GUARD_SMALL). Since step S4e they are the only rows (the
// Gauss-Newton rows of the |s| sin(theta) energy and their exact form, hair.sim rod_exact_bend, are gone).
HAIR_SHARED_INLINE HairRodRows HairMakeRodRows(float3 x, float3 parent, float3 grand, HairQuat frameBefore, float3 restBefore, HairQuat frame,
    float3 rest, float3 restOffset, float3 bendShift, float lengthShift, float restTwist, float3 fallback)
{
    const float3 goal = HairQuatRotate(frameBefore, restOffset + bendShift);
    const float restLength = HAIR_SF_SQRT(HAIR_SF_DOT(restOffset, restOffset));
    const HairBendRow bend = HairMakeBendRowFold(x, parent, grand, HairQuatRotate(frameBefore, restBefore), goal, restLength);
    const HairSolveRows rows3 = HairMakeSolveRowsFrom(bend, x, parent, HairQuatRotate(frameBefore, restOffset), lengthShift, fallback);
    const HairRodTwistRow twist = HairMakeRodTwistRow(grand, parent, x, frameBefore, restBefore, frame, rest, restTwist, restLength);
    HairRodRows rows;
    rows.own = HairGrad4From(rows3.own, twist.own);
    rows.parent = HairGrad4From(rows3.parent, twist.parent);
    rows.grand = HairGrad4From(rows3.grand, twist.grand);
    rows.value = HAIR_ROD_FLOAT4(rows3.value.x, rows3.value.y, rows3.value.z, twist.value);
    rows.goal = rows3.goal;
    rows.direction = rows3.direction;
    return rows;
}

// Contact admission (step S4c, hair.sim rod_admit): a point the solve took into a collider it was not in contact with is
// taken again with that collider's normal n as a row of the next solve, its gap g kept: n . dx = -g (the linearized
// g + n . dx >= 0, active), so the point goes to the surface and no further, and it is let go of like any contact if the
// solve would pull it off. With two admitted normals the move is the smallest one meeting both (a crease). The prescribed
// move p enters the solve's right side (-J p) and the point's move (W J^T lambda + p); its reaction is measured against
// it (HairContactRelease on J^T lambda - p).
HAIR_SHARED_INLINE float3 HairRodAdmittedMove(float3 a, float gapA, float3 b, float gapB, bool keepA, bool keepB)
{
    const bool hasA = keepA && HAIR_SF_DOT(a, a) > 0.5f;
    const bool hasB = keepB && HAIR_SF_DOT(b, b) > 0.5f;
    if (hasA && hasB) {
        const float c = HAIR_SF_DOT(a, b);
        const float det = 1.0f - c * c;
        if (det > HAIR_ROD_CONTACT_PARALLEL) {
            const float alpha = (-gapA + c * gapB) / det;
            const float beta = (-gapB + c * gapA) / det;
            return a * alpha + b * beta;
        }
        return a * (0.0f - HAIR_SF_MAX(gapA, gapB));
    }
    if (hasA) return a * (0.0f - gapA);
    if (hasB) return b * (0.0f - gapB);
    return HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f);
}

// Step S4d (docs/hair.md, "The rod solver").
//
// The bounded stretch correction (hair.sim rod_stretch_bound): a stretch pass whose full correction raises the guide's
// largest |strain| (over the segments it solves), when that was above HAIR_ROD_STRETCH_BOUND_ABOVE before the pass, is
// taken at 1/2, 1/4, ... of its length down to 1/2^HAIR_ROD_STRETCH_BOUND_HALVINGS, the first that does not raise it;
// if none, the pass is left out. Backtracking by halving, not a line search: it only asks that the pass not make the
// largest strain worse.
#define HAIR_ROD_STRETCH_BOUND_ABOVE 1.0e-3f
#define HAIR_ROD_STRETCH_BOUND_HALVINGS 8u


// A segment's |strain| against its rest length.
HAIR_SHARED_INLINE float HairRodSegmentStrain(float3 lower, float3 upper, float restLength)
{
    const float3 d = upper - lower;
    return restLength > 1.0e-9f ? HAIR_SF_ABS(HAIR_SF_SQRT(HAIR_SF_DOT(d, d)) / restLength - 1.0f) : 0.0f;
}

// Step S10a (docs/hair.md, "The rod solver"; hair.sim rod_guarded, off by default): the guarded substep, from the user's
// CPU prototype (tools/HairLoadProbe.cpp). A frame's base substeps are each HAIR_ROD_GUARD_TICKS ticks; a guide takes
// dyadic parts of them (Macklin et al. 2019, small steps):
// - Forecast: after the integration, if any free point's move differs from its parent's (the kinematic point 1's for point
//   2) by more than HAIR_ROD_GUARD_FORECAST of their rest edge, the step is taken back and halved, down to
//   HAIR_ROD_GUARD_FORECAST_TICKS (an eighth of a base substep). A rigid translation forecasts nothing.
// - Extra stretch passes: after the usual three, while the largest |strain| is above HAIR_ROD_GUARD_TOLERANCE, up to
//   HAIR_ROD_GUARD_EXTRA_PASSES more, each kept, stopping after one that improves it by less than 1%.
// - Retry: a substep that still ends above HAIR_ROD_GUARD_TOLERANCE is taken back whole (positions, velocities, frames) and
//   halved, down to one tick (a thirty-second of a base substep); at one tick it is accepted with what it measured.
// After an accepted part the next is the largest dyadic part aligned where it ends, at most a base substep.
#define HAIR_ROD_GUARD_TICKS 32u
#define HAIR_ROD_GUARD_FORECAST_TICKS 4u
#define HAIR_ROD_GUARD_TOLERANCE 2.5e-3f
#define HAIR_ROD_GUARD_FORECAST 0.5f
#define HAIR_ROD_GUARD_EXTRA_PASSES 6u
#define HAIR_ROD_GUARD_PROGRESS 0.99f
// Step S10e: a guarded frame stops halving (forecast or retry; its parts are then accepted as they end, counted capped)
// once a part that ended above the tolerance had started with the guide's point 1 (kinematic, on the root frame) deeper than
// HAIR_ROD_GUARD_INSIDE inside a collider's surface, past what the colliders' own motion over the part explains
// (hairSimulate.hlsl's HairRodGuardStartedInside; the CPU reference's GuardStartedInside, step S10f): no shorter part frees a root held inside a collider (a prop
// dropped onto the scalp). And after HAIR_ROD_GUARD_HALVING_BUDGET
// halvings per base substep the frame asked for, whatever the cause (1,000 g on curls takes up to ~80 in a 4-substep frame). A
// guide runs in a wave with its neighbours, so the slowest guide sets the wave's cost: without these a collider put over
// the scalp of the 4,096-guide curly on the bust halved its parts to one tick in every frame, 0.3-1 s a frame (frames that
// slow take four steps each), and hung the device.
#define HAIR_ROD_GUARD_HALVING_BUDGET 32u
#define HAIR_ROD_GUARD_INSIDE 2.0e-3f
// Step S11a: a part that ended above the tolerance having started with any free point squeezed is futile too: the point lay
// within HAIR_ROD_GUARD_SQUEEZE_BAND (plus the colliders' travel over the part) of the surfaces (plus the margin) of two
// colliders whose normals there oppose (their cosine below HAIR_ROD_GUARD_SQUEEZE_COSINE: a wedge under 90 degrees, e.g. the
// scalp and a prop resting on it, or the scalp and a helmet's shell). No shorter part frees a point held between surfaces that
// leave no room for it (HairRodGuardOpposed; hairSimulate.hlsl's HairRodGuardStartedSqueezed, the CPU's GuardStartedSqueezed).
// A futile frame also takes no more extra stretch passes (they cannot meet the tolerance either).
#define HAIR_ROD_GUARD_SQUEEZE_BAND 5.0e-4f
#define HAIR_ROD_GUARD_SQUEEZE_COSINE 0.0f
// Step S11a, covered guides (hairSimulate.hlsl): a guide whose point 1 ends the frame deeper than HAIR_ROD_COVER_INSIDE inside a
// collider holds its run of points from 2 that lie inside that collider or within HAIR_ROD_COVER_BAND of its surface (plus the
// margin) where they are on the root's frame (kinematic), instead of projecting them out against the root.
#define HAIR_ROD_COVER_BAND 1.0e-3f
#define HAIR_ROD_COVER_INSIDE HAIR_ROD_GUARD_INSIDE // S11a: 0 (any depth) left the same rim guides cycling (combed 12 -> 10 awake)
// Step S12a (hair.sim rod_goal_outside, off by default): the shape pull's goal (the point's rigid pose) is put on the surface plus the
// margin of each of the guide's colliders it lies inside, sweeping again while one moved it, at most this many times (a goal in the
// crease of a prop on the scalp; hairSimulate.hlsl's HairRodGoalOutside, the CPU's GoalOutside). A goal inside a collider can never be
// reached: the pull presses the point into the surface every substep (a prop resting on curls: 3.3 mm a substep). Measured mixed on the
// GPU (docs/hair.md, "S12a results"), so an option.
#define HAIR_ROD_GOAL_SWEEPS 3
// Step S12a (hairSimulate.hlsl, hair.sim rod_frame_velocity): a guide whose points moved less over the frame than this many sleep
// speeds, while its last substep was this ratio faster than that, ends the frame with its motion over the frame as its velocity.
#define HAIR_ROD_FRAME_VELOCITY_CAP 5.0f
#define HAIR_ROD_FRAME_VELOCITY_RATIO 4.0f

// Whether two contact normals of one point oppose (step S11a: the point is squeezed between their colliders).
HAIR_SHARED_INLINE bool HairRodGuardOpposed(float3 a, float3 b)
{
    return HAIR_SF_DOT(a, b) < HAIR_ROD_GUARD_SQUEEZE_COSINE;
}

// Whether a guarded frame that has halved `halvings` times may halve again (`futile`: a part started with point 1 inside a
// collider).
HAIR_SHARED_INLINE bool HairRodGuardMayHalve(unsigned int halvings, bool futile, unsigned int askedSubsteps)
{
    return !futile && halvings < HAIR_ROD_GUARD_HALVING_BUDGET * askedSubsteps;
}

// Whether a point whose free move over the step is `move`, beside its parent's `parentMove`, splits the step.
HAIR_SHARED_INLINE bool HairRodGuardSplits(float3 move, float3 parentMove, float restLength)
{
    const float3 d = move - parentMove;
    const float limit = HAIR_ROD_GUARD_FORECAST * restLength;
    return HAIR_SF_DOT(d, d) > limit * limit;
}

// The ticks of the part that starts at `tick` (> 0): the largest dyadic interval aligned there, at most a base substep.
HAIR_SHARED_INLINE unsigned int HairRodGuardNextTicks(unsigned int tick)
{
    const unsigned int aligned = tick & (0u - tick);
    return aligned < HAIR_ROD_GUARD_TICKS ? aligned : HAIR_ROD_GUARD_TICKS;
}

// The rigid pose a frame's substeps take (hair.sim rod_pose_path): the transform the hair, its root and its colliders
// follow, as a rotation, a uniform scale and a translation, world = R (local) s + t. Between the frame's two poses the
// rotation is interpolated along the arc (normalized lerp of the quaternions, the shorter way: not constant speed, but
// every substep pose is a rigid motion, which is what keeps a pin's distance to a collider that turns with it) and the
// translation and scale linearly.
struct HairRodPose {
    HairQuat rotation;
    float3 translation;
    float scale;
};

HAIR_SHARED_INLINE HairRodPose HairRodPoseLerp(HairRodPose a, HairRodPose b, float t)
{
    HairRodPose pose;
    pose.rotation = HairQuatNlerp(a.rotation, b.rotation, t);
    pose.translation = a.translation + (b.translation - a.translation) * t;
    pose.scale = a.scale + (b.scale - a.scale) * t;
    return pose;
}

HAIR_SHARED_INLINE float3 HairRodPoseApply(HairRodPose pose, float3 local)
{
    return HairQuatRotate(pose.rotation, local) * pose.scale + pose.translation;
}

HAIR_SHARED_INLINE float3 HairRodPoseLocal(HairRodPose pose, float3 world)
{
    return HairQuatRotate(HairQuatConjugate(pose.rotation), world - pose.translation) * (1.0f / HAIR_SF_MAX(pose.scale, 1.0e-12f));
}

// Where pose `to` takes a world point that moves with pose `from`.
HAIR_SHARED_INLINE float3 HairRodPoseCarry(HairRodPose from, HairRodPose to, float3 world)
{
    return HairRodPoseApply(to, HairRodPoseLocal(from, world));
}

// A point that follows the pose at substep share `t` (the pins, the shape pull's goal): the frame's start, `start` (where
// the last frame left it, at pose `from`), and its end, `end` (at pose `to`), each carried to the substep's pose `at`, and
// blended by `t`. Under a rigid attachment both carried points are the same; under skinning that also deforms they are
// not, and the blend goes from one to the other. With no rotation this is the chord the pins took before.
HAIR_SHARED_INLINE float3 HairRodPosePoint(HairRodPose from, HairRodPose to, HairRodPose at, float3 start, float3 end, float t)
{
    const float3 a = HairRodPoseCarry(from, at, start);
    const float3 b = HairRodPoseCarry(to, at, end);
    return a + (b - a) * t;
}

// Step S11b, the collider broad phase (hairSimulate.hlsl, "the broad phase"; the CPU reference's Frame): each guide keeps, for
// the frame, the colliders whose swept box comes within its own swept box (points' starts and rigid ends, grown by its motion
// estimate, HAIR_SIM_BROAD_SLACK and the margin). Every collider loop takes only those, and its substeps and sleep their travel.
#define HAIR_SIM_BROAD_SLACK 0.01f

// How far a point carried by the pose path from rotation `a` to `b` (normalized lerp) strays from the chord between its two
// ends at the same share, `reach` being its distance from the pose's translation: at most twice the arc's sagitta, and at
// most the chord (both twice what nlerp reaches, checked numerically to 180 degrees). The translation's linear part cancels.
HAIR_SHARED_INLINE float HairBroadBulge(HairQuat a, HairQuat b, float reach)
{
    const float c = HAIR_SF_ABS(HAIR_SF_DOT(a.v, b.v) + a.w * b.w); // the cosine of half the turn
    const float sagitta = 4.0f * HAIR_SF_MAX(1.0f - c, 0.0f);
    const float chord = 2.0f * HAIR_SF_SQRT(HAIR_SF_MAX(1.0f - c * c, 0.0f));
    return reach * (sagitta < chord ? sagitta : chord);
}

// Whether boxes (low, high) A grown by `grow` and B overlap.
HAIR_SHARED_INLINE bool HairBroadOverlap(float3 lowA, float3 highA, float grow, float3 lowB, float3 highB)
{
    return lowA.x - grow <= highB.x && lowB.x <= highA.x + grow && lowA.y - grow <= highB.y && lowB.y <= highA.y + grow &&
        lowA.z - grow <= highB.z && lowB.z <= highA.z + grow;
}

// Step S17d, the fast solver (hairSimulate.hlsl's HAIR_SOLVER_FAST and its CPU reference HairFastCpu.h; docs/hair.md, "The fast
// solver"). Point i's bend constraint C = x_i - x_p - o, o the rest offset turned with the parent segment (the smallest rotation
// from its rest direction), has gradient I at the point, -(I + M) at the parent and M at the grandparent (M: how o turns with the
// parent segment). One XPBD step with unit masses (weight 0: kinematic) at `compliance` (over h^2): the point moves by
// `multiplier`, the parent by -(multiplier + turned), the grandparent by `turned`, each times its weight. The sweep takes it root to
// tip, then tip to root (symmetric Gauss-Seidel). A parent segment of zero length takes its rest direction.
#define HAIR_FAST_BEND_FACTOR 1.0f       // the bend compliance's calibration (on HairRodBendComplianceOf's): the direct solve's (S17d2)
#define HAIR_FAST_SWEEP_FACTOR 2.0f      // ... and S17d's symmetric sweep's, the fallback of an instance without scratch rows
#define HAIR_FAST_STRETCH_PASSES 3u      // collide + exact stretch passes before the last collision and the length pass
#define HAIR_FAST_LEADER_DAMPING 0.9f    // the length pass's velocity correction (Mueller et al. 2012's s_damping)
#define HAIR_FAST_MAX_REST_SHIFT 0.25f   // step S17e: a sag-free rest offset's move over its segment's length, at most (SolveFastRest's bound)

// Step S17e: the sag-free rest state's move of point i's rest offset (HairRod.h's SolveFastRest): its multipliers (`bend`, per unit
// build gravity) times its bend compliance (the solve's, without h^2) and gravity over the build gravity, at most `cap` of its segment.
HAIR_SHARED_INLINE float3 HairFastRestShift(float3 bend, float compliance, float forceScale, float segmentLength, float cap)
{
    const float3 shift = bend * (compliance * forceScale);
    const float size = HAIR_SF_SQRT(HAIR_SF_DOT(shift, shift));
    const float limit = cap * segmentLength;
    return size > limit ? shift * (limit / size) : shift;
}

struct HairFastBendStep {
    float3 multiplier;
    float3 turned;
};

HAIR_SHARED_INLINE HairFastBendStep HairFastBend(float3 x, float3 parent, float3 grand, float3 restDirection, float3 restOffset, float selfWeight,
    float parentWeight, float grandWeight, float compliance, float3 lambda)
{
    const float3 parentSegment = parent - grand;
    const float parentLength = HAIR_SF_MAX(HAIR_SF_SQRT(HAIR_SF_DOT(parentSegment, parentSegment)), 1.0e-9f);
    const float3 direction = HairSfNormalize(parentSegment, restDirection);
    const float3 offset = HairSfRotateBetween(restDirection, direction, restOffset);
    const float turn = HAIR_SF_SQRT(HAIR_SF_DOT(offset, offset)) / parentLength;
    const float weights = selfWeight + parentWeight * (1.0f + turn) * (1.0f + turn) + grandWeight * turn * turn;
    HairFastBendStep step;
    step.multiplier = weights > 0.0f ? (parent + offset - x - lambda * compliance) * (1.0f / (weights + compliance)) : HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f);
    step.turned = HAIR_SF_CROSS(HAIR_SF_CROSS(offset, step.multiplier), direction) * (1.0f / parentLength); // M^T multiplier
    return step;
}

// Step S17d2, the fast solver's direct bend solve (docs/hair.md, "The fast solver"): the bend constraints above, all of a guide's,
// solved exactly once a substep (one linearised XPBD step, multipliers from zero) by a block factorization of the chain's system
// (J W J^T + compliance) lambda = -C. Row i couples rows i-1 and i-2 (they share points), so the factorization is banded:
// one sweep root to tip factors and eliminates, one tip to root substitutes back and moves the points (Deul et al. 2018's direct
// solver on a chain, positions only). M_i (how the rest offset o turns with the parent segment d of length l, the smallest
// rotation) is (o.d I - d o^T) / l, the matrix of HairFastBend's `turned`. 3x3 matrices are three rows.
struct HairFastMat3 {
    float3 r0;
    float3 r1;
    float3 r2;
};

HAIR_SHARED_INLINE HairFastMat3 HairFastMat(float3 r0, float3 r1, float3 r2)
{
    HairFastMat3 m;
    m.r0 = r0;
    m.r1 = r1;
    m.r2 = r2;
    return m;
}

HAIR_SHARED_INLINE HairFastMat3 HairFastMatScaled(float s) // s I
{
    return HairFastMat(HAIR_SF_FLOAT3(s, 0.0f, 0.0f), HAIR_SF_FLOAT3(0.0f, s, 0.0f), HAIR_SF_FLOAT3(0.0f, 0.0f, s));
}

HAIR_SHARED_INLINE HairFastMat3 HairFastMatAdd(HairFastMat3 a, HairFastMat3 b, float s) // a + s b
{
    return HairFastMat(a.r0 + b.r0 * s, a.r1 + b.r1 * s, a.r2 + b.r2 * s);
}

HAIR_SHARED_INLINE float3 HairFastMatVec(HairFastMat3 a, float3 v) // a v
{
    return HAIR_SF_FLOAT3(HAIR_SF_DOT(a.r0, v), HAIR_SF_DOT(a.r1, v), HAIR_SF_DOT(a.r2, v));
}

HAIR_SHARED_INLINE float3 HairFastMatTVec(HairFastMat3 a, float3 v) // a^T v
{
    return a.r0 * v.x + a.r1 * v.y + a.r2 * v.z;
}

HAIR_SHARED_INLINE HairFastMat3 HairFastMatMul(HairFastMat3 a, HairFastMat3 b) // a b
{
    return HairFastMat(HairFastMatTVec(b, a.r0), HairFastMatTVec(b, a.r1), HairFastMatTVec(b, a.r2));
}

HAIR_SHARED_INLINE HairFastMat3 HairFastMatMulT(HairFastMat3 a, HairFastMat3 b) // a b^T
{
    return HairFastMat(HairFastMatVec(b, a.r0), HairFastMatVec(b, a.r1), HairFastMatVec(b, a.r2));
}

HAIR_SHARED_INLINE HairFastMat3 HairFastMatTranspose(HairFastMat3 a)
{
    return HairFastMat(HAIR_SF_FLOAT3(a.r0.x, a.r1.x, a.r2.x), HAIR_SF_FLOAT3(a.r0.y, a.r1.y, a.r2.y), HAIR_SF_FLOAT3(a.r0.z, a.r1.z, a.r2.z));
}

// Row i's constraint and turn: C = x - parent - o (returned), M = (s I - d o^T) / l as (d, o, s / l, 1 / l).
struct HairFastBendRowState {
    float3 c;
    float3 d;
    float3 o;
    float sOverL;
    float invL;
};

HAIR_SHARED_INLINE HairFastBendRowState HairFastBendRow(float3 x, float3 parent, float3 grand, float3 restDirection, float3 restOffset)
{
    const float3 parentSegment = parent - grand;
    HairFastBendRowState row;
    row.invL = 1.0f / HAIR_SF_MAX(HAIR_SF_SQRT(HAIR_SF_DOT(parentSegment, parentSegment)), 1.0e-9f);
    row.d = HairSfNormalize(parentSegment, restDirection);
    row.o = HairSfRotateBetween(restDirection, row.d, restOffset);
    row.c = x - parent - row.o;
    row.sOverL = HAIR_SF_DOT(row.o, row.d) * row.invL;
    return row;
}

HAIR_SHARED_INLINE HairFastMat3 HairFastTurnMatrix(float3 d, float3 o, float sOverL, float invL) // M
{
    return HairFastMat(HAIR_SF_FLOAT3(sOverL, 0.0f, 0.0f) - o * (d.x * invL), HAIR_SF_FLOAT3(0.0f, sOverL, 0.0f) - o * (d.y * invL),
        HAIR_SF_FLOAT3(0.0f, 0.0f, sOverL) - o * (d.z * invL));
}

HAIR_SHARED_INLINE float3 HairFastTurnTVec(float3 d, float3 o, float sOverL, float invL, float3 v) // M^T v
{
    return v * sOverL - o * (HAIR_SF_DOT(d, v) * invL);
}

// The system's blocks of row i (weights w: the point, its parent, its grandparent; M: row i's, Mp: row i-1's turn):
// A_ii = (w + wp + compliance) I + wp (M + M^T) + (wp + wg) M M^T, A_i,i-1 = -wp (I + M) - wg M (I + Mp)^T, A_i,i-2 = wg M.
// One row of the factorization, in the rod's block Cholesky form (hairRod.hlsli's HairFactorRow4): C2 = A_i,i-2 R_{i-2}^-T,
// C1 = (A_i,i-1 - C2 C1_{i-1}^T) R_{i-1}^-T, S = A_ii - C1 C1^T - C2 C2^T = R R^T. S is then exactly symmetric in floating point;
// the LDL^T form (D_i = A_ii - L D L^T terms, an inverse of the slightly asymmetric D) fed rounding back into the recursion and the
// solve blew up past ~48 segments of a 10 cm fibre. Step S17h: the substitutions in the same Cholesky form (R u = b root to tip,
// R^T lambda = u tip to root: u_i = Q (b_i - C1 u_{i-1} - C2 u_{i-2}), lambda_i = Q^T (u_i - C1_{i+1}^T lambda_{i+1} - C2_{i+2}^T
// lambda_{i+2}); Q = R^-1, lower triangular), with no L = C Q or D^-1 = Q^T Q products (S17d2 kept those for LDL^T substitutions).
// In: row i's and i-1's turns and weights, rows i-1's and i-2's Q and row i-1's C1. A row whose points are all kinematic takes S = I
// and no coupling (its right side is 0).
struct HairFastFactorRow {
    HairFastMat3 q;  // R_i^-1 (lower triangular)
    HairFastMat3 c1; // C1 = R(i, i-1) (carried to row i+1)
    HairFastMat3 c2; // C2 = R(i, i-2)
};

HAIR_SHARED_INLINE float3 HairFastLowerVec(HairFastMat3 q, float3 v) // q v, q lower triangular
{
    return HAIR_SF_FLOAT3(q.r0.x * v.x, q.r1.x * v.x + q.r1.y * v.y, q.r2.x * v.x + q.r2.y * v.y + q.r2.z * v.z);
}

HAIR_SHARED_INLINE float3 HairFastLowerTVec(HairFastMat3 q, float3 v) // q^T v, q lower triangular
{
    return HAIR_SF_FLOAT3(q.r0.x * v.x + q.r1.x * v.y + q.r2.x * v.z, q.r1.y * v.y + q.r2.y * v.z, q.r2.z * v.z);
}

// R^-1 of the lower Cholesky factor R of a symmetric positive definite S (R R^T = S).
HAIR_SHARED_INLINE HairFastMat3 HairFastCholeskyInverse(HairFastMat3 s)
{
    const float r00 = HAIR_SF_SQRT(HAIR_SF_MAX(s.r0.x, 1.0e-30f));
    const float r10 = s.r1.x / r00;
    const float r20 = s.r2.x / r00;
    const float r11 = HAIR_SF_SQRT(HAIR_SF_MAX(s.r1.y - r10 * r10, 1.0e-30f));
    const float r21 = (s.r2.y - r20 * r10) / r11;
    const float r22 = HAIR_SF_SQRT(HAIR_SF_MAX(s.r2.z - r20 * r20 - r21 * r21, 1.0e-30f));
    const float q00 = 1.0f / r00;
    const float q11 = 1.0f / r11;
    const float q22 = 1.0f / r22;
    const float q10 = -r10 * q11 * q00;
    const float q21 = -r21 * q22 * q11;
    const float q20 = -(q21 * r10 + q22 * r20) * q00;
    return HairFastMat(HAIR_SF_FLOAT3(q00, 0.0f, 0.0f), HAIR_SF_FLOAT3(q10, q11, 0.0f), HAIR_SF_FLOAT3(q20, q21, q22));
}

HAIR_SHARED_INLINE HairFastFactorRow HairFastFactor(HairFastMat3 turn, HairFastMat3 parentTurn, float selfWeight, float parentWeight, float grandWeight,
    float compliance, HairFastMat3 q1, HairFastMat3 q2, HairFastMat3 c1Before)
{
    const HairFastMat3 identity = HairFastMatScaled(1.0f);
    const HairFastMat3 diagonal = HairFastMatAdd(HairFastMatAdd(HairFastMatScaled(selfWeight + parentWeight + compliance),
        HairFastMatAdd(turn, HairFastMatTranspose(turn), 1.0f), parentWeight), HairFastMatMulT(turn, turn), parentWeight + grandWeight);
    const HairFastMat3 parent = HairFastMatAdd(HairFastMatAdd(HairFastMatScaled(0.0f), HairFastMatAdd(identity, turn, 1.0f), -parentWeight),
        HairFastMatMulT(turn, HairFastMatAdd(identity, parentTurn, 1.0f)), -grandWeight);
    HairFastFactorRow row;
    row.c2 = HairFastMatMulT(HairFastMatAdd(HairFastMatScaled(0.0f), turn, grandWeight), q2);
    row.c1 = HairFastMatMulT(HairFastMatAdd(parent, HairFastMatMulT(row.c2, c1Before), -1.0f), q1);
    HairFastMat3 s = HairFastMatAdd(HairFastMatAdd(diagonal, HairFastMatMulT(row.c2, row.c2), -1.0f), HairFastMatMulT(row.c1, row.c1), -1.0f);
    if (selfWeight + parentWeight + grandWeight == 0.0f)
    {
        s = identity;
    }
    row.q = HairFastCholeskyInverse(s);
    return row;
}

// The length pass (follow the leader, Mueller et al. 2012): the move that puts a point at its rest length from its parent along
// their segment (along the rest direction if they coincide); with `tolerance` above 0, only a segment whose length is off its rest
// length by more than that share, back to the nearer bound (the clamp after the last collision).
#define HAIR_FAST_LENGTH_TOLERANCE 0.01f
HAIR_SHARED_INLINE float3 HairFastLeaderMove(float3 x, float3 parent, float3 restSegment, float3 fallback, float tolerance)
{
    const float restLength = HAIR_SF_SQRT(HAIR_SF_DOT(restSegment, restSegment));
    const float3 segment = x - parent;
    const float length = HAIR_SF_SQRT(HAIR_SF_DOT(segment, segment));
    const float high = restLength * (1.0f + tolerance);
    const float low = restLength * (1.0f - tolerance);
    if (tolerance > 0.0f && length <= high && length >= low)
    {
        return HAIR_SF_FLOAT3(0.0f, 0.0f, 0.0f);
    }
    return parent + HairSfNormalize(segment, HairSfNormalize(restSegment, fallback)) * (length > high ? high : low) - x;
}

// Step S17i: a released sliding tie gives its slide back before it lets go (docs/hair.md, "Ties, bundles and braids (S7)"): its tie point
// stays pinned and goes back along the ring's axis at HAIR_TIE_GIVE_BACK_SPEED, and the tie's pins drop once the slide is 0. (Let go at
// once, the length the slide had put between the pins came back within a substep: 3.6 m/s on the rod, 18.8 under its guarded substep, 5.6
// on the fast solver.) The slide left after a substep of `seconds`.
#define HAIR_TIE_GIVE_BACK_SPEED 0.5f // m/s
HAIR_SHARED_INLINE float HairTieGiveBack(float slide, float seconds)
{
    const float left = HAIR_SF_MAX(HAIR_SF_ABS(slide) - HAIR_TIE_GIVE_BACK_SPEED * seconds, 0.0f);
    return slide < 0.0f ? -left : left;
}

#ifdef __cplusplus
} // namespace br::hair
#endif

#endif // BR_HAIR_ROD_SHARED_H
