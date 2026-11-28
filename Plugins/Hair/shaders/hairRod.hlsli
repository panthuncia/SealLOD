#ifndef HAIR_ROD_HLSLI
#define HAIR_ROD_HLSLI

// The rod solver (HairSimFrameGPU::solver HAIR_SOLVER_ROD), called by hairSimulate.hlsl: a guide is a Kirchhoff rod (an
// inextensible, unshearable Cosserat rod) with a material frame per segment (Hair.GuideFrames), bend and twist measured
// between neighbouring frames, and a sag-free rest state (HairGuideRodRest). HairRodShared.h holds the rows, the frames
// and the block arithmetic, the same text HairCoreTests runs on the CPU (tests/HairRodTests.cpp); docs/hair.md, "The rod
// solver", has the model.
//
// A substep, after the integration and the shape pull: the colliders are projected and the points they hold are in
// contact; one banded solve takes bend, stretch and twist of the whole strand at once (four rows a point: two bend rows,
// the stretch row of its segment and the twist row of its joint, block pentadiagonal with 4x4 blocks, factored by block
// Cholesky from the root and solved from the tip), with a point in contact unable to move along its collider's normal;
// then collide and the exact stretch solve, three times, and friction; then the frames' update (HairRodUpdateFrames).
//
// Between the sweeps a point's factors live in its own guide row (the lower triangle of L_ii in scratch0, scratch1,
// guideBlend, guideState, previousRigid and rigid: fields the solver rewrites before anyone reads them) and in five float4
// of Hair.SimScratch (L(i, i-1)'s four rows and the forward solution). The back sweep puts rigid and previousRigid back.
//
// Hair.GuideFrames holds two float4 a guide row: the frame of the segment that starts at the row's point (a quaternion
// from the groom's rest space to the world), this frame's and the previous frame's (for the evaluate pass's previous
// positions). The last point's row holds none.

#include "Hair/HairRodShared.h"

#define HAIR_ROD_SCRATCH_STRIDE 5u
// A point within this distance of a collider's margin is in contact: the solve holds it on the surface.
#define HAIR_ROD_CONTACT_BAND 1.0e-5f
// A point within this distance of it takes friction (a tangential move leaves a point held on a curved surface just above
// it; without friction there, strands lying on the head kept sliding round it).
#define HAIR_ROD_FRICTION_BAND 5.0e-4f

struct HairRodParameters
{
    float bendCompliance; // at segments of HAIR_ROD_REFERENCE_LENGTH
    float twistRatio;     // GJ / EI
    float inverseStepSquared;
    float forceScale;     // gravity's magnitude over the build gravity
    float scale;          // the entity's: groom lengths to world lengths
    float margin;         // collision margin
};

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

// The contact normal of a point (zero when it is not on a collider's surface), colliders at this substep's pose.
float3 HairRodContactNormal(float3 x, HairColliderMotion motions[HAIR_MAX_COLLIDERS_PER_INSTANCE], uint colliderCount, float frameShare, float margin)
{
    for (uint c = 0u; c < colliderCount; ++c)
    {
        const HairColliderMotion motion = motions[c];
        float3 nearest;
        float parameter;
        const float gap = HairCapsuleDistance(x, lerp(motion.a0, motion.a1, frameShare), lerp(motion.b0, motion.b1, frameShare),
            motion.radius + margin, nearest, parameter);
        if (gap <= HAIR_ROD_CONTACT_BAND)
        {
            return HairSafeNormalize(x - nearest, float3(0.0f, 1.0f, 0.0f));
        }
    }
    return float3(0.0f, 0.0f, 0.0f);
}

// Point i's rows (i >= 2), and its bend compliance. `rest*` are the groom-space rest points i, i-1, i-2.
HairRodRows HairRodPointRows(RWStructuredBuffer<float4> frames, HairGuideRodRest rest, HairRodParameters p, uint base, uint i, float3 x,
    float3 parent, float3 grand, float3 restPoint, float3 restParent, float3 restGrand, float3 fallback, out float bendCompliance)
{
    const float3 restOffset = (restPoint - restParent) * p.scale;
    const float restLength = length(restOffset);
    bendCompliance = HairRodBendCompliance(p.bendCompliance, restLength);
    const float twistCompliance = HairRodTwistCompliance(bendCompliance, p.twistRatio, restLength);
    return HairMakeRodRows(x, parent, grand, HairRodLoadFrame(frames, base + i - 2u, 0u), HairSfNormalize(restParent - restGrand, fallback),
        HairRodLoadFrame(frames, base + i - 1u, 0u), HairSfNormalize(restPoint - restParent, fallback), restOffset,
        HairRodRestShift(rest.bend, bendCompliance, p.forceScale, restLength), HAIR_SAGFREE_STRETCH_COMPLIANCE * rest.tension * p.forceScale,
        HairRodRestTwist(rest.twist * p.scale, twistCompliance, p.forceScale), fallback);
}

HairBlock4 HairRodCompliance(float bendCompliance, HairRodParameters p)
{
    return HairBlock4Diagonal(float4(bendCompliance, bendCompliance, HAIR_SAGFREE_STRETCH_COMPLIANCE, bendCompliance / p.twistRatio) *
        p.inverseStepSquared);
}

