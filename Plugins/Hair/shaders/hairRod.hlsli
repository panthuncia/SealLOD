#ifndef HAIR_ROD_HLSLI
#define HAIR_ROD_HLSLI

// The rod solver (HairSimFrameGPU::solver HAIR_SOLVER_ROD), called by hairSimulate.hlsl: a guide is a Kirchhoff rod (an
// inextensible, unshearable Cosserat rod) with a material frame per segment (Hair.GuideFrames), bend and twist measured
// between neighbouring frames, and a sag-free rest state (HairGuideRodRest). HairRodShared.h holds the rows, the frames
// and the block arithmetic, the same text HairCoreTests runs on the CPU (tests/HairRodCpu.h); docs/hair.md, "The rod
// solver" and "Rod corrections (S1)", has the model.
//
// A substep, after the integration and the shape pull: the colliders are projected and the points they hold are in
// contact (and, with hair.sim rod_stick, held by static friction where the collider has carried them: HairRodHeld); the
// frames are carried onto their segments as they now are (HairRodCarryFrames); one banded solve takes bend,
// stretch and twist of the whole strand at once (four rows a point: two bend rows, the stretch row of its segment and the
// twist row of its joint, block pentadiagonal with 4x4 blocks, factored by block Cholesky from the root and solved from
// the tip), with a point in contact unable to move into its colliders, and taken again without the contacts it would
// pull on (unilateral contact); then collide (the first time with Coulomb friction, HairRodFrictionMove) and the exact
// stretch solve, three times, and collide; then the frames' update to torque equilibrium (HairRodUpdateFrames, iterated).
//
// Between the sweeps a point's factors live in its own guide row (the lower triangle of L_ii in scratch0, scratch1,
// solverSeconds, guideState, previousRigid and rigid: fields the solver rewrites before anyone reads them) and in five
// float4 of Hair.SimScratch (L(i, i-1)'s four rows and the forward solution; the back sweep leaves the move it gave the
// point and its normal reaction in the last). The back sweep puts rigid, previousRigid and solverSeconds back. A point's
// guideBlend holds, through a substep, the normal reaction its contacts gave it (metres: every correction along a
// collider's normal) up to the friction, which it bounds.
//
// Hair.GuideFrames holds two float4 a guide row: the frame of the segment that starts at the row's point (a quaternion
// from the groom's rest space to the world), this frame's and the previous frame's (for the evaluate pass's previous
// positions). The last point's row holds none.

#include "Hair/HairRodShared.h"

#define HAIR_ROD_SCRATCH_STRIDE 6u
// The sixth float4 of a point's scratch: the move static friction made to hold it on its collider at the substep's start
// (w 1), which a point that then slides gives back (HairRodUndoSolve).
#define HAIR_ROD_SCRATCH_HELD 5u
// A point within this distance of a collider's margin is in contact: the solve does not let it into the surface.
#define HAIR_ROD_CONTACT_BAND 1.0e-5f
// The most solves a substep takes: each after the first lets go of the contacts the one before would have pulled on. The
// last keeps the contacts it has.
#define HAIR_ROD_CONTACT_SOLVES 3u
// The frames' update is a Newton step of the twist energy over the frames' turns; it is repeated until no frame turns by
// more than HAIR_ROD_TWIST_TOLERANCE radians, at most HAIR_ROD_TWIST_ITERATIONS times (docs/hair.md, "Rod corrections
// (S1)", has the measurements these come from).
#define HAIR_ROD_TWIST_ITERATIONS 4u
#define HAIR_ROD_TWIST_TOLERANCE 1.0e-4f

struct HairRodParameters
{
    float bendCompliance; // at segments of HAIR_ROD_REFERENCE_LENGTH
    float twistRatio;     // GJ / EI
    float inverseStepSquared;
    float substepSeconds;
    float forceScale;     // gravity's magnitude over the build gravity
    float scale;          // the entity's: groom lengths to world lengths
    float margin;         // collision margin
    float staticFriction; // mu_s: how much tangential holding a held point's normal reaction allows
    float exactBend;      // 1: the bend rows as the exact gradient of the bend energy (hair.sim rod_exact_bend, step S4b)
    float admit;          // 1: contact admission (hair.sim rod_admit, step S4c)
    float fold;           // 1: the fold-aware bend energy and twist guard (hair.sim rod_fold, step S4c)
};

// Which contact normals of each point the solve has let go of this substep: bit i - 2 of a uint2 is point i's (a guide
// has at most 65 points). `a` for a point's first contact normal, `b` for its second (HairRodContactNormals' order).
// `held`: the points static friction holds where they lay at the substep's start (the solve does not move them), and
// `slid`: those of them it could not hold, which slide from the next solve on.
struct HairRodReleased
{
    uint2 a;
    uint2 b;
    uint2 held;
    uint2 slid;
};


