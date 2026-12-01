#ifndef BR_HAIR_CONTACT_SHARED_H
#define BR_HAIR_CONTACT_SHARED_H

// Step S10b (docs/hair.md, "Guide contacts"): sparse frictional contacts between guides, written once for C++ and HLSL
// like HairRodShared.h. The contact pass (hairContact.hlsl) and the CPU reference (HairContactCpu.h) run this text.
//
// A guide stands for a lock of hair of radius r (its bound strands' spread about it; HairGuideContactRadii). Two
// segments of different guides whose closest points come within the sum of their radii touch. A contact is a pair of
// segment parameters and a force: a normal force, unilateral, and a tangential one bounded by Coulomb's cone and held
// against a static anchor, the material points of both segments where the contact last stuck. The force is constant over
// the frame that follows (each guide's substeps take it as an acceleration, like gravity) and equal and opposite on the
// two guides, so momentum is conserved exactly; its change from frame to frame is one projected Jacobi step on the
// contact's relative velocity at the frame's start (Moreau's velocity-level contact, warm started from the last frame's
// force): it takes the approach out (inelastic), keeps the contact closing no faster than its gap allows, and pushes a
// penetration or an anchor's slip back by a share a frame. Each point's inverse mass in that step is its count of contacts
// over its represented mass (mass splitting, so several contacts on one point do not overshoot together).

#include "Hair/HairBendRowShared.h" // float3 and the HAIR_SF_ spellings