void HairRodSolve(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> scratch, RWStructuredBuffer<float4> frames,
    StructuredBuffer<HairGuideRodRest> rests, StructuredBuffer<HairPackedPoint> points, HairClusterHeader cluster, uint restBase, uint base,
    uint restRow, uint pointCount, HairRootFollow follow, HairRootFollow previousFollow, HairRodParameters p,
    HairColliderMotion motions[HAIR_MAX_COLLIDERS_PER_INSTANCE], uint colliderCount, float frameShare)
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
    float3 normal1 = zero3; // the kinematic points are never in contact
    float3 normal2 = zero3;
    uint i;
    for (i = 2u; i < pointCount; ++i)
    {
        HairGuidePoint state = guidePoints[base + i];
        const float3 restPoint = HairDecodePointPosition(cluster, points[restBase + i]);
        const float3 normal = HairRodContactNormal(state.position, motions, colliderCount, frameShare, p.margin);
        float bendCompliance;
        const HairRodRows rows = HairRodPointRows(frames, rests[restRow + i], p, base, i, state.position, x1, x2, restPoint, restParent, restGrand,
            fallback, bendCompliance);
        HairBlock4 diagonal = HairBlock4Add(HairGrad4Outer(rows.own, rows.own, normal), HairRodCompliance(bendCompliance, p));
        HairBlock4 nearBlock = HairBlock4Zero();
        HairBlock4 farBlock = HairBlock4Zero();
        if (i >= 3u)
        {
            diagonal = HairBlock4Add(diagonal, HairGrad4Outer(rows.parent, rows.parent, normal1));
            nearBlock = HairGrad4Outer(rows.parent, previousPoint, normal1);
        }
        if (i >= 4u)
        {
            diagonal = HairBlock4Add(diagonal, HairGrad4Outer(rows.grand, rows.grand, normal2));
            nearBlock = HairBlock4Add(nearBlock, HairGrad4Outer(rows.grand, previousParent, normal2));
            farBlock = HairGrad4Outer(rows.grand, previous2Point, normal2);
        }
        HairBlock4 lNear;
        HairBlock4 lDiag;
        float4 y;
        HairFactorRow4(diagonal, nearBlock, farBlock, zero4 - rows.value, lDiag1, lBefore1, y1, lDiag2, y2, lNear, lDiag, y);

        x2 = x1;
        x1 = state.position;
        restGrand = restParent;
        restParent = restPoint;
        normal2 = normal1;
        normal1 = normal;
        state.scratch0 = lDiag.r0.x;
        state.scratch1 = lDiag.r1.x;
        state.guideBlend = lDiag.r1.y;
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
    for (i = last; i >= 2u; --i)
    {
        HairGuidePoint state = guidePoints[base + i];
        restGrand = HairDecodePointPosition(cluster, points[restBase + i - 2u]);
        const float3 xGrand = guidePoints[base + i - 2u].position;
        const float3 normal = HairRodContactNormal(state.position, motions, colliderCount, frameShare, p.margin);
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
        lDiag.r1 = float4(state.scratch1, state.guideBlend, 0.0f, 0.0f);
        lDiag.r2 = float4(asfloat(state.guideState), state.previousRigid.x, state.previousRigid.y, 0.0f);
        lDiag.r3 = float4(state.previousRigid.z, state.rigid.x, state.rigid.y, state.rigid.z);
        const HairBlock4 farAfterT = HairBlock4Transpose(HairGrad4Outer(next2Grand, rows.own, normal)); // zero until i + 2 is a point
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
        // in contact does not move along its collider's normal.
        const float3 move = HairContactFilter(movedPoint, normal);
        state.position += all(move == move) ? move : zero3;
        state.rigid = HairFollowRoot(follow, restPoint);
        state.previousRigid = HairFollowRoot(previousFollow, restPoint);
        state.scratch0 = 0.0f;
        state.scratch1 = 0.0f;
        state.guideBlend = 0.0f;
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

// The frames after a substep (HairRodTests.cpp's UpdateFrames): each carried to its segment's new direction, then the
// frames' turns about their segments solved for with the points held, one Newton step of the energy over the turns
// (each joint's twist; the bend of the point whose goal each frame carries): a tridiagonal system eliminated from the
// tip (the pivots and reduced right sides kept in the rows' scratch0 and scratch1) and solved from the root.
void HairRodUpdateFrames(RWStructuredBuffer<HairGuidePoint> guidePoints, RWStructuredBuffer<float4> frames, StructuredBuffer<HairGuideRodRest> rests,
    StructuredBuffer<HairPackedPoint> points, HairClusterHeader cluster, uint restBase, uint base, uint restRow, uint pointCount, HairQuat root,
    HairRodParameters p, float3 fallback)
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
            const float compliance = HairRodBendCompliance(p.bendCompliance, length(restOffset));
            const float3 goal = HairQuatRotate(carried, restOffset + HairRodRestShift(rests[restRow + k + 2u].bend, compliance, p.forceScale,
                length(restOffset)));
            load = HairRodBendTwistLoad(direction, goal, xAfter2 - xAfter, compliance);
        }
        const float segmentLength = length(restAfter - restAt) * p.scale;
        const float twistCompliance = HairRodTwistCompliance(HairRodBendCompliance(p.bendCompliance, segmentLength), p.twistRatio, segmentLength);
        const float coupling = 1.0f / twistCompliance;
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
    for (k = 1u; k <= last; ++k)
    {
        const float3 restNext = HairDecodePointPosition(cluster, points[restBase + k + 1u]);
        const float3 restDirection = HairSfNormalize(restNext - restAt2, fallback);
        float3 direction;
        const HairQuat carried = HairRodCarried(frames, base + k, restDirection, guidePoints[base + k].position, guidePoints[base + k + 1u].position,
            direction);
        const float segmentLength = length(restNext - restAt2) * p.scale;
        const float coupling = 1.0f / HairRodTwistCompliance(HairRodBendCompliance(p.bendCompliance, segmentLength), p.twistRatio, segmentLength);
        turn = (guidePoints[base + k].scratch1 + coupling * turn) / guidePoints[base + k].scratch0;
        HairRodStoreFrame(frames, base + k, 0u, HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(direction, turn), carried)));
        restAt2 = restNext;
    }
}

#endif // HAIR_ROD_HLSLI