bool HairRodBit(uint2 mask, uint i)
{
    const uint bit = i - 2u;
    return (((bit < 32u ? mask.x : mask.y) >> (bit & 31u)) & 1u) != 0u;
}

uint2 HairRodSetBit(uint2 mask, uint i)
{
    const uint bit = i - 2u;
    return bit < 32u ? uint2(mask.x | (1u << bit), mask.y) : uint2(mask.x, mask.y | (1u << (bit & 31u)));
}

// A point held by static friction in this solve: held at the start, not slid since, its first normal not let go of.
bool HairRodHeld(HairRodReleased released, uint i)
{
    return HairRodBit(released.held, i) && !HairRodBit(released.slid, i) && !HairRodBit(released.a, i);
}

HairQuat HairRodLoadFrame(RWStructuredBuffer<float4> frames, uint row, uint slot)
{
    const float4 f = frames[2u * row + slot];
    return HairQuatMake(f.xyz, f.w);
}

void HairRodStoreFrame(RWStructuredBuffer<float4> frames, uint row, uint slot, HairQuat q)
{
    frames[2u * row + slot] = float4(q.v, q.w);
}

// The root's orientation: groom rest space -> world (HairFollowRoot without position or scale).
HairQuat HairRodRootRotation(HairRootFollow follow)
{
    return HairQuatFromColumns(mul(mul(follow.restBasis, float3(1.0f, 0.0f, 0.0f)), follow.basis),
        mul(mul(follow.restBasis, float3(0.0f, 1.0f, 0.0f)), follow.basis), mul(mul(follow.restBasis, float3(0.0f, 0.0f, 1.0f)), follow.basis));
}

// The normals of the first two colliders whose surface (plus the margin) a point is on (zero for none), colliders at this
// substep's pose: the surface as it is when the solve runs.
void HairRodContactNormals(float3 x, HairColliderMotion motions[HAIR_MAX_COLLIDERS_PER_INSTANCE], uint colliderCount, float frameShare,
    float margin, out float3 a, out float3 b)
{
    a = float3(0.0f, 0.0f, 0.0f);
    b = a;
    uint found = 0u;
    for (uint c = 0u; c < colliderCount; ++c)
    {
        const HairColliderMotion motion = motions[c];
        float3 nearest;
        float parameter;
        const float gap = HairCapsuleDistance(x, lerp(motion.a0, motion.a1, frameShare), lerp(motion.b0, motion.b1, frameShare),
            motion.radius + margin, nearest, parameter);
        if (gap <= HAIR_ROD_CONTACT_BAND && found < 2u)
        {
            const float3 n = HairSafeNormalize(x - nearest, float3(0.0f, 1.0f, 0.0f));
            if (found == 0u)
            {
                a = n;
            }
            else
            {
                b = n;
            }
            ++found;
        }
    }
}

// Contact admission (step S4c, hair.sim rod_admit): the colliders a solve took a point into, kept for the substep in the
// w of its HAIR_ROD_SCRATCH_HELD row (which only a held point uses otherwise): -(1 + a + 16 b), a and b collider indices,
// HAIR_ROD_NOT_ADMITTED for none.
#define HAIR_ROD_NOT_ADMITTED 15u

uint HairRodAdmittedCode(float4 held)
{
    return held.w < -0.5f ? (uint)(-held.w + 0.5f) - 1u : (HAIR_ROD_NOT_ADMITTED | (HAIR_ROD_NOT_ADMITTED << 4u));
}

// A point's contact in the solve: the span of the normals it has not been let go of, those of the colliders it lies on
// (gap 0) then those of the colliders admitted for it (with their gaps, at the point as it is); and the move the admitted
// ones prescribe (HairRodAdmittedMove; zero without).
HairRodContact HairRodPointContact(float3 x, HairColliderMotion motions[HAIR_MAX_COLLIDERS_PER_INSTANCE], uint colliderCount, float frameShare,
    float margin, HairRodReleased released, uint i, float4 held, out float3 a, out float3 b, out float3 prescribed)
{
    HairRodContactNormals(x, motions, colliderCount, frameShare, margin, a, b);
    prescribed = float3(0.0f, 0.0f, 0.0f);
    const uint code = HairRodAdmittedCode(held);
    if (code != (HAIR_ROD_NOT_ADMITTED | (HAIR_ROD_NOT_ADMITTED << 4u)))
    {
        float gapA = 0.0f;
        float gapB = 0.0f;
        for (uint slot = 0u; slot < 2u; ++slot)
        {
            const uint c = (code >> (4u * slot)) & 15u;
            if (c >= colliderCount)
            {
                continue;
            }
            const HairColliderMotion motion = motions[c];
            float3 nearest;
            float parameter;
            const float gap = HairCapsuleDistance(x, lerp(motion.a0, motion.a1, frameShare), lerp(motion.b0, motion.b1, frameShare), motion.radius + margin,
                nearest, parameter);
            const float3 n = HairSafeNormalize(x - nearest, float3(0.0f, 1.0f, 0.0f));
            if (dot(a, a) < 0.5f)
            {
                a = n;
                gapA = gap;
            }
            else if (dot(b, b) < 0.5f)
            {
                b = n;
                gapB = gap;
            }
        }
        prescribed = HairRodAdmittedMove(a, gapA, b, gapB, !HairRodBit(released.a, i), !HairRodBit(released.b, i));
    }
    HairRodContact contact = HairRodContactSpan(a, b, !HairRodBit(released.a, i), !HairRodBit(released.b, i));
    contact.keep = HairRodHeld(released, i) && dot(contact.e0, contact.e0) > 0.5f ? 0.0f : 1.0f;
    return contact;
}