#ifdef __cplusplus
namespace br::hair {
#endif

// The most contacts one segment owns (the lower of the two global guide point rows owns a pair, so a segment takes part
// in about twice as many). A new candidate takes a free slot or the slot of a farther candidate.
#define HAIR_CONTACT_SLOTS 4u
// The share of a penetration (or an anchor's slip) the next frame's force pushes back.
#define HAIR_CONTACT_BIAS 0.2f
// Pairs groomed closer than this share of their contact distance are the same lock: no contact between them.
#define HAIR_CONTACT_SAME_LOCK 0.25f
// A candidate within this share of its contact distance beyond it becomes a contact (speculative: it acts only if the
// segments close the gap in the frame); a contact with no force is let go once its gap passes the release share.
#define HAIR_CONTACT_FIND_SHARE 0.25f
#define HAIR_CONTACT_RELEASE_SHARE 0.5f
// Contacts hold slow hair: a pair whose contact points move apart or together faster than this (m/s) takes no force or move
// that frame (it keeps its slot). The force is a frame late, so it cannot stop an impact: at 0.5 m/s the points cover 8 mm,
// two contact distances, in a frame; fast hair passes through as it does without contacts.
#define HAIR_CONTACT_SPEED_LIMIT 0.5f
// The load buffer's fixed point: momentum in units of the groom's mean guide point mass times this many m/s.
#define HAIR_CONTACT_MOMENTUM_UNIT 1.0e-6f
// And for a move (metres). A point's moves a frame, summed over its contacts, are cut to HAIR_CONTACT_MOVE_LIMIT.
#define HAIR_CONTACT_MOVE_UNIT 1.0e-8f
#define HAIR_CONTACT_MOVE_LIMIT 0.001f

// A contact keeps the side it was found on while its segments are less than its contact distance through each other; further
// they have passed through (an impact the frame-late force could not stop) and the contact is let go, as hair without contacts
// would pass. (Kept through any depth, the contacts' moves grew with the depth and threw points off at 10-20 m/s.)

// The closest points of segments p0-p1 and q0-q1: their parameters s on the first and t on the second, both in [0, 1].
HAIR_SHARED_INLINE void HairContactClosest(float3 p0, float3 p1, float3 q0, float3 q1, HAIR_SF_OUT(float) s, HAIR_SF_OUT(float) t)
{
    const float3 d1 = p1 - p0;
    const float3 d2 = q1 - q0;
    const float3 r = p0 - q0;
    const float a = HAIR_SF_DOT(d1, d1);
    const float e = HAIR_SF_DOT(d2, d2);
    const float f = HAIR_SF_DOT(d2, r);
    const float c = HAIR_SF_DOT(d1, r);
    const float b = HAIR_SF_DOT(d1, d2);
    const float denominator = a * e - b * b;
    s = denominator > 1.0e-12f * a * e && a > 1.0e-20f ? (b * f - c * e) / denominator : 0.0f;
    s = s < 0.0f ? 0.0f : (s > 1.0f ? 1.0f : s);
    t = e > 1.0e-20f ? (b * s + f) / e : 0.0f;
    if (t < 0.0f)
    {
        t = 0.0f;
        s = a > 1.0e-20f ? -c / a : 0.0f;
    }
    else if (t > 1.0f)
    {
        t = 1.0f;
        s = a > 1.0e-20f ? (b - c) / a : 0.0f;
    }
    s = s < 0.0f ? 0.0f : (s > 1.0f ? 1.0f : s);
}

// A contact point's inverse mass at parameter s of a segment whose ends have inverse masses w0 and w1 (an impulse there
// is shared between them by the parameter).
HAIR_SHARED_INLINE float HairContactInverseMass(float s, float w0, float w1)
{
    return (1.0f - s) * (1.0f - s) * w0 + s * s * w1;
}

// How many of its own points a contact's point moves with over a frame of `seconds`: a bending wave covers about
// (EI / rho A)^(1/4) sqrt(T) each way in that time, so the point's inertia is the guide's over about that reach (at least
// its own). `stiffnessPerMass` is the guide's EI / rho A (m^4/s^2): HAIR_ROD_REFERENCE_LENGTH^4 times its rows' stiffness
// factor over the bend compliance at the reference length. Without it a frame's force, sized for one point's mass, was a
// tenth of what a 16 cm guide's crossing needed, and the guides fell through each other before it built up. The reach
// is one such length in all (HairContactTests.cpp: with both ways a dropped guide rang on the other for over 10 s; a
// quarter of it never closed the crossing's penetration).
HAIR_SHARED_INLINE float HairContactReach(float stiffnessPerMass, float segmentLength, float seconds)
{
    const float reach = HAIR_SF_SQRT(HAIR_SF_SQRT(HAIR_SF_MAX(stiffnessPerMass, 0.0f)) * seconds) / HAIR_SF_MAX(segmentLength, 1.0e-6f);
    return HAIR_SF_MAX(reach, 1.0f);
}

// The contact distance of a pair: the sum of the locks' radii, or their groomed distance if that is less (locks groomed
// overlapping are held where they were groomed); 0 for a pair groomed as one lock.
HAIR_SHARED_INLINE float HairContactDistance(float radii, float groomed)
{
    return groomed < HAIR_CONTACT_SAME_LOCK * radii ? 0.0f : (groomed < radii ? groomed : radii);
}

// The normal force (N, in the mass units' newtons) for the next frame of `seconds`, from the last frame's `force`, the
// relative velocity along the normal `approach` (positive apart), the gap (positive apart) and the pair's inverse mass
// `inverseMass` (both points' share). Never pulls.
HAIR_SHARED_INLINE float HairContactNormalForce(float force, float approach, float gap, float inverseMass, float seconds, float biasShare)
{
    const float bias = gap > 0.0f ? gap / seconds : biasShare * gap / seconds;
    const float impulse = force * seconds - (approach + bias) / HAIR_SF_MAX(inverseMass, 1.0e-20f);
    return impulse > 0.0f ? impulse / seconds : 0.0f;
}

// The tangential force for the next frame: held (static friction toward the anchor: the relative tangential velocity
// taken out and `slip`, the anchors' tangential distance, pushed back by HAIR_CONTACT_BIAS a frame) while it stays within
// mu_s times the normal force; past that the contact slides with mu_k times it along the holding force's direction.
// `force` and `velocity` are already in the contact's tangent plane.
HAIR_SHARED_INLINE float3 HairContactFrictionForce(float3 force, float3 velocity, float3 slip, float inverseMass, float seconds, float normalForce,
    float staticFriction, float kineticFriction, float biasShare, HAIR_SF_OUT(bool) sliding)
{
    const float3 held = force - (velocity + slip * (biasShare / seconds)) * (1.0f / (HAIR_SF_MAX(inverseMass, 1.0e-20f) * seconds));
    const float size = HAIR_SF_SQRT(HAIR_SF_DOT(held, held));
    sliding = size > staticFriction * normalForce;
    return sliding ? held * (kineticFriction * normalForce / HAIR_SF_MAX(size, 1.0e-30f)) : held;
}

// Fixed point for the load buffer's atomic adds: the nearest whole unit of a momentum (mean point masses times m/s).
HAIR_SHARED_INLINE int HairContactQuantize(float momentum)
{
    const float units = momentum / HAIR_CONTACT_MOMENTUM_UNIT;
    return units >= 0.0f ? (int)(units + 0.5f) : -(int)(0.5f - units);
}

#ifdef __cplusplus
} // namespace br::hair
#endif

#endif // BR_HAIR_CONTACT_SHARED_H