// The stiffness factor of a point's rows (local stiffening, step S4a): HairGuideRodRest::stiffness, 0 meaning 1.
float HairRodStiffness(HairGuideRodRest rest)
{
    return rest.stiffness > 0.0f ? rest.stiffness : 1.0f;
}

// Point i's rows (i >= 2), and its bend compliance. `rest*` are the groom-space rest points i, i-1, i-2.
HairRodRows HairRodPointRows(RWStructuredBuffer<float4> frames, HairGuideRodRest rest, HairRodParameters p, uint base, uint i, float3 x,
    float3 parent, float3 grand, float3 restPoint, float3 restParent, float3 restGrand, float3 fallback, out float bendCompliance)
{
    const float3 restOffset = (restPoint - restParent) * p.scale;
    const float restLength = length(restOffset);
    bendCompliance = HairRodBendCompliance(p.bendCompliance, restLength) / HairRodStiffness(rest);
    const float twistCompliance = HairRodTwistCompliance(bendCompliance, p.twistRatio, restLength);
    return HairMakeRodRowsFold(x, parent, grand, HairRodLoadFrame(frames, base + i - 2u, 0u), HairSfNormalize(restParent - restGrand, fallback),
        HairRodLoadFrame(frames, base + i - 1u, 0u), HairSfNormalize(restPoint - restParent, fallback), restOffset,
        HairRodRestShift(rest.bend, bendCompliance, p.forceScale, restLength), HAIR_ROD_STRETCH_COMPLIANCE * rest.tension * p.forceScale,
        HairRodRestTwist(rest.twist * p.scale, twistCompliance, p.forceScale), fallback, p.exactBend > 0.5f, p.fold > 0.5f);
}

HairBlock4 HairRodCompliance(float bendCompliance, HairRodParameters p)
{
    return HairBlock4Diagonal(float4(bendCompliance, bendCompliance, HAIR_ROD_STRETCH_COMPLIANCE, bendCompliance / p.twistRatio) *
        p.inverseStepSquared);
}

// One solve. `traceRow`: the substep's first row in Hair.SimTrace when this guide is traced (HAIR_SIM_TRACE_* in
// HairRuntimeGPUTypes.h), HAIR_INVALID_INDEX otherwise; the solve writes each point's contact rows and multipliers there.
// Unless `lastSolve`, a contact normal the solve would pull on is let go of (`released`), and the count of those is returned:
// the moves are then taken back (HairRodUndoSolve) and the caller solves again.
uint HairRodSolve(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> scratch, RWStructuredBuffer<float4> frames,
    StructuredBuffer<HairGuideRodRest> rests, StructuredBuffer<HairPackedPoint> points, HairClusterHeader cluster, uint restBase, uint base,
    uint restRow, uint pointCount, HairRootFollow follow, HairRootFollow previousFollow, HairRodParameters p,
    HairColliderMotion motions[HAIR_MAX_COLLIDERS_PER_INSTANCE], uint colliderCount, float frameShare, RWStructuredBuffer<uint> trace, uint traceRow,
    inout HairRodReleased released, bool lastSolve, inout uint admissions)
{
    const float3 fallback = follow.basis[2];
    const float3 zero3 = float3(0.0f, 0.0f, 0.0f);
    const float4 zero4 = float4(0.0f, 0.0f, 0.0f, 0.0f);

    // From the root: rows, blocks, factors.
    HairGrad4 previousPoint = (HairGrad4)0;  // point i-1's rows at itself
    HairGrad4 previousParent = (HairGrad4)0; // ... at its parent (i-2)
    HairGrad4 previous2Point = (HairGrad4)0; // point i-2's rows at itself
    HairBlock4 lDiag1 = HairBlock4Diagonal(float4(1.0f, 1.0f, 1.0f, 1.0f));
    HairBlock4 lDiag2 = lDiag1;
    HairBlock4 lBefore1 = HairBlock4Zero();
    float4 y1 = zero4;
    float4 y2 = zero4;
    float3 x2 = guidePoints[base].position;
    float3 x1 = guidePoints[base + 1u].position;
    float3 restGrand = HairDecodePointPosition(cluster, points[restBase]);
    float3 restParent = HairDecodePointPosition(cluster, points[restBase + 1u]);
    HairRodContact contact1 = HairRodNoContact(); // the kinematic points are never in contact
    HairRodContact contact2 = contact1;
    float3 prescribed1 = zero3; // points i-1's and i-2's admitted contacts' prescribed moves
    float3 prescribed2 = zero3;
    float3 normalA;
    float3 normalB;
    float3 prescribed;
    uint i;
    for (i = 2u; i < pointCount; ++i)
    {
        HairGuidePoint state = guidePoints[base + i];
        const float3 restPoint = HairDecodePointPosition(cluster, points[restBase + i]);
        const HairRodContact contact = HairRodPointContact(state.position, motions, colliderCount, frameShare, p.margin, released, i,
            scratch[HAIR_ROD_SCRATCH_STRIDE * (base + i) + HAIR_ROD_SCRATCH_HELD], normalA, normalB, prescribed);
        float bendCompliance;
        const HairRodRows rows = HairRodPointRows(frames, rests[restRow + i], p, base, i, state.position, x1, x2, restPoint, restParent, restGrand,
            fallback, bendCompliance);
        HairBlock4 diagonal = HairBlock4Add(HairGrad4Outer(rows.own, rows.own, contact), HairRodCompliance(bendCompliance, p));
        HairBlock4 nearBlock = HairBlock4Zero();
        HairBlock4 farBlock = HairBlock4Zero();
        if (i >= 3u)
        {
            diagonal = HairBlock4Add(diagonal, HairGrad4Outer(rows.parent, rows.parent, contact1));
            nearBlock = HairGrad4Outer(rows.parent, previousPoint, contact1);
        }
        if (i >= 4u)
        {
            diagonal = HairBlock4Add(diagonal, HairGrad4Outer(rows.grand, rows.grand, contact2));
            nearBlock = HairBlock4Add(nearBlock, HairGrad4Outer(rows.grand, previousParent, contact2));
            farBlock = HairGrad4Outer(rows.grand, previous2Point, contact2);
        }
        HairBlock4 lNear;
        HairBlock4 lDiag;
        float4 y;
        // The admitted contacts' prescribed moves (zero without): -J p on the right side.
        float4 rhs = zero4 - rows.value - HairGrad4Normal(rows.own, prescribed);
        if (i >= 3u)
        {
            rhs -= HairGrad4Normal(rows.parent, prescribed1);
        }
        if (i >= 4u)
        {
            rhs -= HairGrad4Normal(rows.grand, prescribed2);
        }
        HairFactorRow4(diagonal, nearBlock, farBlock, rhs, lDiag1, lBefore1, y1, lDiag2, y2, lNear, lDiag, y);

        x2 = x1;
        x1 = state.position;
        restGrand = restParent;
        restParent = restPoint;
        contact2 = contact1;
        contact1 = contact;
        prescribed2 = prescribed1;
        prescribed1 = prescribed;
        state.scratch0 = lDiag.r0.x;
        state.scratch1 = lDiag.r1.x;
        state.solverSeconds = lDiag.r1.y;
        state.guideState = asuint(lDiag.r2.x);
        state.previousRigid = float3(lDiag.r2.y, lDiag.r2.z, lDiag.r3.x);
        state.rigid = float3(lDiag.r3.y, lDiag.r3.z, lDiag.r3.w);
        guidePoints[base + i] = state;
        const uint slot = HAIR_ROD_SCRATCH_STRIDE * (base + i);
        scratch[slot] = lNear.r0;
        scratch[slot + 1u] = lNear.r1;
        scratch[slot + 2u] = lNear.r2;
        scratch[slot + 3u] = lNear.r3;
        scratch[slot + 4u] = y;

        previous2Point = previousPoint;
        previousPoint = rows.own;
        previousParent = rows.parent;
        lDiag2 = lDiag1;
        lDiag1 = lDiag;
        lBefore1 = lNear;
        y2 = y1;
        y1 = y;
    }

    // From the tip: the multipliers, the moves, and the rows' rigid poses back.
    float3 movedPoint = zero3;  // point i's move so far
    float3 movedParent = zero3; // i-1's
    float3 movedGrand = zero3;  // i-2's
    float4 lambda1 = zero4;
    float4 lambda2 = zero4;
    HairGrad4 nextGrand = (HairGrad4)0;  // point i+1's rows at its grandparent (i-1)
    HairGrad4 next2Grand = (HairGrad4)0; // point i+2's rows at i
    HairBlock4 nearAfter = HairBlock4Zero(); // L(i+1, i)
    const uint last = pointCount - 1u;
    float3 restPoint = HairDecodePointPosition(cluster, points[restBase + last]);
    restParent = HairDecodePointPosition(cluster, points[restBase + last - 1u]);
    float3 xParent = guidePoints[base + last - 1u].position;
    uint releases = 0u;
    for (i = last; i >= 2u; --i)
    {
        HairGuidePoint state = guidePoints[base + i];
        restGrand = HairDecodePointPosition(cluster, points[restBase + i - 2u]);
        const float3 xGrand = guidePoints[base + i - 2u].position;
        const uint heldSlot = HAIR_ROD_SCRATCH_STRIDE * (base + i) + HAIR_ROD_SCRATCH_HELD;
        const float4 heldRow = scratch[heldSlot];
        const HairRodContact contact = HairRodPointContact(state.position, motions, colliderCount, frameShare, p.margin, released, i, heldRow, normalA, normalB,
            prescribed);
        float bendCompliance;
        const HairRodRows rows = HairRodPointRows(frames, rests[restRow + i], p, base, i, state.position, xParent, xGrand, restPoint, restParent,
            restGrand, fallback, bendCompliance);
        const uint slot = HAIR_ROD_SCRATCH_STRIDE * (base + i);
        HairBlock4 lNear;
        lNear.r0 = scratch[slot];
        lNear.r1 = scratch[slot + 1u];
        lNear.r2 = scratch[slot + 2u];
        lNear.r3 = scratch[slot + 3u];
        const float4 y = scratch[slot + 4u];
        HairBlock4 lDiag;
        lDiag.r0 = float4(state.scratch0, 0.0f, 0.0f, 0.0f);
        lDiag.r1 = float4(state.scratch1, state.solverSeconds, 0.0f, 0.0f);
        lDiag.r2 = float4(asfloat(state.guideState), state.previousRigid.x, state.previousRigid.y, 0.0f);
        lDiag.r3 = float4(state.previousRigid.z, state.rigid.x, state.rigid.y, state.rigid.z);
        const HairBlock4 farAfterT = HairBlock4Transpose(HairGrad4Outer(next2Grand, rows.own, contact)); // zero until i + 2 is a point
        const float4 lambda = HairBackRow4(lDiag, y, nearAfter, lambda1, farAfterT, lambda2);
        movedPoint += HairGrad4Apply(rows.own, lambda);
        if (i >= 3u)
        {
            movedParent += HairGrad4Apply(rows.parent, lambda);
        }
        if (i >= 4u)
        {
            movedGrand += HairGrad4Apply(rows.grand, lambda);
        }

        // A point is written when the loop reaches it: the rows of i+1 and i+2 that also move it came first. A point
        // in contact does not move into its colliders, and a normal the move would pull it away from is let go of.
        // `wanted`: the move the rows give it against what its admitted contacts prescribe.
        const float3 wanted = movedPoint - prescribed;
        if (!lastSolve && p.admit > 0.5f && !HairRodBit(released.a, i) && !HairRodBit(released.b, i) && !HairRodBit(released.held, i))
        {
            // Contact admission (step S4c): a collider the point was not on that this solve takes it into is taken in.
            const float3 end = state.position + HairContactFilter(movedPoint, contact) + prescribed;
            uint code = HairRodAdmittedCode(heldRow);
            const uint had = (dot(contact.e0, contact.e0) > 0.5f ? 1u : 0u) + (dot(contact.e1, contact.e1) > 0.5f ? 1u : 0u);
            uint count = had;
            for (uint c = 0u; c < colliderCount && count < 2u; ++c)
            {
                if (c == (code & 15u) || c == ((code >> 4u) & 15u))
                {
                    continue;
                }
                const HairColliderMotion motion = motions[c];
                const float3 a = lerp(motion.a0, motion.a1, frameShare);
                const float3 b = lerp(motion.b0, motion.b1, frameShare);
                float3 nearest;
                float parameter;
                if (HairCapsuleDistance(state.position, a, b, motion.radius + p.margin, nearest, parameter) <= HAIR_ROD_CONTACT_BAND ||
                    HairCapsuleDistance(end, a, b, motion.radius + p.margin, nearest, parameter) >= -HAIR_ROD_CONTACT_BAND)
                {
                    continue; // lies on it already, or the solve does not take it in
                }
                code = (code & 15u) == HAIR_ROD_NOT_ADMITTED ? (code & 0xF0u) | c : (code & 15u) | (c << 4u);
                ++count;
            }
            if (count > had)
            {
                scratch[heldSlot] = float4(0.0f, 0.0f, 0.0f, -(float)(code + 1u));
                releases += count - had;
                admissions += count - had;
            }
        }
        if (!lastSolve)
        {
            bool releaseA;
            bool releaseB;
            HairRodContactRelease(wanted, normalA, normalB, !HairRodBit(released.a, i), !HairRodBit(released.b, i), releaseA, releaseB);
            if (contact.keep == 0.0f)
            {
                // A held point the solve would pull off is first let slide, its normal kept: held in every direction, the
                // solve's reaction on it is no guide to whether it leaves the surface. One it would not pull off slides when
                // holding it takes more than static friction can: the slide its holding took back and the solve's move
                // along the surface, against mu_s times its normal reaction (the projection's and the solve's).
                const float3 along = movedPoint - contact.e0 * dot(movedPoint, contact.e0) - contact.e1 * dot(movedPoint, contact.e1);
                const float3 heldMove = heldRow.xyz;
                if (releaseA || releaseB ||
                    length(along - heldMove) > p.staticFriction * (state.guideBlend + HairContactReaction(wanted, contact)))
                {
                    released.slid = HairRodSetBit(released.slid, i);
                    ++releases;
                }
                releaseA = false;
                releaseB = false;
            }
            if (releaseA)
            {
                released.a = HairRodSetBit(released.a, i);
            }
            if (releaseB)
            {
                released.b = HairRodSetBit(released.b, i);
            }
            releases += (releaseA ? 1u : 0u) + (releaseB ? 1u : 0u);
        }
        const bool finite = all(movedPoint == movedPoint);
        const float3 move = finite ? HairContactFilter(movedPoint, contact) + prescribed : zero3;
        const float reaction = finite ? HairContactReaction(wanted, contact) : 0.0f;
        state.position += move;
        state.guideBlend += reaction;
        scratch[slot + 4u] = float4(move, reaction);
        if (traceRow != HAIR_INVALID_INDEX)
        {
            HairTraceStore(trace, traceRow + i * HAIR_SIM_TRACE_POINT_ROWS + 5u, float4(contact.e0, dot(movedPoint, contact.e0)));
            HairTraceStore(trace, traceRow + i * HAIR_SIM_TRACE_POINT_ROWS + 6u, lambda);
        }
        state.rigid = HairFollowRoot(follow, restPoint);
        state.previousRigid = HairFollowRoot(previousFollow, restPoint);
        state.scratch0 = 0.0f;
        state.scratch1 = 0.0f;
        state.solverSeconds = p.substepSeconds;
        state.guideState = 0u;
        guidePoints[base + i] = state;

        movedPoint = movedParent;
        movedParent = movedGrand;
        movedGrand = zero3;
        next2Grand = nextGrand;
        nextGrand = rows.grand;
        nearAfter = lNear;
        lambda2 = lambda1;
        lambda1 = lambda;
        restPoint = restParent;
        restParent = restGrand;
        xParent = xGrand;
    }
    return releases;
}

// Takes a solve's moves and normal reactions back (HairRodSolve left them in each point's fifth scratch row), and gives a
// point that is no longer held (it slides, or its contact was let go of) back the slide its holding took.
void HairRodUndoSolve(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> scratch, uint base, uint pointCount,
    HairRodReleased released)
{
    for (uint i = 2u; i < pointCount; ++i)
    {
        const uint slot = HAIR_ROD_SCRATCH_STRIDE * (base + i);
        const float4 done = scratch[slot + 4u];
        float3 position = guidePoints[base + i].position - done.xyz;
        if (HairRodBit(released.held, i) && !HairRodHeld(released, i))
        {
            const float4 held = scratch[slot + HAIR_ROD_SCRATCH_HELD];
            position -= held.xyz;
            scratch[slot + HAIR_ROD_SCRATCH_HELD] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        }
        guidePoints[base + i].position = position;
        guidePoints[base + i].guideBlend -= done.w;
    }
}

// Each frame carried onto its segment as the points now are (time-parallel transport; the root's frame is the root's
// orientation `root` turned onto the first segment), so that the rows' frames are adapted: the twist row's holonomy is
// exact only then (docs/hair.md, "Physics reference (S0)").
void HairRodCarryFrames(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> frames, StructuredBuffer<HairPackedPoint> points,
    HairClusterHeader cluster, uint restBase, uint base, uint pointCount, HairQuat root, float3 fallback)
{
    float3 restAt = HairDecodePointPosition(cluster, points[restBase]);
    float3 at = guidePoints[base].position;
    for (uint k = 0u; k + 1u < pointCount; ++k)
    {
        const float3 restNext = HairDecodePointPosition(cluster, points[restBase + k + 1u]);
        const float3 next = guidePoints[base + k + 1u].position;
        const float3 restDirection = HairSfNormalize(restNext - restAt, fallback);
        HairQuat frame = root;
        if (k != 0u)
        {
            frame = HairRodLoadFrame(frames, base + k, 0u);
        }
        const float3 direction = HairSfNormalize(next - at, HairQuatRotate(frame, restDirection));
        // The root's frame is the root's orientation turned onto its segment; the others are carried.
        HairRodStoreFrame(frames, base + k, 0u, HairRodTransportFrame(frame, restDirection, direction));
        restAt = restNext;
        at = next;
    }
}

// The frames from the root along the strand as its rows hold it (slot 0: positions; slot 1: previous positions),
// parallel transported, with no twist: where a guide starts.
void HairRodResetFrames(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> frames, StructuredBuffer<HairPackedPoint> points,
    HairClusterHeader cluster, uint restBase, uint base, uint pointCount, HairQuat root, float3 fallback, uint slot)
{
    float3 restBefore = HairDecodePointPosition(cluster, points[restBase]);
    float3 restAt = HairDecodePointPosition(cluster, points[restBase + 1u]);
    float3 before = slot == 0u ? guidePoints[base].position : guidePoints[base].previousPosition;
    float3 at = slot == 0u ? guidePoints[base + 1u].position : guidePoints[base + 1u].previousPosition;
    float3 restDirectionBefore = HairSfNormalize(restAt - restBefore, fallback);
    HairQuat frame = HairRodRootFrame(root, restDirectionBefore, HairSfNormalize(at - before, HairQuatRotate(root, restDirectionBefore)));
    HairRodStoreFrame(frames, base, slot, frame);
    for (uint k = 1u; k + 1u < pointCount; ++k)
    {
        const float3 restNext = HairDecodePointPosition(cluster, points[restBase + k + 1u]);
        const float3 next = slot == 0u ? guidePoints[base + k + 1u].position : guidePoints[base + k + 1u].previousPosition;
        const float3 restDirection = HairSfNormalize(restNext - restAt, fallback);
        frame = HairRodNextFrame(frame, restDirectionBefore, restDirection,
            HairSfNormalize(next - at, HairQuatRotate(frame, restDirectionBefore)), 0.0f);
        HairRodStoreFrame(frames, base + k, slot, frame);
        restDirectionBefore = restDirection;
        restAt = restNext;
        at = next;
    }
}

// A frame carried to where its segment now is (time-parallel transport), and the segment's direction.
HairQuat HairRodCarried(RWStructuredBuffer<float4> frames, uint row, float3 restDirection, float3 from, float3 to, out float3 direction)
{
    const HairQuat frame = HairRodLoadFrame(frames, row, 0u);
    direction = HairSfNormalize(to - from, HairQuatRotate(frame, restDirection));
    return HairRodTransportFrame(frame, restDirection, direction);
}

// The frames after a substep (HairRodCpu.h's UpdateFrames): each carried to its segment's new direction, then the
// frames' turns about their segments solved for with the points held, one Newton step of the energy over the turns
// (each joint's twist; the bend of the point whose goal each frame carries): a tridiagonal system eliminated from the
// tip (the pivots and reduced right sides kept in the rows' scratch0 and scratch1) and solved from the root. `exact`: the
// bend's exact curvature in the step, not Gauss-Newton's (HairRodBendTwistLoad). Returns the largest turn it made: the
// caller repeats it until that is small (torque equilibrium).
float HairRodUpdateFrames(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> frames, StructuredBuffer<HairGuideRodRest> rests,
    StructuredBuffer<HairPackedPoint> points, HairClusterHeader cluster, uint restBase, uint base, uint restRow, uint pointCount, HairQuat root,
    HairRodParameters p, float3 fallback, bool exact)
{
    const uint last = pointCount - 2u; // the last frame
    float nextCoupling = 0.0f;
    float nextResidual = 0.0f;
    float nextPivot = 1.0f;
    float nextReduced = 0.0f;
    // Rest points and positions k-1 .. k+2, from the tip.
    float3 restAfter2 = float3(0.0f, 0.0f, 0.0f);
    float3 restAfter = HairDecodePointPosition(cluster, points[restBase + last + 1u]);
    float3 restAt = HairDecodePointPosition(cluster, points[restBase + last]);
    float3 xAfter2 = float3(0.0f, 0.0f, 0.0f);
    float3 xAfter = guidePoints[base + last + 1u].position;
    float3 xAt = guidePoints[base + last].position;
    uint k;
    for (k = last; k >= 1u; --k)
    {
        const float3 restBefore = HairDecodePointPosition(cluster, points[restBase + k - 1u]);
        const float3 xBefore = guidePoints[base + k - 1u].position;
        const float3 restDirection = HairSfNormalize(restAfter - restAt, fallback);
        const float3 restDirectionBefore = HairSfNormalize(restAt - restBefore, fallback);
        float3 direction;
        const HairQuat carried = HairRodCarried(frames, base + k, restDirection, xAt, xAfter, direction);
        float3 directionBefore;
        HairQuat carriedBefore;
        if (k == 1u)
        {
            const float3 rootDirection = HairSfNormalize(xAt - xBefore, HairQuatRotate(root, restDirectionBefore));
            carriedBefore = HairRodRootFrame(root, restDirectionBefore, rootDirection);
        }
        else
        {
            carriedBefore = HairRodCarried(frames, base + k - 1u, restDirectionBefore, xBefore, xAt, directionBefore);
        }
        HairRodTwistLoad load;
        load.force = 0.0f;
        load.stiffness = 0.0f;
        if (k + 2u < pointCount)
        {
            const float3 restOffset = (restAfter2 - restAfter) * p.scale;
            const float compliance = HairRodBendCompliance(p.bendCompliance, length(restOffset)) / HairRodStiffness(rests[restRow + k + 2u]);
            const float3 goal = HairQuatRotate(carried, restOffset + HairRodRestShift(rests[restRow + k + 2u].bend, compliance, p.forceScale,
                length(restOffset)));
            if (p.fold > 0.5f)
            {
                load = HairRodBendTwistLoadFold(direction, goal, xAfter2 - xAfter, length(restOffset), compliance, exact);
            }
            else
            {
                load = HairRodBendTwistLoad(direction, goal, xAfter2 - xAfter, compliance, exact);
            }
        }
        const float segmentLength = length(restAfter - restAt) * p.scale;
        const float twistCompliance = HairRodTwistCompliance(HairRodBendCompliance(p.bendCompliance, segmentLength) / HairRodStiffness(rests[restRow + k + 1u]),
            p.twistRatio, segmentLength);
        // With the fold-aware rows the joint's twist stiffness is times its fold weight (HairRodFoldWeight, step S4c).
        const float coupling = (p.fold > 0.5f ? HairRodFoldWeight(xAt - xBefore, xAfter - xAt, HAIR_ROD_FOLD_GUARD_SMALL) : 1.0f) / twistCompliance;
        const float residual = HairRodTwistAngle(carriedBefore, restDirectionBefore, carried, restDirection, direction) -
            HairRodRestTwist(rests[restRow + k + 1u].twist * p.scale, twistCompliance, p.forceScale);
        // Row k: (stiffness + b_k + b_{k+1}) d_k - b_k d_{k-1} - b_{k+1} d_{k+1} = force - b_k r_k + b_{k+1} r_{k+1}.
        const float pivot = load.stiffness + coupling + nextCoupling - (k < last ? nextCoupling * nextCoupling / nextPivot : 0.0f);
        const float reduced = load.force - coupling * residual + nextCoupling * nextResidual + (k < last ? nextCoupling * nextReduced / nextPivot : 0.0f);
        guidePoints[base + k].scratch0 = pivot;
        guidePoints[base + k].scratch1 = reduced;
        nextCoupling = coupling;
        nextResidual = residual;
        nextPivot = pivot;
        nextReduced = reduced;
        restAfter2 = restAfter;
        restAfter = restAt;
        restAt = restBefore;
        xAfter2 = xAfter;
        xAfter = xAt;
        xAt = xBefore;
    }

    // From the root: each frame's turn, and the frames written.
    float3 restBefore = HairDecodePointPosition(cluster, points[restBase]);
    float3 restAt2 = HairDecodePointPosition(cluster, points[restBase + 1u]);
    const float3 rootRest = HairSfNormalize(restAt2 - restBefore, fallback);
    HairRodStoreFrame(frames, base, 0u, HairRodRootFrame(root, rootRest,
        HairSfNormalize(guidePoints[base + 1u].position - guidePoints[base].position, HairQuatRotate(root, rootRest))));
    float turn = 0.0f;
    float largest = 0.0f;
    for (k = 1u; k <= last; ++k)
    {
        const float3 restNext = HairDecodePointPosition(cluster, points[restBase + k + 1u]);
        const float3 restDirection = HairSfNormalize(restNext - restAt2, fallback);
        float3 direction;
        const HairQuat carried = HairRodCarried(frames, base + k, restDirection, guidePoints[base + k].position, guidePoints[base + k + 1u].position,
            direction);
        const float segmentLength = length(restNext - restAt2) * p.scale;
        const float weight = p.fold > 0.5f ? HairRodFoldWeight(guidePoints[base + k].position - guidePoints[base + k - 1u].position,
            guidePoints[base + k + 1u].position - guidePoints[base + k].position, HAIR_ROD_FOLD_GUARD_SMALL) : 1.0f;
        const float coupling = weight / HairRodTwistCompliance(HairRodBendCompliance(p.bendCompliance, segmentLength) / HairRodStiffness(rests[restRow + k + 1u]),
            p.twistRatio, segmentLength);
        turn = (guidePoints[base + k].scratch1 + coupling * turn) / guidePoints[base + k].scratch0;
        turn = turn == turn ? turn : 0.0f;
        largest = max(largest, abs(turn));
        HairRodStoreFrame(frames, base + k, 0u, HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(direction, turn), carried)));
        restAt2 = restNext;
    }
    return largest;
}

#endif // HAIR_ROD_HLSLI
